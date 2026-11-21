#pragma once
#include "crimson_mod_menu_api.h"
#include <windows.h>
#include <xinput.h>
#include <charconv>
#include <string_view>

namespace crimson {

inline CrimsonSettingValue Value(const char* text) { CrimsonSettingValue v{}; v.type = CRIMSON_VALUE_STRING; v.str_val = text; return v; }
inline CrimsonSettingValue Value(int n) { CrimsonSettingValue v{}; v.type = CRIMSON_VALUE_INT; v.int_val = n; return v; }
inline CrimsonSettingValue Value(float n) { CrimsonSettingValue v{}; v.type = CRIMSON_VALUE_FLOAT; v.float_val = n; return v; }
inline CrimsonSettingValue Value(bool b) { CrimsonSettingValue v{}; v.type = CRIMSON_VALUE_BOOL; v.bool_val = b ? 1 : 0; return v; }
inline CrimsonSettingValue Value(CrimsonColorRGBA c) { CrimsonSettingValue v{}; v.type = CRIMSON_VALUE_COLOR; v.color_val = c; return v; }

inline CrimsonModSettingItem Item(CrimsonControlType kind, const char* key, const char* title, CrimsonSettingValue value = {}) {
    CrimsonModSettingItem i{};
    i.key = key;
    i.title = title;
    i.control_type = kind;
    i.current_value = value;
    i.default_value = value;
    return i;
}

inline CrimsonModSettingItem Toggle(const char* key, const char* title, bool def_val, const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_TOGGLE, key, title, Value(def_val));
    i.description = desc;
    return i;
}

inline CrimsonModSettingItem Slider(const char* key, const char* title, float def_val, float min_v, float max_v, float step = 0.05f, const char* fmt = "%.2f", const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_SLIDER, key, title, Value(def_val));
    i.description = desc;
    i.constraints.min_value = min_v;
    i.constraints.max_value = max_v;
    i.constraints.step = step;
    i.constraints.value_format = fmt;
    return i;
}

inline CrimsonModSettingItem IntSlider(const char* key, const char* title, int def_val, int min_v, int max_v, int step = 1, const char* fmt = "%d", const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_SLIDER, key, title, Value(def_val));
    i.description = desc;
    i.constraints.min_value = static_cast<float>(min_v);
    i.constraints.max_value = static_cast<float>(max_v);
    i.constraints.step = static_cast<float>(step);
    i.constraints.is_integer = 1;
    i.constraints.value_format = fmt;
    return i;
}

inline CrimsonModSettingItem Number(const char* key, const char* title, float def_val, float min_v, float max_v, float step = 1.0f, bool is_int = false, const char* fmt = nullptr, const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_NUMBER, key, title, is_int ? Value(static_cast<int>(def_val)) : Value(def_val));
    i.description = desc;
    i.constraints.min_value = min_v;
    i.constraints.max_value = max_v;
    i.constraints.step = step;
    i.constraints.is_integer = is_int ? 1 : 0;
    i.constraints.value_format = fmt ? fmt : (is_int ? "%d" : "%.2f");
    return i;
}

template <size_t N>
inline CrimsonModSettingItem Dropdown(const char* key, const char* title, int def_idx, const char* const (&opts)[N], const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_DROPDOWN, key, title, Value(def_idx));
    i.description = desc;
    i.constraints.options = opts;
    i.constraints.option_count = static_cast<uint32_t>(N);
    return i;
}

template <size_t N>
inline CrimsonModSettingItem EnumButton(const char* key, const char* title, int def_idx, const char* const (&opts)[N], const char* btn_text = "Apply", const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_ENUM_BUTTON, key, title, Value(def_idx));
    i.description = desc;
    i.constraints.options = opts;
    i.constraints.option_count = static_cast<uint32_t>(N);
    i.constraints.button_text = btn_text;
    return i;
}

inline CrimsonModSettingItem Button(const char* key, const char* title, const char* btn_text = "Run", const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_BUTTON, key, title);
    i.description = desc;
    i.constraints.button_text = btn_text;
    return i;
}

inline CrimsonModSettingItem Text(const char* key, const char* title, const char* def_val = "", uint32_t max_len = 64, const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_TEXT, key, title, Value(def_val));
    i.description = desc;
    i.constraints.max_length = max_len;
    return i;
}

inline CrimsonModSettingItem MultilineText(const char* key, const char* title, const char* def_val = "", uint32_t max_len = 512, const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_MULTILINE_TEXT, key, title, Value(def_val));
    i.description = desc;
    i.constraints.max_length = max_len;
    return i;
}

inline CrimsonModSettingItem Date(const char* key, const char* title, const char* def_yyyy_mm_dd = "2026-01-01", const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_DATE, key, title, Value(def_yyyy_mm_dd));
    i.description = desc;
    i.constraints.max_length = 10;
    return i;
}

