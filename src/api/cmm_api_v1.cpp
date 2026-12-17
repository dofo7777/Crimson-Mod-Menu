#include <atomic>
#include "cmm_draw_scope.h"
#include "rendering/cmm_gfx.h"
#include <cmath>
// v1 适配器只通过函数表对外暴露操作；内部状态由共享服务管理。
// The v1 adapter exposes operations only through its table; shared services own internal state.
#include "crimson_mod_menu_api.h"
#include "cmm_api_versions.h"
#include "cmm_api_guard.h"
#include "mod_discovery/cmm_registry.h"
#include "mod_discovery/cmm_control_values.h"
#include "core/cmm_log.h"
#include "core/cmm_mod_log.h"
#include "core/cmm_memory_scanner.h"
#include "overlay/hook/cmm_managed_hooks.h"
#include "overlay/hook/cmm_function_hooks.h"
#include "overlay/hook/cmm_dxgi_present_hook.h"
#include "overlay/cmm_overlay.h"
#include "overlay/cmm_overlay_renderer.h"
#include "overlay/cmm_overlay_input.h"
#include "overlay/cmm_overlay_text.h"
#include "overlay/ui/cmm_external_text_editor.h"
#include "overlay/cmm_font_loader.h"
#include "mod_discovery/cmm_mod_persistence.h"

#include <cstddef>
#include "mod_discovery/cmm_charts.h"
#include "bridge/cmm_i18n.h"
#include <cstring>
#include <algorithm>
#include "audio/cmm_ui_audio.h"

namespace {
namespace gfx = cmm::gfx;

// C API：注册 Mod，成功返回 1
// C API: register a mod, returns 1 on success
int Register(const CrimsonModRegistration* reg) {
    return cmm::api::Guarded("Register", 0, [&] {
        if (!cmm::ModRegistry::Instance().RegisterMod(reg)) return 0;
        cmm::LogInfo("Registered mod id='%s' version='%s' homepage=%u",
                     reg->mod_id ? reg->mod_id : "?",
                     reg->mod_version ? reg->mod_version : "?",
                     static_cast<unsigned>(reg->has_homepage));
        return 1;
    });
}

// C API：注销 Mod
// C API: unregister a mod
int UnregisterRegistration(const char* mod_id, std::uint64_t owner) {
    if (!mod_id || !mod_id[0]) return 0;
    return cmm::api::Guarded("Unregister", 0, [&] {
        if (!cmm::ModRegistry::Instance().UnregisterMod(mod_id, owner)) return 0;
        cmm::hook::ManagedHookManager::Instance().ReleaseRetiredWindowsHooks(mod_id);
        cmm::LogInfo("Unregistered mod id='%s'", mod_id);
        return 1;
    });
}

int Unregister(const char* mod_id) { return UnregisterRegistration(mod_id, 0); }

// 将用户数据和执行释放函数的模块保留到最后一个宿主快照退出。
// Keep the callback context and the module containing its release function through the last host snapshot.
std::shared_ptr<void> RetainCallbackData(void* data, const CrimsonCallbackLifetime* lifetime) {
    if (!data || !lifetime || !lifetime->retain || !lifetime->release) return {};
    HMODULE releaseModule = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCWSTR>(lifetime->release), &releaseModule)) return {};
    std::shared_ptr<void> module(releaseModule, [](void* value) { FreeLibrary(static_cast<HMODULE>(value)); });
    lifetime->retain(data);
    return std::shared_ptr<void>(data, [release = lifetime->release, module = std::move(module)](void* value) {
        release(value);
    });
}

// C API：设置按键过滤策略；不改变旧设置项结构的布局。
// C API: set binding filters without changing the legacy setting-item layout.
int SetBindingFilter(const char* mod_id,const char* tab_key,const char* item_key,const CrimsonBindingFilter* filter) {
    if (!mod_id || !item_key) return 0;
    return cmm::api::Guarded("SetBindingFilter", 0, [&] { return cmm::ModRegistry::Instance().SetBindingFilter(mod_id,tab_key ? tab_key : "",item_key,filter) ? 1 : 0; });
}

// C API：运行时替换设置项的完整数据。
// C API: replace a setting item's complete data at runtime.
int UpdateItem(const char* mod_id, const char* tab_key, const char* item_key, const CrimsonModSettingItem* new_item) {
    if (!mod_id || !item_key || !new_item) return 0;
    return cmm::api::Guarded("UpdateItem", 0, [&] { return cmm::ModRegistry::Instance().UpdateItem(mod_id, tab_key ? tab_key : "", item_key, *new_item) ? 1 : 0; });
}

// C API：直接更新页签内容（new_content 可为 NULL，表示使缓存失效）
// C API: update tab content directly (NULL new_content invalidates the cache)
int UpdateTabContent(const char* mod_id, const char* tab_key, const CrimsonModTabContent* new_content) {
    if (!mod_id || !mod_id[0] || !tab_key || !tab_key[0]) return 0;
    return cmm::api::Guarded("UpdateTabContent", 0, [&] { return cmm::ModRegistry::Instance().UpdateTabContent(mod_id, tab_key, new_content) ? 1 : 0; });
}

// C API：设置分区可见性
// C API: set section visibility
int SetSectionVisible(const char* mod_id, const char* tab_key, const char* section_key, int visible) {
    if (!mod_id || !section_key) return 0;
    return cmm::api::Guarded("SetSectionVisible", 0, [&] { return cmm::ModRegistry::Instance().SetSectionVisible(mod_id, tab_key ? tab_key : "", section_key, visible != 0) ? 1 : 0; });
}

// C API：打开自定义页面
// C API: open a custom page
int OpenCustomPage(const char* mod_id, const char* page_id, const CrimsonModCustomPageCallbacks* callbacks, void* user_data) {
    if (!mod_id || !page_id || !callbacks) return 0;
    return cmm::api::Guarded("OpenCustomPage", 0, [&] { return cmm::ModRegistry::Instance().OpenCustomPage(mod_id, page_id, callbacks, user_data) ? 1 : 0; });
}

// C API：关闭自定义页面（mod_id 传 NULL 表示无条件关闭）
// C API: close the custom page (NULL mod_id closes unconditionally)
int CloseCustomPage(const char* mod_id) {
    return cmm::api::Guarded("CloseCustomPage", 0, [&] { return cmm::ModRegistry::Instance().CloseCustomPage(mod_id ? mod_id : "") ? 1 : 0; });
}

