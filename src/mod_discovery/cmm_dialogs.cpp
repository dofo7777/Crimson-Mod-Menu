// 跨线程弹窗队列；外部回调永远在释放注册表锁后执行。
// Cross-thread dialog queue; external callbacks always run after releasing the registry lock.
#include "cmm_registry.h"
#include "core/cmm_log.h"
#include "core/cmm_callback_watchdog.h"
#include "overlay/ui/cmm_text_editor.h"
#include <algorithm>
#include <windows.h>

namespace cmm {
namespace {
void InvokeDialogResult(CrimsonDialogResultFn fn, CrimsonDialogHandle handle, CrimsonDialogResult result, void* user) noexcept {
    if (!fn) return;
    __try { fn(handle, result, user); }
    __except (EXCEPTION_EXECUTE_HANDLER) { LogError("Mod dialog callback raised an exception"); }
}
void InvokeInputResult(CrimsonInputDialogResultFn fn, CrimsonDialogHandle handle, CrimsonDialogResult result, const char* text, void* user) noexcept {
    if (!fn) return;
    __try { fn(handle, result, text, user); }
    __except (EXCEPTION_EXECUTE_HANDLER) { LogError("Mod input dialog callback raised an exception"); }
}
}

// 统一弹窗入队：两个队列总容量、句柄有效性与重启通知去重（含已进入结果队列的通知）都在这里检查。
// Unified dialog enqueue: combined capacity of both queues, handle validity and restart-notice dedup (including notices already in the result queue) are all checked here.
bool ModRegistry::EnqueueDialogLocked(const std::shared_ptr<DialogRequest>& request) {
    if (m_dialogs.size() + m_dialog_results.size() >= 64 || !m_next_dialog) return false;
    if (request->restart_notice) {
        const bool pending_duplicate = std::any_of(m_dialogs.begin(), m_dialogs.end(), [&](const auto& dialog) {
            return dialog->restart_notice && dialog->mod_id == request->mod_id;
        });
        const bool result_duplicate = std::any_of(m_dialog_results.begin(), m_dialog_results.end(), [&](const auto& completion) {
            return completion.first->restart_notice && completion.first->mod_id == request->mod_id;
        });
        if (pending_duplicate || result_duplicate) return false;
    }
    request->handle = m_next_dialog++;
    m_dialogs.push_back(request);
    return true;
}

CrimsonDialogHandle ModRegistry::ShowInputDialog(const std::string& mod_id, const CrimsonInputDialogOptions& options, bool multiline) {
    if (mod_id.empty() || options.struct_size != sizeof(options) || options.reserved ||
        !options.title || !*options.title || options.max_bytes > 131072) return 0;
    auto request = std::make_shared<DialogRequest>();
    request->mod_id = mod_id;
    request->title = options.title;
    request->style = multiline ? DialogStyle::MultilineInput : DialogStyle::Input;
    request->max_bytes = options.max_bytes ? options.max_bytes : multiline ? 4096u : 128u;
    ui::TextEditor editor;
    editor.Insert(options.initial_text ? options.initial_text : "", request->max_bytes, multiline);
    request->initial_text = std::move(editor.text);
    request->on_input_result = options.on_result;
    request->user_data = options.user_data;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (ModDisabledLocked(mod_id) ||
        std::none_of(m_mods.begin(), m_mods.end(), [&](const auto& m) { return m.mod_id == mod_id; })) return 0;
    if (!EnqueueDialogLocked(request)) return 0;
    return request->handle;
}

bool ModRegistry::CompleteInputDialog(CrimsonDialogHandle handle, CrimsonDialogResult result, const std::string& text) {
    if (result != CRIMSON_DIALOG_YES && result != CRIMSON_DIALOG_NO) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_dialogs.empty() || m_dialogs.front()->handle != handle) return false;
    const auto& request = m_dialogs.front();
    if (request->style != DialogStyle::Input && request->style != DialogStyle::MultilineInput) return false;
    ui::TextEditor editor;
    if (result == CRIMSON_DIALOG_YES) editor.Insert(text, request->max_bytes, request->style == DialogStyle::MultilineInput);
    m_dialog_results.emplace_back(request, result, std::move(editor.text));
    m_dialogs.pop_front();
    return true;
}

// 被玩家禁用的模组不能显示弹窗。
// Mods disabled by the player cannot show dialogs.
CrimsonDialogHandle ModRegistry::ShowDialog(const std::string& mod_id, const CrimsonDialogOptions& options) {
    if (mod_id.empty() || !options.message || !*options.message) return 0;
    auto request = std::make_shared<DialogRequest>();
    request->mod_id = mod_id;
    request->title = options.title ? options.title : "";
    request->message = options.message;
    request->yes_text = options.yes_text ? options.yes_text : "";
    request->no_text = options.no_text ? options.no_text : "";
    request->yes_hold_ms = options.yes_hold_ms;
    request->no_hold_ms = options.no_hold_ms;
    request->on_result = options.on_result;
    request->user_data = options.user_data;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (std::none_of(m_mods.begin(), m_mods.end(), [&](const auto& m) { return m.mod_id == mod_id; }) ||
        ModDisabledLocked(mod_id)) return 0;
    if (!EnqueueDialogLocked(request)) return 0;
    return request->handle;
}