inline CrimsonModSettingItem Time(const char* key, const char* title, const char* def_hh_mm_ss = "12:00:00", const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_TIME, key, title, Value(def_hh_mm_ss));
    i.description = desc;
    i.constraints.max_length = 8;
    return i;
}

inline CrimsonModSettingItem Keybind(const char* key, const char* title, const char* def_val = "", const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_KEYBIND, key, title, Value(def_val));
    i.description = desc;
    return i;
}

inline CrimsonModSettingItem GamepadBind(const char* key, const char* title, const char* def_val = "", const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_GAMEPAD_BIND, key, title, Value(def_val));
    i.description = desc;
    return i;
}

inline CrimsonModSettingItem Color(const char* key, const char* title, CrimsonColorRGBA def_val, const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_COLOR, key, title, Value(def_val));
    i.description = desc;
    return i;
}

inline CrimsonModSettingItem LongText(const char* key, const char* title, const char* body) {
    auto i = Item(CRIMSON_CONTROL_LONG_TEXT, key, title);
    i.description = body;
    i.read_only = 1;
    return i;
}

inline CrimsonModSettingItem CustomRow(const char* key, const char* title, float height = 64.0f, const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_CUSTOM_ROW, key, title);
    i.description = desc;
    i.constraints.custom_height = height;
    return i;
}

struct Binding { bool gamepad = false; unsigned code = 0, modifiers = 0; };
inline bool ParseBinding(std::string_view s, Binding& b) {
    const auto number = [](std::string_view token, unsigned& n) {
        if (token.empty()) return false;
        auto [p, ec] = std::from_chars(token.data(), token.data() + token.size(), n);
        return ec == std::errc{} && p == token.data() + token.size();
    };
    b = {};
    if (s.starts_with("Pad:")) { b.gamepad = true; return number(s.substr(4), b.code) && b.code && (b.code & ~0x3f3ffu) == 0; }
    if (!s.starts_with("Key:")) return false;
    s.remove_prefix(4);
    auto sep = s.find('+');
    return sep != s.npos && number(s.substr(0, sep), b.modifiers) && b.modifiers < 8 && number(s.substr(sep + 1), b.code) && b.code >= 8 && b.code <= 254;
}

inline unsigned PadButtons(const XINPUT_GAMEPAD& p) {
    return (p.wButtons & 0xf3ffu) | (p.bLeftTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD ? 65536u : 0u) | (p.bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD ? 131072u : 0u);
}

inline bool Matches(const Binding& b, unsigned modifiers, unsigned vk, bool keyDown, unsigned padButtons) {
    if (!b.code) return false;
    return b.gamepad ? (padButtons & b.code) == b.code : keyDown && vk == b.code && modifiers == b.modifiers;
}

namespace detail {
inline HMODULE HostModule() {
    HMODULE host = GetModuleHandleW(L"CrimsonModMenu.asi");
    return host ? host : GetModuleHandleW(nullptr);
}
} // namespace detail

inline bool Register(const CrimsonModRegistration* reg) {
    if (!reg) return false;
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuRegisterFn>(GetProcAddress(host, "CrimsonModMenu_Register")) : nullptr;
    return fn ? (fn(reg) != 0) : false;
}

inline bool Unregister(const char* mod_id) {
    if (!mod_id) return false;
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuUnregisterFn>(GetProcAddress(host, "CrimsonModMenu_Unregister")) : nullptr;
    return fn ? (fn(mod_id) != 0) : false;
}

inline bool RefreshTab(const char* mod_id, const char* tab_key = nullptr) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuRefreshTabFn>(GetProcAddress(host, "CrimsonModMenu_RefreshTab")) : nullptr;
    return fn ? (fn(mod_id, tab_key) != 0) : false;
}

inline void RefreshModList() {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuRefreshModListFn>(GetProcAddress(host, "CrimsonModMenu_RefreshModList")) : nullptr;
    if (fn) fn();
}

inline bool SetItemTitle(const char* mod_id, const char* tab_key, const char* item_key, const char* new_title) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuSetItemTitleFn>(GetProcAddress(host, "CrimsonModMenu_SetItemTitle")) : nullptr;
    return fn ? (fn(mod_id, tab_key, item_key, new_title) != 0) : false;
}

inline bool SetItemDescription(const char* mod_id, const char* tab_key, const char* item_key, const char* new_desc) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuSetItemDescriptionFn>(GetProcAddress(host, "CrimsonModMenu_SetItemDescription")) : nullptr;
    return fn ? (fn(mod_id, tab_key, item_key, new_desc) != 0) : false;
}

inline bool SetItemValue(const char* mod_id, const char* tab_key, const char* item_key, const CrimsonSettingValue& new_value) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuSetItemValueFn>(GetProcAddress(host, "CrimsonModMenu_SetItemValue")) : nullptr;
    return fn ? (fn(mod_id, tab_key, item_key, &new_value) != 0) : false;
}