// C API：查询当前屏幕上可见的条目列表
// C API: query the items currently visible on screen
int GetVisibleItems(const char* mod_id, CrimsonVisibleItemInfo* out_items, uint32_t max_count, uint32_t* out_total_count) {
    if (!mod_id || !mod_id[0]) return 0;
    return cmm::api::Guarded("GetVisibleItems", 0, [&] { return cmm::ModRegistry::Instance().GetVisibleItems(mod_id, out_items, max_count, out_total_count) ? 1 : 0; });
}

// C API：查询 Mod Menu 是否处于打开状态。
// C API: query whether the Mod Menu is currently open.
int IsMenuOpen(void) {
    return cmm::api::Guarded("IsMenuOpen", 0, [&] { return cmm::Overlay::Instance().IsOpen() ? 1 : 0; });
}

CrimsonTextEditorHandle CreateTextEditor(const char* initial_utf8, uint32_t max_bytes, int multiline) {
    return cmm::api::Guarded("CreateTextEditor", CrimsonTextEditorHandle{}, [&] { return cmm::ui::CreateTextEditor(initial_utf8, max_bytes, multiline); });
}

void DestroyTextEditor(CrimsonTextEditorHandle editor) {
    cmm::api::GuardedVoid("DestroyTextEditor", [&] { cmm::ui::DestroyTextEditor(editor); });
}

void DefaultTextEditorStyle(CrimsonTextEditorStyle* style) {
    cmm::api::GuardedVoid("DefaultTextEditorStyle", [&] { cmm::ui::DefaultTextEditorStyle(style); });
}


uint32_t GetTextEditorText(CrimsonTextEditorHandle editor, char* buffer, uint32_t capacity) {
    return cmm::api::Guarded("GetTextEditorText", uint32_t{0}, [&] { return cmm::ui::GetTextEditorText(editor, buffer, capacity); });
}

int SetTextEditorText(CrimsonTextEditorHandle editor, const char* text_utf8) {
    return cmm::api::Guarded("SetTextEditorText", 0, [&] { return cmm::ui::SetTextEditorText(editor, text_utf8); });
}

int FocusTextEditor(CrimsonTextEditorHandle editor) {
    return cmm::api::Guarded("FocusTextEditor", 0, [&] { return cmm::ui::FocusTextEditor(editor); });
}



int RefreshImpl(const char* mod_id, const char* tab_key, CrimsonRefreshScope scope) {
    auto& registry = cmm::ModRegistry::Instance();
    if (scope == CRIMSON_REFRESH_MOD_LIST) {
        if ((mod_id && *mod_id) || (tab_key && *tab_key)) return 0;
        registry.RefreshModList();
        return 1;
    }
    if (!mod_id || !*mod_id) return 0;
    switch (scope) {
        case CRIMSON_REFRESH_MOD: return (!tab_key || !*tab_key) && registry.RefreshTab(mod_id, "");
        case CRIMSON_REFRESH_TABS: return (!tab_key || !*tab_key) && registry.UpdateTabs(mod_id);
        case CRIMSON_REFRESH_TAB: return tab_key && *tab_key && (registry.RefreshTab(mod_id, tab_key) || registry.UpdateTabContent(mod_id, tab_key, nullptr));
        default: return 0;
    }
}

int Refresh(const char* mod_id, const char* tab_key, CrimsonRefreshScope scope) {
    return cmm::api::Guarded("Refresh", 0, [&] { return RefreshImpl(mod_id, tab_key, scope); });
}

int SetItemCallbacks(const char* mod_id, const char* item_key, const CrimsonItemCallbacks* callbacks) {
    return cmm::api::Guarded("SetItemCallbacks", 0, [&] { return (mod_id && item_key && cmm::ModRegistry::Instance().SetItemCallbacks(mod_id, item_key, callbacks)) ? 1 : 0; });
}

template<int Slot>
int RetiredDraw(const char* name) {
    static std::atomic_flag logged = ATOMIC_FLAG_INIT;
    if (!logged.test_and_set(std::memory_order_relaxed))
        cmm::LogError("Deprecated drawing API %s is unavailable. Rebuild the mod with the current Crimson Mod Menu SDK.", name);
    return 0;
}

// 已移除的帧信息查询：保留槽位并恒返回 0，使后面所有成员的偏移保持不变
// Retired frame-info query: the slot stays and always returns 0 so every later member keeps its offset
int GetOverlayFrameInfo(void*) {
    return cmm::api::Guarded("GetOverlayFrameInfo", 0, [] { return 0; });
}
// 宽字符路径转 UTF-8，容量不足返回 0
// Convert a wide path to UTF-8, returning 0 when the buffer is too small
int CopyWidePath(const std::wstring& path, char* out_path, uint32_t capacity) {
    if (!out_path || capacity == 0) return 0;
    const int size = WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, out_path, static_cast<int>(capacity), nullptr, nullptr);
    return size > 0 ? 1 : 0;
}

int GetModDataDir(const char* mod_id, char* out_path, uint32_t capacity) {
    return cmm::api::Guarded("GetModDataDir", 0, [&] {
        std::wstring dir;
        return (mod_id && cmm::ModDataDirectoryPath(mod_id, &dir) && CopyWidePath(dir, out_path, capacity)) ? 1 : 0;
    });
}

int GetModFilePath(const char* mod_id, const char* relative, char* out_path, uint32_t capacity) {
    return cmm::api::Guarded("GetModFilePath", 0, [&] {
        std::wstring path;
        return (mod_id && cmm::ModFilePath(mod_id, relative, &path) && CopyWidePath(path, out_path, capacity)) ? 1 : 0;
    });
}

CrimsonFileHandle FileOpen(const char* mod_id, const char* relative, uint32_t mode) {
    return cmm::api::Guarded("FileOpen", static_cast<CrimsonFileHandle>(nullptr), [&] {
        return mod_id ? cmm::ModFileOpen(mod_id, relative, mode) : nullptr;
    });
}

int64_t FileRead(CrimsonFileHandle file, void* buffer, uint32_t bytes) {
    if (!file || !buffer || bytes == 0) return -1;
    DWORD read = 0;
    return ReadFile(static_cast<HANDLE>(file), buffer, bytes, &read, nullptr) ? static_cast<int64_t>(read) : -1;
}

