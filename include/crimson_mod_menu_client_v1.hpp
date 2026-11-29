// v1 客户端一次协商后复用函数表；模组对象绑定 ID，减少重复参数。
// The v1 client negotiates once and reuses its table; mod objects bind IDs to reduce repeated arguments.
#pragma once
#include "crimson_mod_menu_api_v1.h"
#include "crimson_mod_menu_hotkey_api.h"
#include "crimson_mod_menu_audio_api.h"
#include "crimson_mod_menu_toast_api.h"
#include <windows.h>
#include <string>
#include <utility>

namespace crimson::v1 {
namespace detail {
inline HMODULE HostModule() {
    const auto host = GetModuleHandleW(L"CrimsonModMenu.asi");
    return host ? host : GetModuleHandleW(nullptr);
}
}

// 只接受完整精确版本；失败清零且可重试，不回退未发布旧接口。
// Accept only a complete exact version; failures clear output and permit retry without unreleased legacy fallback.
inline bool LoadApi(CrimsonModMenuApiV1& out, HMODULE host = detail::HostModule()) {
    out = {};
    if (!host) return false;
    const auto query = reinterpret_cast<CrimsonModMenuGetApiFn>(GetProcAddress(host, "CrimsonModMenu_GetApi"));
    if (!query) return false;
    CrimsonModMenuApiV1 api{};
    if (!query(CRIMSON_MOD_MENU_API_VERSION_1, &api, sizeof(api)) ||
        api.api_version != CRIMSON_MOD_MENU_API_VERSION_1 || api.struct_size != sizeof(api)) return false;
    if (!(api.register_mod &&
        api.unregister_mod &&
        api.set_binding_filter &&
        api.update_item &&
        api.create_text_editor &&
        api.destroy_text_editor &&
        api.default_text_editor_style &&
        api.draw_text_editor &&
        api.get_text_editor_text &&
        api.set_text_editor_text &&
        api.focus_text_editor &&
        api.update_tab_content &&
        api.set_section_visible &&
        api.open_custom_page &&
        api.close_custom_page &&
        api.get_visible_items &&
        api.is_menu_open &&
        api.draw_text_utf8 &&
        api.draw_text_wide &&
        api.refresh &&
        api.set_item_callbacks &&
        api.set_overlay_layer &&
        api.show_dialog &&
        api.close_dialog)) return false;
    out = api;
    return true;
}

// 可选扩展缺失不影响基础连接，输出始终在失败时清零。
// A missing optional extension leaves base connectivity intact and always clears output on failure.
inline bool LoadHotkeyApi(CrimsonHotkeyApiV1& out, HMODULE host = detail::HostModule()) {
    out = {};
    if (!host) return false;
    const auto query = reinterpret_cast<CrimsonModMenuGetHotkeyApiFn>(GetProcAddress(host, "CrimsonModMenu_GetHotkeyApi"));
    CrimsonHotkeyApiV1 api{};
    if (!query || !query(CRIMSON_HOTKEY_API_VERSION_1, &api, sizeof(api)) ||
        api.api_version != CRIMSON_HOTKEY_API_VERSION_1 || api.struct_size != sizeof(api) ||
        !api.set_listener || !api.set_enabled) return false;
    out = api;
    return true;
}

// 音效为可选扩展，严格核对版本与完整表；连接失败不保留旧指针。
// Audio is optional; validate the exact version and complete table and clear stale pointers on failure.
inline bool LoadAudioApi(CrimsonAudioApiV1& out, HMODULE host = detail::HostModule()) {
    out = {};
    if (!host) return false;
    const auto query = reinterpret_cast<CrimsonModMenuGetAudioApiFn>(GetProcAddress(host, "CrimsonModMenu_GetAudioApi"));
    CrimsonAudioApiV1 api{};
    if (!query || !query(CRIMSON_AUDIO_API_VERSION_1, &api, sizeof(api)) ||
        api.api_version != CRIMSON_AUDIO_API_VERSION_1 || api.struct_size != sizeof(api) ||
        !api.is_available || !api.play || !api.play_event || !api.event_name) return false;
    out = api;
    return true;
}

// 通知导出为可选扩展；旧宿主缺少导出时三个指针均为空。
// Toast exports are an optional extension; on older hosts without them all three pointers stay null.
struct ToastApi {
    CrimsonModMenuShowToastFn show = nullptr;
    CrimsonModMenuDismissToastFn dismiss = nullptr;
    CrimsonModMenuUpdateToastFn update = nullptr;
};
inline bool LoadToastApi(ToastApi& out, HMODULE host = detail::HostModule()) {
    out = {};
    if (!host) return false;
    ToastApi api{};
    api.show = reinterpret_cast<CrimsonModMenuShowToastFn>(GetProcAddress(host, "CrimsonModMenu_ShowToast"));
    api.dismiss = reinterpret_cast<CrimsonModMenuDismissToastFn>(GetProcAddress(host, "CrimsonModMenu_DismissToast"));
    api.update = reinterpret_cast<CrimsonModMenuUpdateToastFn>(GetProcAddress(host, "CrimsonModMenu_UpdateToast"));
    if (!api.show || !api.dismiss || !api.update) return false;
    out = api;
    return true;
}

class Client {
public:
    bool Connect(HMODULE host = detail::HostModule()) {
        hotkeys_ = {};
        audio_ = {};
        toasts_ = {};
        if (!LoadApi(api_, host)) return false;
        LoadHotkeyApi(hotkeys_, host);
        LoadAudioApi(audio_, host);
        LoadToastApi(toasts_, host);
        return true;
    }
    explicit operator bool() const noexcept { return api_.register_mod != nullptr; }
    const CrimsonModMenuApiV1& Api() const noexcept { return api_; }
    const CrimsonHotkeyApiV1& HotkeyApi() const noexcept { return hotkeys_; }
    bool HasHotkeys() const noexcept { return hotkeys_.set_listener != nullptr; }
    const CrimsonAudioApiV1& AudioApi() const noexcept { return audio_; }
    bool HasAudio() const noexcept { return audio_.play != nullptr; }
    bool IsAudioAvailable() const { return audio_.is_available && audio_.is_available(); }
    const ToastApi& Toasts() const noexcept { return toasts_; }
    bool HasToasts() const noexcept { return toasts_.show != nullptr; }
    bool PlaySound(CrimsonUiSound sound, float volume = 1.0f) const {
        return audio_.play && audio_.play(static_cast<uint32_t>(sound), volume);
    }
    bool PlaySound(const char* event_name, float volume = 1.0f) const {
        return audio_.play_event && audio_.play_event(event_name, volume);
    }
    bool RefreshMods() const { return api_.refresh && api_.refresh(nullptr, nullptr, CRIMSON_REFRESH_MOD_LIST); }
    bool IsMenuOpen() const { return api_.is_menu_open && api_.is_menu_open(); }
    bool DrawText(void* target, const char* text, float x, float y, float w, float h, const CrimsonDrawTextParams* params = nullptr) const {
        return api_.draw_text_utf8 && api_.draw_text_utf8(target, text, x, y, w, h, params);
    }
    bool DrawText(void* target, const wchar_t* text, float x, float y, float w, float h, const CrimsonDrawTextParams* params = nullptr) const {
        return api_.draw_text_wide && api_.draw_text_wide(target, text, x, y, w, h, params);
    }
private:
    CrimsonModMenuApiV1 api_{};
    CrimsonHotkeyApiV1 hotkeys_{};
    CrimsonAudioApiV1 audio_{};
    ToastApi toasts_{};
};

// Client 必须比 Mod 活得更久；显式注册与注销，析构不调用宿主。
// Client must outlive Mod; registration and removal are explicit and destruction never calls the host.
class Mod {
public:
    Mod(const Client& client, std::string id) : client_(client), id_(std::move(id)) {}
    bool Register(CrimsonModRegistration registration = {}) const {
        registration.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
        registration.struct_size = sizeof(registration);
        registration.mod_id = id_.c_str();
        return Api().register_mod && Api().register_mod(&registration);
    }
    bool Unregister() const { return Api().unregister_mod && Api().unregister_mod(id_.c_str()); }
    bool Refresh(const char* tab = nullptr, CrimsonRefreshScope scope = CRIMSON_REFRESH_MOD) const {
        if (tab && *tab && scope == CRIMSON_REFRESH_MOD) scope = CRIMSON_REFRESH_TAB;
        return Api().refresh && Api().refresh(id_.c_str(), tab, scope);
    }
    bool SetTabContent(const char* tab, const CrimsonModTabContent* content) const {
        return Api().update_tab_content && Api().update_tab_content(id_.c_str(), tab, content);
    }
    bool UpdateItem(const char* tab, const CrimsonModSettingItem& item, const char* target_key = nullptr) const {
        return Api().update_item && Api().update_item(id_.c_str(), tab, target_key ? target_key : item.key, &item);
    }
    bool SetSectionVisible(const char* tab, const char* section, bool visible) const {
        return Api().set_section_visible && Api().set_section_visible(id_.c_str(), tab, section, visible);
    }
    bool SetBindingFilter(const char* tab, const char* item, const CrimsonBindingFilter* filter) const {
        return Api().set_binding_filter && Api().set_binding_filter(id_.c_str(), tab, item, filter);
    }
    bool SetItemCallbacks(const char* item, const CrimsonItemCallbacks* callbacks) const {
        return Api().set_item_callbacks && Api().set_item_callbacks(id_.c_str(), item, callbacks);
    }
    bool SetHotkeyListener(const char* id, const CrimsonHotkeyListener* listener) const {
        const auto set = client_.HotkeyApi().set_listener;
        return set && set(id_.c_str(), id, listener);
    }
    bool ListenHotkeys(const char* id, const char* const* bindings, uint32_t count,
                       CrimsonHotkeyCallbackFn callback, void* user = nullptr) const {
        const CrimsonHotkeyListener listener{sizeof(listener), bindings, count, nullptr, nullptr, callback, user, 0, 1};
        return SetHotkeyListener(id, &listener);
    }
    bool ListenHotkey(const char* id, const char* binding, CrimsonHotkeyCallbackFn callback,
                      void* user = nullptr) const {
        return ListenHotkeys(id, &binding, 1, callback, user);
    }
    bool ListenItemHotkey(const char* id, const char* tab, const char* item, CrimsonHotkeyCallbackFn callback,
                          void* user = nullptr) const {
        const CrimsonHotkeyListener listener{sizeof(listener), nullptr, 0, tab, item, callback, user, 0, 1};
        return SetHotkeyListener(id, &listener);
    }
    bool SetHotkeyEnabled(const char* id, bool enabled) const {
        const auto set = client_.HotkeyApi().set_enabled;
        return set && set(id_.c_str(), id, enabled);
    }
    bool RemoveHotkeyListener(const char* id) const { return SetHotkeyListener(id, nullptr); }
    bool SetOverlay(const char* layer, const CrimsonOverlayLayer* config) const {
        return Api().set_overlay_layer && Api().set_overlay_layer(id_.c_str(), layer, config);
    }
    bool OpenPage(const char* page, const CrimsonModCustomPageCallbacks& callbacks, void* user = nullptr) const {
        return Api().open_custom_page && Api().open_custom_page(id_.c_str(), page, &callbacks, user);
    }
    bool ClosePage() const { return Api().close_custom_page && Api().close_custom_page(id_.c_str()); }
    bool GetVisibleItems(CrimsonVisibleItemInfo* items, uint32_t capacity, uint32_t* total) const {
        return Api().get_visible_items && Api().get_visible_items(id_.c_str(), items, capacity, total);
    }
    CrimsonDialogHandle ShowDialog(const CrimsonDialogOptions& options) const {
        return Api().show_dialog ? Api().show_dialog(id_.c_str(), &options) : 0;
    }
    bool CloseDialog(CrimsonDialogHandle dialog) const {
        return Api().close_dialog && Api().close_dialog(id_.c_str(), dialog);
    }
    // 返回通知 ID，0 表示被拒绝或宿主不支持通知。
    // Returns the toast ID, or 0 when rejected or when the host has no toast support.
    uint64_t ShowToast(const char* text, CrimsonToastSeverity severity = CRIMSON_TOAST_INFO, const char* title = nullptr,
                       uint32_t duration_ms = 0, uint32_t flags = 0) const {
        const CrimsonToast toast{sizeof(CrimsonToast), static_cast<uint32_t>(severity), title, text, duration_ms, flags};
        return ShowToast(toast);
    }
    uint64_t ShowToast(const CrimsonToast& toast) const {
        const auto show = client_.Toasts().show;
        return show ? show(id_.c_str(), &toast) : 0;
    }
    bool UpdateToast(uint64_t toast_id, const CrimsonToast& toast) const {
        const auto update = client_.Toasts().update;
        return update && update(id_.c_str(), toast_id, &toast);
    }
    bool DismissToast(uint64_t toast_id) const {
        const auto dismiss = client_.Toasts().dismiss;
        return dismiss && dismiss(id_.c_str(), toast_id);
    }
private:
    const CrimsonModMenuApiV1& Api() const { return client_.Api(); }
    const Client& client_;
    std::string id_;
};

// 编辑器保存创建时的函数表，移动后所有权唯一；宿主卸载前销毁所有编辑器。
// Editors retain their creating table and unique ownership across moves; destroy all editors before unloading the host.
class TextEditor {
public:
    TextEditor(const Client& client, const char* initial = "", uint32_t max_bytes = 4096, bool multiline = false) : api_(client.Api()) {
        if (api_.create_text_editor) handle_ = api_.create_text_editor(initial, max_bytes, multiline);
    }
    ~TextEditor() { Reset(); }
    TextEditor(const TextEditor&) = delete;
    TextEditor& operator=(const TextEditor&) = delete;
    TextEditor(TextEditor&& other) noexcept : api_(other.api_), handle_(std::exchange(other.handle_, 0)) {}
    TextEditor& operator=(TextEditor&& other) noexcept {
        if (this != &other) { Reset(); api_ = other.api_; handle_ = std::exchange(other.handle_, 0); }
        return *this;
    }
    uint32_t Draw(void* target, float x, float y, float w, float h, const CrimsonTextEditorStyle* style = nullptr) {
        return handle_ ? api_.draw_text_editor(handle_, target, x, y, w, h, style) : 0;
    }
    std::string GetText() const {
        const auto size = handle_ ? api_.get_text_editor_text(handle_, nullptr, 0) : 0;
        if (!size) return {};
        std::string text(size, '\0');
        if (api_.get_text_editor_text(handle_, text.data(), size) != size) return {};
        text.pop_back();
        return text;
    }
    bool SetText(const char* text) { return handle_ && api_.set_text_editor_text(handle_, text); }
    bool Focus() { return handle_ && api_.focus_text_editor(handle_); }
    static CrimsonTextEditorStyle DefaultStyle(const Client& client) {
        CrimsonTextEditorStyle style{};
        if (client.Api().default_text_editor_style) client.Api().default_text_editor_style(&style);
        return style;
    }
private:
    void Reset() { if (handle_ && api_.destroy_text_editor) api_.destroy_text_editor(std::exchange(handle_, 0)); }
    CrimsonModMenuApiV1 api_{};
    CrimsonTextEditorHandle handle_ = 0;
};
}