inline bool RegisterButton(const char* mod_id, const char* item_key, CrimsonModButtonCallbackFn cb, void* user_data = nullptr) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuRegisterButtonFn>(GetProcAddress(host, "CrimsonModMenu_RegisterButton")) : nullptr;
    return fn ? (fn(mod_id, item_key, cb, user_data) != 0) : false;
}

inline bool RegisterItemActivated(const char* mod_id, const char* item_key, CrimsonModItemActivatedFn cb, void* user_data = nullptr) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuRegisterItemActivatedFn>(GetProcAddress(host, "CrimsonModMenu_RegisterItemActivated")) : nullptr;
    return fn ? (fn(mod_id, item_key, cb, user_data) != 0) : false;
}

inline bool UpdateTabs(const char* mod_id) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuUpdateTabsFn>(GetProcAddress(host, "CrimsonModMenu_UpdateTabs")) : nullptr;
    return fn ? (fn(mod_id) != 0) : false;
}

inline bool UpdateTabContent(const char* mod_id, const char* tab_key, const CrimsonModTabContent* new_content = nullptr) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuUpdateTabContentFn>(GetProcAddress(host, "CrimsonModMenu_UpdateTabContent")) : nullptr;
    return fn ? (fn(mod_id, tab_key, new_content) != 0) : false;
}

inline bool SetItemVisible(const char* mod_id, const char* tab_key, const char* item_key, bool visible) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuSetItemVisibleFn>(GetProcAddress(host, "CrimsonModMenu_SetItemVisible")) : nullptr;
    return fn ? (fn(mod_id, tab_key, item_key, visible ? 1 : 0) != 0) : false;
}

inline bool SetSectionVisible(const char* mod_id, const char* tab_key, const char* section_key, bool visible) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuSetSectionVisibleFn>(GetProcAddress(host, "CrimsonModMenu_SetSectionVisible")) : nullptr;
    return fn ? (fn(mod_id, tab_key, section_key, visible ? 1 : 0) != 0) : false;
}

inline bool SetCustomRowHeight(const char* mod_id, const char* tab_key, const char* item_key, float height) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuSetCustomRowHeightFn>(GetProcAddress(host, "CrimsonModMenu_SetCustomRowHeight")) : nullptr;
    return fn ? (fn(mod_id, tab_key, item_key, height) != 0) : false;
}

inline bool OpenCustomPage(const char* mod_id, const char* page_id, const CrimsonModCustomPageCallbacks* callbacks, void* user_data = nullptr) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuOpenCustomPageFn>(GetProcAddress(host, "CrimsonModMenu_OpenCustomPage")) : nullptr;
    return fn ? (fn(mod_id, page_id, callbacks, user_data) != 0) : false;
}

inline bool CloseCustomPage(const char* mod_id) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuCloseCustomPageFn>(GetProcAddress(host, "CrimsonModMenu_CloseCustomPage")) : nullptr;
    return fn ? (fn(mod_id) != 0) : false;
}

inline bool GetVisibleItems(const char* mod_id, CrimsonVisibleItemInfo* out_items, uint32_t max_count, uint32_t* out_total_count) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuGetVisibleItemsFn>(GetProcAddress(host, "CrimsonModMenu_GetVisibleItems")) : nullptr;
    return fn ? (fn(mod_id, out_items, max_count, out_total_count) != 0) : false;
}

inline bool IsMenuOpen() {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuIsMenuOpenFn>(GetProcAddress(host, "CrimsonModMenu_IsMenuOpen")) : nullptr;
    return fn ? (fn() != 0) : false;
}

inline bool RegisterOverlayLayer(const char* mod_id, const char* layer_id, const char* display_name, int32_t z_order, CrimsonModOverlayRenderFn render_fn, void* user_data = nullptr) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuRegisterOverlayLayerFn>(GetProcAddress(host, "CrimsonModMenu_RegisterOverlayLayer")) : nullptr;
    return fn ? (fn(mod_id, layer_id, display_name, z_order, render_fn, user_data) != 0) : false;
}

inline bool UnregisterOverlayLayer(const char* mod_id, const char* layer_id) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuUnregisterOverlayLayerFn>(GetProcAddress(host, "CrimsonModMenu_UnregisterOverlayLayer")) : nullptr;
    return fn ? (fn(mod_id, layer_id) != 0) : false;
}

inline bool SetOverlayLayerOrder(const char* mod_id, const char* layer_id, int32_t z_order) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuSetOverlayLayerOrderFn>(GetProcAddress(host, "CrimsonModMenu_SetOverlayLayerOrder")) : nullptr;
    return fn ? (fn(mod_id, layer_id, z_order) != 0) : false;
}

inline bool SetOverlayLayerEnabled(const char* mod_id, const char* layer_id, bool enabled) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuSetOverlayLayerEnabledFn>(GetProcAddress(host, "CrimsonModMenu_SetOverlayLayerEnabled")) : nullptr;
    return fn ? (fn(mod_id, layer_id, enabled ? 1 : 0) != 0) : false;
}

} // namespace crimson