int64_t FileWrite(CrimsonFileHandle file, const void* buffer, uint32_t bytes) {
    if (!file || !buffer || bytes == 0) return -1;
    DWORD written = 0;
    return WriteFile(static_cast<HANDLE>(file), buffer, bytes, &written, nullptr) ? static_cast<int64_t>(written) : -1;
}

int FileSeek(CrimsonFileHandle file, int64_t offset, int origin) {
    if (!file) return 0;
    LARGE_INTEGER distance{};
    distance.QuadPart = offset;
    return SetFilePointerEx(static_cast<HANDLE>(file), distance, nullptr, static_cast<DWORD>(origin)) ? 1 : 0;
}

int64_t FileSize(CrimsonFileHandle file) {
    if (!file) return -1;
    LARGE_INTEGER size{};
    return GetFileSizeEx(static_cast<HANDLE>(file), &size) ? size.QuadPart : -1;
}

int FileFlush(CrimsonFileHandle file) {
    return file && FlushFileBuffers(static_cast<HANDLE>(file)) ? 1 : 0;
}

void FileClose(CrimsonFileHandle file) {
    if (file) CloseHandle(static_cast<HANDLE>(file));
}

int FileReplace(const char* mod_id, const char* temporary_relative, const char* target_relative) {
    return cmm::api::Guarded("FileReplace", 0, [&] {
        return (mod_id && cmm::ModFileReplace(mod_id, temporary_relative, target_relative)) ? 1 : 0;
    });
}

int FileDelete(const char* mod_id, const char* relative) {
    return cmm::api::Guarded("FileDelete", 0, [&] {
        return (mod_id && cmm::ModFileDelete(mod_id, relative)) ? 1 : 0;
    });
}

int FileExists(const char* mod_id, const char* relative) {
    return cmm::api::Guarded("FileExists", 0, [&] {
        std::wstring path;
        return (mod_id && cmm::ModFilePath(mod_id, relative, &path) &&
                GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) ? 1 : 0;
    });
}

int FileImportLegacy(const char* mod_id, const char* source_path, const char* target_relative, int overwrite) {
    return cmm::api::Guarded("FileImportLegacy", 0, [&] {
        return (mod_id && cmm::ModFileImportLegacy(mod_id, source_path, target_relative, overwrite != 0)) ? 1 : 0;
    });
}

CrimsonDialogHandle ShowDialog(const char* mod_id, const CrimsonDialogOptions* options) {
    return cmm::api::Guarded("ShowDialog", CrimsonDialogHandle{}, [&] { return mod_id && options ? cmm::ModRegistry::Instance().ShowDialog(mod_id, *options) : 0; });
}

int CloseDialog(const char* mod_id, CrimsonDialogHandle dialog) {
    return cmm::api::Guarded("CloseDialog", 0, [&] { return (mod_id && cmm::ModRegistry::Instance().CloseDialog(mod_id, dialog)) ? 1 : 0; });
}

CrimsonDialogHandle ShowKnowledgePopup(const char* mod_id, const CrimsonKnowledgePopup* popup) {
    return cmm::api::Guarded("ShowKnowledgePopup", CrimsonDialogHandle{}, [&] {
        return mod_id && popup ? cmm::ModRegistry::Instance().ShowKnowledgePopup(mod_id, *popup) : 0;
    });
}

int SetTabActions(const char* mod, const char* tab, const CrimsonTabAction* actions, uint32_t count) {
    if (!mod || !tab) return 0;
    try { return cmm::ModRegistry::Instance().SetTabActions(mod, tab, actions, count); } catch (...) { return 0; }
}
int SetModKeyHints(const char* mod, const CrimsonKeyHint* hints, uint32_t count) {
    if (!mod) return 0;
    try { return cmm::ModRegistry::Instance().SetModKeyHints(mod, hints, count); } catch (...) { return 0; }
}
int SetTabManaged(const char* mod, const char* tab, int managed) {
    if (!mod || !tab) return 0;
    try { return cmm::ModRegistry::Instance().SetTabManaged(mod, tab, managed != 0); } catch (...) { return 0; }
}
int SetItemPresentation(const char* mod, const char* tab, const char* item, uint32_t flags) {
    if (!mod || !tab || !item) return 0;
    try { return cmm::ModRegistry::Instance().SetItemPresentation(mod, tab, item, flags); } catch (...) { return 0; }
}
// 轮盘条目标志在返回前复制键名；0 恢复默认，非法标志位返回 0。
// Radial item flags copy the keys before returning; 0 restores the default and invalid bits return 0.
int SetItemRadial(const char* mod, const char* tab, const char* item, uint32_t flags) {
    if (!mod || !tab || !item) return 0;
    try { return cmm::ModRegistry::Instance().SetItemRadial(mod, tab, item, flags) ? 1 : 0; } catch (...) { return 0; }
}
// 轮盘条目配置与运行时状态更新在返回前复制所有文本；校验失败返回 0。
// Radial item options and runtime state updates copy all strings before returning; invalid inputs return 0.
int SetItemRadialOptions(const char* mod, const char* tab, const char* item, const CrimsonRadialItemOptions* options) {
    if (!mod || !tab || !item) return 0;
    try { return cmm::ModRegistry::Instance().SetItemRadialOptions(mod, tab, item, options) ? 1 : 0; } catch (...) { return 0; }
}
int SetItemRadialState(const char* mod, const char* tab, const char* item, const CrimsonRadialItemState* state) {
    if (!mod || !tab || !item || !state) return 0;
    try { return cmm::ModRegistry::Instance().SetItemRadialState(mod, tab, item, state) ? 1 : 0; } catch (...) { return 0; }
}
int SetItemIcon(const char* mod, const char* tab, const char* item, const CrimsonItemIcon* icon) {
    if (!mod || !tab || !item) return 0;
    try { return cmm::ModRegistry::Instance().SetItemIcon(mod, tab, item, icon); } catch (...) { return 0; }
}
// 提示文本在返回前复制；空指针或空串清除该行的提示。
// Tooltip text is copied before returning; a null pointer or an empty string clears the row's tooltip.
int SetItemTooltip(const char* mod, const char* tab, const char* item, const char* text) {
    if (!mod || !tab || !item) return 0;
    try { return cmm::ModRegistry::Instance().SetItemTooltip(mod, tab, item, text) ? 1 : 0; } catch (...) { return 0; }
}

