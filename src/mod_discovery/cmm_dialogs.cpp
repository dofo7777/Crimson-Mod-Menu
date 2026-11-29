// 跨线程弹窗队列；外部回调永远在释放注册表锁后执行。
// Cross-thread dialog queue; external callbacks always run after releasing the registry lock.
#include "cmm_registry.h"
#include "core/cmm_log.h"
#include "core/cmm_callback_watchdog.h"
#include <algorithm>
#include <windows.h>

namespace cmm {
namespace {
void InvokeDialogResult(CrimsonDialogResultFn fn, CrimsonDialogHandle handle, CrimsonDialogResult result, void* user) noexcept {
    if (!fn) return;
    __try { fn(handle, result, user); }
    __except (EXCEPTION_EXECUTE_HANDLER) { LogError("Mod dialog callback raised an exception"); }
}
}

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
    if (m_dialogs.size() + m_dialog_results.size() >= 64 || !m_next_dialog ||
        std::none_of(m_mods.begin(), m_mods.end(), [&](const auto& m) { return m.mod_id == mod_id; })) return 0;
    request->handle = m_next_dialog++;
    m_dialogs.push_back(request);
    return request->handle;
}

bool ModRegistry::CloseDialog(const std::string& mod_id, CrimsonDialogHandle handle) {
    std::lock_guard<std::mutex> lock(m_mutex);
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
    // 只处理进入本帧时已有的结果，回调新增弹窗或取消其他弹窗不会导致无限重入。
    // Process only results present at frame entry so callbacks cannot cause unbounded reentrant dispatch.
    std::size_t count;
    { std::lock_guard<std::mutex> lock(m_mutex); count = m_dialog_results.size(); }
    while (count--) {
        std::shared_ptr<const DialogRequest> request;
        CrimsonDialogResult result{};
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_dialog_results.empty()) break;
            request = m_dialog_results.front().first;
            result = m_dialog_results.front().second;
            m_dialog_results.pop_front();
        }
        InvokeModCallback(request->mod_id, "dialog.on_result", InvokeDialogResult,
            request->on_result, request->handle, result, request->user_data);
    }
}

void ModRegistry::ClearDialogs() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_dialogs.clear();
    m_dialog_results.clear();
}

bool ModRegistry::GetModDisplayName(const std::string& mod_id, std::string& name) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = std::find_if(m_mods.begin(), m_mods.end(), [&](const auto& m) { return m.mod_id == mod_id; });
    if (it == m_mods.end()) return false;
    name = !it->mod_name.empty() ? it->mod_name : !it->fallback_name.empty() ? it->fallback_name : it->mod_id;
    return true;
}
}