// 知识弹窗复用同一队列与容量上限，提交时校验并复制图片像素。
// Knowledge popups reuse the same queue and capacity limit, validating and copying image pixels on submission.
CrimsonDialogHandle ModRegistry::ShowKnowledgePopup(const std::string& mod_id, const CrimsonKnowledgePopup& popup) {
    if (mod_id.empty() || popup.struct_size != sizeof(CrimsonKnowledgePopup) ||
        !popup.title || !*popup.title || !popup.message || !*popup.message) return 0;
    auto request = std::make_shared<DialogRequest>();
    request->style = DialogStyle::Knowledge;
    request->mod_id = mod_id;
    request->category = popup.category ? popup.category : "";
    request->title = popup.title;
    request->message = popup.message;
    request->yes_text = popup.close_text ? popup.close_text : "";
    request->on_result = popup.on_result;
    request->user_data = popup.user_data;
    // 图片契约与设置行图标一致：提交时校验边界并复制，渲染线程不再读取模组内存。
    // The image contract matches setting-row icons: bounds are validated and pixels copied on submission, so the render thread never reads mod memory.
    if (const auto* image = popup.image) {
        if (image->struct_size != sizeof(CrimsonKnowledgePopupImage) || !image->pixels_rgba8 ||
            !image->width || !image->height || image->width > CRIMSON_KNOWLEDGE_IMAGE_MAX_EDGE ||
            image->height > CRIMSON_KNOWLEDGE_IMAGE_MAX_EDGE || image->stride_bytes < image->width * 4u) return 0;
        const auto required = static_cast<std::uint64_t>(image->height - 1u) * image->stride_bytes + image->width * 4u;
        if (image->byte_count < required) return 0;
        auto pixels = std::make_shared<std::vector<std::uint8_t>>(
            static_cast<std::size_t>(image->width) * image->height * 4u);
        for (std::uint32_t y = 0; y < image->height; ++y) {
            const auto* src = image->pixels_rgba8 + static_cast<std::size_t>(y) * image->stride_bytes;
            auto* dst = pixels->data() + static_cast<std::size_t>(y) * image->width * 4u;
            for (std::uint32_t x = 0; x < image->width; ++x) {
                const unsigned alpha = src[x * 4u + 3u];
                dst[x * 4u] = static_cast<std::uint8_t>((src[x * 4u + 2u] * alpha + 127u) / 255u);
                dst[x * 4u + 1u] = static_cast<std::uint8_t>((src[x * 4u + 1u] * alpha + 127u) / 255u);
                dst[x * 4u + 2u] = static_cast<std::uint8_t>((src[x * 4u] * alpha + 127u) / 255u);
                dst[x * 4u + 3u] = static_cast<std::uint8_t>(alpha);
            }
        }
        request->image_pixels = pixels;
        request->image_width = image->width;
        request->image_height = image->height;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (std::none_of(m_mods.begin(), m_mods.end(), [&](const auto& m) { return m.mod_id == mod_id; }) ||
        ModDisabledLocked(mod_id)) return 0;
    if (!EnqueueDialogLocked(request)) return 0;
    return request->handle;
}

bool ModRegistry::CloseDialog(const std::string& mod_id, CrimsonDialogHandle handle) {    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = std::find_if(m_dialogs.begin(), m_dialogs.end(), [&](const auto& d) { return d->handle == handle && d->mod_id == mod_id; });
    if (it == m_dialogs.end()) return false;
    m_dialog_results.emplace_back(*it, CRIMSON_DIALOG_CANCELLED);
    m_dialogs.erase(it);
    return true;
}

std::shared_ptr<const DialogRequest> ModRegistry::GetActiveDialog() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_dialogs.empty() ? nullptr : m_dialogs.front();
}

bool ModRegistry::HasDialogWork() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return !m_dialogs.empty() || !m_dialog_results.empty();
}

bool ModRegistry::CompleteDialog(CrimsonDialogHandle handle, CrimsonDialogResult result) {
    if (result != CRIMSON_DIALOG_YES && result != CRIMSON_DIALOG_NO) return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_dialogs.empty() || m_dialogs.front()->handle != handle) return false;
    m_dialog_results.emplace_back(m_dialogs.front(), result);
    m_dialogs.pop_front();
    return true;
}

void ModRegistry::DispatchDialogResults() {
    // 与注销共用生命周期边界，注销返回前等待正在执行的结果回调；回调仍在注册表锁外执行。
    // Share the unregister lifetime boundary so unregister waits for running result callbacks; callbacks still run outside the registry lock.
    std::lock_guard serial(m_hotkey_mutex);
    // 只处理进入本帧时已有的结果，回调新增弹窗或取消其他弹窗不会导致无限重入。
    // Process only results present at frame entry so callbacks cannot cause unbounded reentrant dispatch.
    std::size_t count;
    { std::lock_guard<std::mutex> lock(m_mutex); count = m_dialog_results.size(); }
    while (count--) {
        std::shared_ptr<const DialogRequest> request;
        CrimsonDialogResult result{};
        std::string text;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_dialog_results.empty()) break;
            request = m_dialog_results.front().first;
            result = m_dialog_results.front().second;
            text = std::move(m_dialog_results.front().text);
            m_dialog_results.pop_front();
        }
        if (request->on_input_result)
            InvokeModCallback(request->mod_id, "input_dialog.on_result", InvokeInputResult,
                request->on_input_result, request->handle, result, result == CRIMSON_DIALOG_YES ? text.c_str() : nullptr, request->user_data);
        else
            InvokeModCallback(request->mod_id, "dialog.on_result", InvokeDialogResult,
                request->on_result, request->handle, result, request->user_data);
    }
}

void ModRegistry::ClearDialogs() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_dialogs.clear();
    m_dialog_results.clear();
}
}