int SetItemChart(const char* mod, const char* tab, const char* item, const CrimsonChart* chart) {
    if (!mod || !tab || !item) return 0;
    try { return cmm::ModRegistry::Instance().SetItemChart(mod, tab, item, chart) ? 1 : 0; } catch (...) { return 0; }
}
// 采样只写入图表环形缓冲，不经过注册表锁或版本。
// Samples go only into the chart ring buffer, bypassing the registry lock and revision.
int PushChartSample(const char* mod, const char* tab, const char* item, uint32_t series, float value) {
    if (!mod || !tab || !item) return 0;
    try { return cmm::ChartStore::Instance().Push(mod, tab, item, series, value) ? 1 : 0; } catch (...) { return 0; }
}

int SetTableCellStyles(const char* mod_id, const char* tab_key,
    const char* item_key, const CrimsonTableCellStyle* styles, uint32_t count) {
    if (!mod_id || !tab_key || !item_key) return 0;
    try {
        return cmm::ModRegistry::Instance().SetTableCellStyles(mod_id, tab_key, item_key, styles, count) ? 1 : 0;
    } catch (...) { return 0; }
}

int EnableHostPersistence(const char* mod_id, uint32_t flags) {
    if (!mod_id) return 0;
    try { return cmm::ModPersistenceStore::Instance().Enable(mod_id, flags) ? 1 : 0; } catch (...) { return 0; }
}

// 未找到时输出 NONE；字符串缓冲区不足时返回 -1 并报告所需字节数（含结尾零）。
// Output NONE when nothing is stored; a short string buffer returns -1 and reports the required bytes including the terminator.
int GetStoredValue(const char* mod_id, const char* tab_key, const char* item_key,
    CrimsonSettingValue* out_value, char* text_buffer, uint32_t text_capacity, uint32_t* out_text_bytes) {
    if (out_text_bytes) *out_text_bytes = 0;
    if (!out_value) return CRIMSON_STORED_VALUE_MISSING;
    *out_value = {};
    if (!mod_id || !tab_key || !item_key) return CRIMSON_STORED_VALUE_MISSING;
    try {
        cmm::OwnedSettingValue value;
        if (!cmm::ModPersistenceStore::Instance().GetValue(mod_id, tab_key, item_key, value)) return CRIMSON_STORED_VALUE_MISSING;
        if (value.type != CRIMSON_VALUE_STRING) {
            *out_value = value.ToC();
            return CRIMSON_STORED_VALUE_FOUND;
        }
        if (value.str_val.size() >= UINT32_MAX) return CRIMSON_STORED_VALUE_MISSING;
        const auto required = static_cast<uint32_t>(value.str_val.size() + 1);
        if (out_text_bytes) *out_text_bytes = required;
        out_value->type = CRIMSON_VALUE_STRING;
        if (!text_buffer || text_capacity < required) return CRIMSON_STORED_VALUE_BUFFER_TOO_SMALL;
        std::memcpy(text_buffer, value.str_val.c_str(), required);
        out_value->str_val = text_buffer;
        return CRIMSON_STORED_VALUE_FOUND;
    } catch (...) {
        *out_value = {};
        if (out_text_bytes) *out_text_bytes = 0;
        return CRIMSON_STORED_VALUE_MISSING;
    }
}

int CopyActiveLanguage(char* code, uint32_t capacity) {
    if (!code || !capacity) return 0;
    code[0] = '\0';
    try {
        const auto language = cmm::I18nManager::Instance().GetActiveLanguage();
        if (language.empty() || language == "Auto" || language.size() >= capacity) return 0;
        std::memcpy(code, language.c_str(), language.size() + 1);
        return 1;
    } catch (...) { return 0; }
}

int OverlayState(const char* mod_id, const char* layer_id) {
    if (!mod_id || !layer_id) return 0;
    return cmm::api::Guarded("OverlayState", 0, [&] { return cmm::ModRegistry::Instance().OverlayState(mod_id, layer_id); });
}



CrimsonToastHandle ShowToast(const char* mod, const CrimsonToast* toast) {
    if (!mod || !toast) return 0;
    try { return cmm::ModRegistry::Instance().ShowToast(mod, toast); } catch (...) { return 0; }
}
int CancelToast(const char* mod, CrimsonToastHandle handle) {
    if (!mod || !handle) return 0;
    try { return cmm::ModRegistry::Instance().CancelToast(mod, handle) ? 1 : 0; } catch (...) { return 0; }
}

int SubmitDrawCommands(const CrimsonDrawCommand* commands, uint32_t count) {
    auto* target = static_cast<gfx::Surface*>(cmm::api::drawTarget);
    const auto sink = cmm::api::drawSink;
    if ((!sink.append && !target) || !commands || !count || count > CRIMSON_DRAW_MAX_COMMANDS) return 0;
    for (uint32_t i = 0; i < count; ++i) {
        const auto& c = commands[i];
        if (c.kind < CRIMSON_DRAW_TEXT_UTF8 || c.kind > CRIMSON_DRAW_FILL_RECT_GRADIENT ||
            !std::isfinite(c.left) || !std::isfinite(c.top) || !std::isfinite(c.right) || !std::isfinite(c.bottom) ||
            !std::isfinite(c.stroke_width) || !std::isfinite(c.radius) || c.radius < 0 ||
            (c.kind != CRIMSON_DRAW_LINE && (c.right <= c.left || c.bottom <= c.top)) ||
            (c.kind == CRIMSON_DRAW_TEXT_UTF8 && !c.utf8) || (c.kind == CRIMSON_DRAW_TEXT_WIDE && !c.wide)) return 0;
        if (c.kind == CRIMSON_DRAW_BGRA && (!c.pixels || !c.pixel_width || !c.pixel_height ||
            c.pixel_width * 4ull > c.stride || uint64_t(c.stride) * c.pixel_height > c.byte_count)) return 0;
    }
    if (sink.append) return sink.append(sink.context, commands, count);
    Microsoft::WRL::ComPtr<gfx::Brush> brush;
    for (uint32_t i = 0; i < count; ++i) {
        const auto& c = commands[i];
        const auto rect = gfx::MakeRect(c.left, c.top, c.right, c.bottom);
        const float w = c.right - c.left, h = c.bottom - c.top;
        if (c.kind == CRIMSON_DRAW_TEXT_UTF8 || c.kind == CRIMSON_DRAW_TEXT_WIDE) {
            const int result = c.kind == CRIMSON_DRAW_TEXT_UTF8
                ? cmm::DrawTextUtf8Ex(target, c.utf8, c.left, c.top, w, h, c.text_style)
                : cmm::DrawTextWideEx(target, c.wide, c.left, c.top, w, h, c.text_style);
            if (!result) return 0;
            continue;
        }
        if (c.kind == CRIMSON_DRAW_BGRA) {
            Microsoft::WRL::ComPtr<gfx::Bitmap> bitmap;
            // 预乘 BGRA 像素直接注册为位图，随后按目的大小绘制。
            // Premultiplied BGRA pixels register straight as a bitmap and are then drawn into the destination rect.
            if (!target->CreateBitmapFromPixels(c.pixels, c.pixel_width, c.pixel_height, c.stride, &bitmap)) return 0;
            target->DrawBitmap(bitmap.Get(), rect);
            continue;
        }
        const auto color = gfx::MakeColor(c.color.r / 255.f, c.color.g / 255.f, c.color.b / 255.f, c.color.a / 255.f);
        // 直接目标路径没有 GPU 实例批次，用等价的线性渐变画刷绘制双色矩形。
        // The direct-target path has no GPU instance batch, so draw the two-stop rectangle with an equivalent brush.
        if (c.kind == CRIMSON_DRAW_FILL_RECT_GRADIENT) {
            const auto stop = [](CrimsonColorRGBA value) {
                return gfx::MakeColor(value.r / 255.f, value.g / 255.f, value.b / 255.f, value.a / 255.f);
            };
            Microsoft::WRL::ComPtr<gfx::Brush> gradient;
            // 端点与 GPU 路径一致：gradient_vertical 非零沿垂直方向，零沿水平方向。
            // The endpoints match the GPU path: a nonzero gradient_vertical fades down, zero across.
            const auto from = gfx::MakePoint(c.left, c.top);
            const auto to = c.gradient_vertical != 0.f ? gfx::MakePoint(c.left, c.bottom) : gfx::MakePoint(c.right, c.top);
            if (!target->CreateLinearGradientBrush(stop(c.color), stop(c.color_secondary), from, to, &gradient)) return 0;
            target->FillRectangle(rect, gradient.Get());
            continue;
        }
        if (!brush && FAILED(target->CreateSolidColorBrush(color, &brush))) return 0;
        brush->SetColor(color);
        const auto round = gfx::MakeRoundedRect(rect, c.radius, c.radius);
        const auto ellipse = gfx::MakeEllipse(gfx::MakePoint(c.left + w * .5f, c.top + h * .5f), w * .5f, h * .5f);
        const float stroke = c.stroke_width > 0 ? c.stroke_width : 1.f;
        switch (c.kind) {
        case CRIMSON_DRAW_LINE: target->DrawLine({c.left, c.top}, {c.right, c.bottom}, brush.Get(), stroke); break;
        case CRIMSON_DRAW_RECT: target->DrawRectangle(rect, brush.Get(), stroke); break;
        case CRIMSON_DRAW_FILL_RECT: target->FillRectangle(rect, brush.Get()); break;
        case CRIMSON_DRAW_ROUNDED_RECT: target->DrawRoundedRectangle(round, brush.Get(), stroke); break;
        case CRIMSON_DRAW_FILL_ROUNDED_RECT: target->FillRoundedRectangle(round, brush.Get()); break;
        case CRIMSON_DRAW_ELLIPSE: target->DrawEllipse(ellipse, brush.Get(), stroke); break;
        case CRIMSON_DRAW_FILL_ELLIPSE: target->FillEllipse(ellipse, brush.Get()); break;
        default: return 0;
        }
    }
    return 1;
}

const CrimsonModMenuApiV1 kApiV1 = {
    CRIMSON_MOD_MENU_API_VERSION_1,
    sizeof(CrimsonModMenuApiV1),
    &Register,
    &Unregister,
    &SetBindingFilter,
    &UpdateItem,
    &CreateTextEditor,
    &DestroyTextEditor,
    &DefaultTextEditorStyle,
    [](CrimsonTextEditorHandle, void*, float, float, float, float, const CrimsonTextEditorStyle*) -> uint32_t { return RetiredDraw<0>("draw_text_editor"); },
    &GetTextEditorText,
    &SetTextEditorText,
    &FocusTextEditor,
    &UpdateTabContent,
    &SetSectionVisible,
    &OpenCustomPage,
    &CloseCustomPage,
    &GetVisibleItems,
    &IsMenuOpen,
    [](void*, const char*, float, float, float, float, const CrimsonDrawTextParams*) { return RetiredDraw<1>("draw_text_utf8"); },
    [](void*, const wchar_t*, float, float, float, float, const CrimsonDrawTextParams*) { return RetiredDraw<2>("draw_text_wide"); },
    &Refresh,
    &SetItemCallbacks,
    [](const char*, const char*, const CrimsonOverlayLayer*) { return RetiredDraw<3>("set_overlay_layer"); },
    &ShowDialog,
    &CloseDialog,
    &SetTabActions,
    &SetTabManaged,
    &SetItemPresentation,
    &SetItemIcon,
    &SetTableCellStyles,
    &CopyActiveLanguage,
    &OverlayState,
    [](wchar_t* family, uint32_t size, void** collection) {
        if (family && size) *family = 0;
        if (collection) *collection = nullptr;
        return RetiredDraw<4>("copy_game_font");
    },
    []() -> uint64_t { return RetiredDraw<5>("game_font_revision"); },
    &EnableHostPersistence,
    &GetStoredValue,
    &SetItemChart,
    &PushChartSample,
    &ShowToast,
    &CancelToast,
    [](const char* mod, const char* id, const CrimsonHotkeyListener* listener) {
        return cmm::api::Guarded("SetHotkeyListener",0,[&] { return mod && id && cmm::ModRegistry::Instance().SetHotkeyListener(mod,id,listener) ? 1 : 0; });
    },
    [](const char* mod, const char* id, int enabled) {
        return cmm::api::Guarded("SetHotkeyEnabled",0,[&] { return mod && id && cmm::ModRegistry::Instance().SetHotkeyEnabled(mod,id,enabled!=0) ? 1 : 0; });
    },
    [] { return int(cmm::audio::Available()); },
    [](uint32_t sound,float volume) { return int(cmm::audio::Play(sound,volume)); },
    [](const char* event,float volume) { return int(cmm::audio::PlayEvent(event,volume)); },
    &cmm::audio::EventName,
    [](const char* mod, CrimsonToastHandle handle, const CrimsonToast* toast) {
        return cmm::api::Guarded("UpdateToast",0,[&] { return mod && toast && cmm::ModRegistry::Instance().UpdateToast(mod,handle,toast) ? 1 : 0; });
    },
    [](const char* mod, CrimsonToastHandle handle) {
        return cmm::api::Guarded("DismissToast",0,[&] { return mod && cmm::ModRegistry::Instance().DismissToast(mod,handle) ? 1 : 0; });
    },
    &SetItemTooltip,
    &ShowKnowledgePopup,
    &SetItemRadial,
    [](const char* mod, const CrimsonInputDialogOptions* options) {
        return cmm::api::Guarded("ShowInputDialog", CrimsonDialogHandle{}, [&] {
            return mod && options ? cmm::ModRegistry::Instance().ShowInputDialog(mod, *options, false) : 0;
        });
    },
    [](const char* mod, const CrimsonInputDialogOptions* options) {
        return cmm::api::Guarded("ShowMultilineInputDialog", CrimsonDialogHandle{}, [&] {
            return mod && options ? cmm::ModRegistry::Instance().ShowInputDialog(mod, *options, true) : 0;
        });
    },
    [](const char* mod, const char* page, const CrimsonCustomPageOptions* options) {
        return cmm::api::Guarded("OpenCustomPageEx", 0, [&] {
            return mod && page && options && options->struct_size == sizeof(*options) &&
                cmm::ModRegistry::Instance().OpenCustomPage(mod, page, &options->callbacks, options->user_data, options->flags) ? 1 : 0;
        });
    },
    [](const char* mod) {
        return cmm::api::Guarded("IsModEnabled", -1, [&] {
            return mod && cmm::SafeModId(mod) ? (cmm::ModRegistry::Instance().IsModEnabled(mod) ? 1 : 0) : -1;
        });
    },
    [](const char* mod, CrimsonModEnabledChangedFn callback, void* user, uint32_t flags) {
        return cmm::api::Guarded("SetEnabledListener", 0, [&] {
            return mod && cmm::ModRegistry::Instance().SetModEnabledListener(mod, callback, user, flags) ? 1 : 0;
        });
    },
    [](const char* mod, CrimsonModDiscardChangesFn callback, void* user) {
        return cmm::api::Guarded("SetDiscardCallback", 0, [&] {
            return mod && cmm::ModRegistry::Instance().SetDiscardCallback(mod, callback, user) ? 1 : 0;
        });
    },
    &SetItemRadialOptions,
    &SetItemRadialState,
    [](const char* mod, const char* tab, CrimsonTabScrollMode mode, float offset) {
        return cmm::api::Guarded("ScrollTab", 0, [&] {
            return mod && tab && cmm::ModRegistry::Instance().ScrollTab(mod, tab, mode, offset) ? 1 : 0;
        });
    },
    [](const char* mod, const char* tab, CrimsonTabScrollState* state) {
        return cmm::api::Guarded("GetTabScroll", 0, [&] {
            return mod && tab && state && cmm::ModRegistry::Instance().GetTabScroll(mod, tab, *state) ? 1 : 0;
        });
    },
    [](const char* mod, const CrimsonModLogConfig* config) {
        return cmm::api::Guarded("ConfigureModLog", 0, [&] {
            return mod && cmm::ModLogStore::Instance().Configure(mod, config) ? 1 : 0;
        });
    },
    [](const char* mod, CrimsonLogLevel level, const char* category, const char* message) {
        return cmm::api::Guarded("LogModMessage", 0, [&] {
            return mod && message && cmm::ModLogStore::Instance().Log(mod, level, category, message) ? 1 : 0;
        });
    },
    [](const char* mod) {
        return cmm::api::Guarded("FlushModLog", 0, [&] {
            return mod && cmm::ModLogStore::Instance().Flush(mod) ? 1 : 0;
        });
    },
    [](const char* mod, char* out_path, uint32_t capacity) {
        return cmm::api::Guarded("CopyModLogPath", uint32_t{0}, [&] {
            return mod ? cmm::ModLogStore::Instance().CopyLogPath(mod, out_path, capacity) : uint32_t{0};
        });
    },
    [](const char* module_name, CrimsonModuleInfo* out_info) {
        return cmm::api::Guarded("ScanModuleInfo", 0, [&] {
            return cmm::scanner::QueryModuleInfo(module_name, out_info) ? 1 : 0;
        });
    },
    [](const CrimsonScanRequest* request, CrimsonScanResult* out_result) {
        return cmm::api::Guarded("ScanPattern", 0, [&] {
            return cmm::scanner::ScanPattern(request, out_result) ? 1 : 0;
        });
    },
    [](const CrimsonScanResolveRequest* request, CrimsonScanResolveResult* out_result) {
        return cmm::api::Guarded("ScanResolve", 0, [&] {
            return cmm::scanner::ResolveAddress(request, out_result) ? 1 : 0;
        });
    },
    [](const CrimsonRttiVtableRequest* request, CrimsonRttiVtableResult* out_result) {
        return cmm::api::Guarded("ScanRttiVtable", 0, [&] {
            return cmm::scanner::FindRttiVtable(request, out_result) ? 1 : 0;
        });
    },
    [](const char* mod, const CrimsonHookRequest* request) {
        return cmm::api::Guarded("InstallHook", CrimsonHookHandle{0}, [&] {
            return cmm::hook::ManagedHookManager::Instance().Install(mod, request);
        });
    },
    [](const char* mod, const CrimsonHookRequest* requests, uint32_t count, CrimsonHookHandle* out_handles) {
        return cmm::api::Guarded("InstallHooks", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().InstallBatch(mod, requests, count, out_handles) ? 1 : 0;
        });
    },
    [](const char* mod, const char* module_name, const char* proc_name, const CrimsonHookRequest* request) {
        return cmm::api::Guarded("InstallExportHook", CrimsonHookHandle{0}, [&] {
            return cmm::hook::ManagedHookManager::Instance().InstallExport(mod, module_name, proc_name, request);
        });
    },
    [](const char* mod, const CrimsonRttiVtableRequest* rtti_req, const CrimsonHookRequest* hook_req, CrimsonRttiVtableResult* out_rtti) {
        return cmm::api::Guarded("InstallRttiVtableHook", CrimsonHookHandle{0}, [&] {
            return cmm::hook::ManagedHookManager::Instance().InstallRttiVtable(mod, rtti_req, hook_req, out_rtti);
        });
    },
    [](const char* mod, const CrimsonScanRequest* scan_req, const CrimsonHookRequest* hook_req, CrimsonScanResult* out_scan) {
        return cmm::api::Guarded("ScanAndInstallHook", CrimsonHookHandle{0}, [&] {
            return cmm::hook::ManagedHookManager::Instance().ScanAndInstall(mod, scan_req, hook_req, out_scan);
        });
    },
    [](const char* mod, CrimsonHookHandle handle) {
        return cmm::api::Guarded("EnableHook", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().Enable(mod, handle) ? 1 : 0;
        });
    },
    [](const char* mod, CrimsonHookHandle handle) {
        return cmm::api::Guarded("DisableHook", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().Disable(mod, handle) ? 1 : 0;
        });
    },
    [](const char* mod, const CrimsonHookHandle* handles, uint32_t count, int enabled) {
        return cmm::api::Guarded("SetHooksEnabled", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().SetBatchEnabled(mod, handles, count, enabled != 0) ? 1 : 0;
        });
    },
    [](const char* mod, CrimsonHookHandle handle, int32_t new_priority) {
        return cmm::api::Guarded("SetHookPriority", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().SetPriority(mod, handle, new_priority) ? 1 : 0;
        });
    },
    [](const char* mod, CrimsonHookHandle handle) {
        return cmm::api::Guarded("RemoveHook", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().Remove(mod, handle) ? 1 : 0;
        });
    },
    [](const char* mod) {
        return cmm::api::Guarded("RemoveModHooks", 0, [&] {
            if (!mod || !cmm::SafeModId(mod)) return 0;
            return cmm::hook::ManagedHookManager::Instance().RemoveModHooks(mod) ? 1 : 0;
        });
    },
    [](CrimsonHookHandle handle, CrimsonHookInfo* out_info) {
        return cmm::api::Guarded("GetHookInfo", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().GetInfo(handle, out_info) ? 1 : 0;
        });
    },
    [](void* target, int is_vtable_slot, CrimsonHookInfo* out_infos, uint32_t max_count, uint32_t* out_total) {
        return cmm::api::Guarded("ListTargetHooks", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().ListTargetHooks(target, is_vtable_slot != 0, out_infos, max_count, out_total) ? 1 : 0;
        });
    },
    [](const void* target, CrimsonDetourInfo* out_info) {
        return cmm::api::Guarded("InspectTargetDetour", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().InspectTargetDetour(target, out_info) ? 1 : 0;
        });
    },
    [](const char* mod, CrimsonHookInfo* out_infos, uint32_t max_count, uint32_t* out_total) {
        return cmm::api::Guarded("ListModHooks", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().ListModHooks(mod, out_infos, max_count, out_total) ? 1 : 0;
        });
    },
    [](CrimsonHookDiagnostics* out_diag) {
        return cmm::api::Guarded("GetHookDiagnostics", 0, [&] {
            return cmm::hook::ManagedHookManager::Instance().GetDiagnostics(out_diag) ? 1 : 0;
        });
    },
    // 已移除的帧信息查询：槽位恒返回 0，只为保持后续成员偏移不变
    // Retired frame-info query: the slot always returns 0 only so later members keep their offsets
    &GetOverlayFrameInfo,
    &GetModDataDir,
    &GetModFilePath,
    &FileOpen,
    &FileRead,
    &FileWrite,
    &FileSeek,
    &FileSize,
    &FileFlush,
    &FileClose,
    &FileReplace,
    &FileDelete,
    &FileExists,
    &FileImportLegacy,
    [](const char* mod, const char* source, const char* target, int overwrite) {
        return cmm::api::Guarded("FileCopy", 0, [&] { return mod && cmm::ModFileCopy(mod, source, target, overwrite != 0) ? 1 : 0; });
    },
    [](const void* data, uint32_t bytes) {
        return cmm::api::Guarded("IniParse", CrimsonIniHandle{0}, [&] { return cmm::ModIniParse(data, bytes); });
    },
    [](CrimsonIniHandle handle) {
        cmm::api::Guarded("IniRelease", 0, [&] { cmm::ModIniRelease(handle); return 1; });
    },
    [](CrimsonIniHandle handle, const char* section, const char* key, char* output, uint32_t capacity) {
        return cmm::api::Guarded("IniGet", int64_t{-1}, [&] { return cmm::ModIniGet(handle, section, key, output, capacity); });
    },
    [](CrimsonIniHandle handle, CrimsonIniVisitFn visit, void* context) {
        return cmm::api::Guarded("IniVisit", 0, [&] { return cmm::ModIniVisit(handle, visit, context); });
    },
    [](CrimsonIniHandle handle, const char* section, const char* key, const char* value) {
        return cmm::api::Guarded("IniSet", 0, [&] { return cmm::ModIniSet(handle, section, key, value); });
    },
    [](CrimsonIniHandle handle, const char* text, uint32_t bytes) {
        return cmm::api::Guarded("IniAppend", 0, [&] { return cmm::ModIniAppend(handle, text, bytes); });
    },
    [](CrimsonIniHandle handle, char* output, uint32_t capacity) {
        return cmm::api::Guarded("IniCopyText", int64_t{-1}, [&] { return cmm::ModIniCopyText(handle, output, capacity); });
    },
    [](const char* mod, const char* relative, const char* defaults, uint32_t bytes, CrimsonIniUpdateFn update, void* context) {
        return cmm::api::Guarded("IniUpdate", 0, [&] { return mod ? cmm::ModIniUpdate(mod, relative, defaults, bytes, update, context) : 0; });
    },
    [](const void* pointer, size_t bytes) { return cmm::scanner::IsReadableMemory(pointer, bytes) ? 1 : 0; },
    [](const void* pointer) { return cmm::scanner::IsExecutableMemory(pointer) ? 1 : 0; },
    [](const char* mod, const char* name, uint32_t maximum, char* output, uint32_t capacity, uint32_t* bytes, uint64_t* revision) {
        return cmm::api::Guarded("ReadModLog", 0, [&] { return cmm::ModLogStore::Instance().Read(mod, name, maximum, output, capacity, bytes, revision); });
    },
    [](const char* mod, CrimsonModLogVisitFn visitor, void* context) {
        return cmm::api::Guarded("VisitModLogs", 0, [&] { return cmm::ModLogStore::Instance().Visit(mod, visitor, context); });
    },
    &cmm::OverlayInput::ReadKeyDown,
    &cmm::OverlayInput::ReadGamepad,
    [](const void* address, CrimsonMemoryRegion* region) { return cmm::scanner::QueryMemoryRegion(address, region) ? 1 : 0; },
    [](const void* source, void* destination, size_t bytes) { return cmm::scanner::ReadMemory(source, destination, bytes) ? 1 : 0; },
    [](const char* mod, int32_t hookId, void* callback, uint32_t threadId) -> void* {
        return cmm::api::Guarded("InstallWindowsHook", static_cast<void*>(nullptr), [&] {
            return mod ? cmm::hook::ManagedHookManager::Instance().InstallWindowsHook(mod, hookId, callback, threadId) : nullptr;
        });
    },
    [](const char* mod, void* handle) {
        return cmm::api::Guarded("RemoveWindowsHook", 0, [&] {
            return mod && cmm::hook::ManagedHookManager::Instance().RemoveWindowsHook(mod, handle) ? 1 : 0;
        });
    },
    [](const char* module, CrimsonImportVisitFn visitor, void* context) {
        return cmm::api::Guarded("ScanImports", 0, [&] { return cmm::scanner::VisitImports(module, visitor, context) ? 1 : 0; });
    },
    [](const char* module) {
        return cmm::api::Guarded("PrepareHookMemory", 0, [&] { return cmm::hook::PrepareModuleHookMemory(module) ? 1 : 0; });
    },
    []() { return cmm::Overlay::Instance().GetOverlayBackend(); },
    &SetModKeyHints,
    [](const char* mod, const char* tab, const char* item, CrimsonFunctionIcon icon) {
        return cmm::api::Guarded("SetItemFunctionIcon", 0, [&] {
            return mod && tab && item && cmm::ModRegistry::Instance().SetItemIcon(mod, tab, item, nullptr, icon) ? 1 : 0;
        });
    },
    &cmm::ModRegistry::ReportSaveFailure,
    // 输入捕获沿用宿主热键隔离边界，覆盖主菜单、轮盘、独立弹窗与关闭过渡。
    // Input capture reuses the host hotkey isolation boundary, covering the main menu, the radial, standalone dialogs and close transitions.
    [] { return cmm::Overlay::Instance().BlocksModHotkeys() ? 1 : 0; },
    [](const CrimsonModRegistration* reg, uint64_t owner) {
        return cmm::api::Guarded("RegisterModOwned", uint64_t{}, [&]() -> uint64_t {
            if (!cmm::ModRegistry::Instance().RegisterMod(reg, &owner)) return 0;
            cmm::LogInfo("Registered mod id='%s'", reg->mod_id);
            return owner;
        });
    },
    [](const char* mod, uint64_t owner) { return owner ? UnregisterRegistration(mod, owner) : 0; },
    [](const char* mod, const char* page, const CrimsonCustomPageOptions* options, const CrimsonCallbackLifetime* lifetime) {
        return cmm::api::Guarded("OpenCustomPageOwned", 0, [&] {
            if (!mod || !page || !options || options->struct_size != sizeof(*options)) return 0;
            auto data = RetainCallbackData(options->user_data, lifetime);
            return data && cmm::ModRegistry::Instance().OpenCustomPage(
                mod, page, &options->callbacks, options->user_data, options->flags, std::move(data)) ? 1 : 0;
        });
    },
    [](const char*, const char*, const CrimsonOverlayLayer*, const CrimsonCallbackLifetime*) { return RetiredDraw<6>("set_overlay_layer_owned"); },
    [](const CrimsonDrawCommand* commands, uint32_t count) {
        return cmm::api::Guarded("SubmitDrawCommands", 0, [&] { return SubmitDrawCommands(commands, count); });
    },
    [](CrimsonTextEditorHandle editor, float x, float y, float width, float height, const CrimsonTextEditorStyle* style) {
        return cmm::api::Guarded("DrawEditor", uint32_t{}, [&] {
            return cmm::api::drawTarget ? cmm::ui::DrawTextEditor(editor, cmm::api::drawTarget, x, y, width, height, style) : 0u;
        });
    },
    [](CrimsonFontInfo* info) {
        return cmm::api::Guarded("GetFontInfo", 0, [&] {
            if (!info || info->struct_size < sizeof(*info)) return 0;
            auto& fonts = cmm::FontLoader::Instance();
            const auto revision = fonts.GameFontRevision();
            const auto family = fonts.ResolveFontFamilyForLanguage(cmm::I18nManager::Instance().GetActiveLanguage());
            if (family.empty() || family.size() >= std::size(info->family) || revision != fonts.GameFontRevision()) return 0;
            info->revision = revision;
            std::copy_n(family.c_str(), family.size() + 1, info->family);
            return 1;
        });
    },
    [](const char* mod, const char* id, const CrimsonDrawLayer* config) {
        return cmm::api::Guarded("SetDrawLayer", 0, [&] {
            if (!mod || !id) return 0;
            auto& registry = cmm::ModRegistry::Instance();
            if (!config) return registry.UnregisterOverlayLayer(mod, id) ? 1 : 0;
            if (config->struct_size < sizeof(*config)) return 0;
            const auto& layer = config->layer;
            const bool content = (layer.fields & CRIMSON_OVERLAY_CONTENT) != 0;
            if (content && (!!config->present == !!layer.on_render)) return 0;
            if (!content && (config->present || config->lifetime)) return 0;
            std::shared_ptr<void> data;
            if (config->lifetime) {
                data = RetainCallbackData(layer.user_data, config->lifetime);
                if (!data) return 0;
            }
            return registry.SetOverlayLayer(mod, id, &layer, std::move(data), config->present) ? 1 : 0;
        });
    },
};
}

namespace cmm::api {
int CopyV1(void* out_api, std::uint32_t out_size) {
    if (!out_api || out_size < CRIMSON_MOD_MENU_API_V1_BASE_SIZE ||
        (out_size < sizeof(kApiV1) && (out_size - CRIMSON_MOD_MENU_API_V1_BASE_SIZE) % sizeof(void*) != 0)) return 0;
    auto copy = kApiV1;
    copy.struct_size = static_cast<uint32_t>(std::min<size_t>(out_size, sizeof(copy)));
    std::memcpy(out_api, &copy, copy.struct_size);
    return 1;
}
}
