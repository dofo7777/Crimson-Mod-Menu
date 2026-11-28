// Crimson Mod Menu 的 C++ 客户端便捷头文件：类型化设置项构造器 + 宿主导出函数封装
// C++ client convenience header for Crimson Mod Menu: typed setting-item builders and host-export wrappers
#pragma once
#include "crimson_mod_menu_api.h"
#include <windows.h>
#include <xinput.h>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>

namespace crimson {

// 构造字符串值
// Build a string setting value
inline CrimsonSettingValue Value(const char* text) { CrimsonSettingValue v{}; v.type = CRIMSON_VALUE_STRING; v.str_val = text; return v; }
// 构造整数值
// Build an int setting value
inline CrimsonSettingValue Value(int n) { CrimsonSettingValue v{}; v.type = CRIMSON_VALUE_INT; v.int_val = n; return v; }
// 构造浮点值
// Build a float setting value
inline CrimsonSettingValue Value(float n) { CrimsonSettingValue v{}; v.type = CRIMSON_VALUE_FLOAT; v.float_val = n; return v; }
// 构造布尔值（内部存为 0/1）
// Build a bool setting value (stored internally as 0/1)
inline CrimsonSettingValue Value(bool b) { CrimsonSettingValue v{}; v.type = CRIMSON_VALUE_BOOL; v.bool_val = b ? 1 : 0; return v; }
// 构造 RGBA 颜色值
// Build an RGBA color setting value
inline CrimsonSettingValue Value(CrimsonColorRGBA c) { CrimsonSettingValue v{}; v.type = CRIMSON_VALUE_COLOR; v.color_val = c; return v; }

// 构造通用设置项；给定值同时作为默认值与当前值
// Build a generic setting item; the given value becomes both default and current value
inline CrimsonModSettingItem Item(CrimsonControlType kind, const char* key, const char* title, CrimsonSettingValue value = {}) {
    CrimsonModSettingItem i{};
    i.key = key;
    i.title = title;
    i.control_type = kind;
    i.current_value = value;
    i.default_value = value;
    return i;
}

// 构造布尔开关项
// Build a toggle (bool switch) item
inline CrimsonModSettingItem Toggle(const char* key, const char* title, bool def_val, const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_TOGGLE, key, title, Value(def_val));
    i.description = desc;
    return i;
}

// 构造浮点滑条项（含范围、步进与显示格式）
// Build a float slider item with range, step and display format
inline CrimsonModSettingItem Slider(const char* key, const char* title, float def_val, float min_v, float max_v, float step = 0.05f, const char* fmt = "%.2f", const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_SLIDER, key, title, Value(def_val));
    i.description = desc;
    i.constraints.min_value = min_v;
    i.constraints.max_value = max_v;
    i.constraints.step = step;
    i.constraints.value_format = fmt;
    return i;
}

// 构造整数滑条项（内部以浮点约束存储并标记 is_integer）
// Build an integer slider item (stored as float constraints with is_integer flag)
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

// 构造数字输入项（可选整数模式，未给格式时按是否整数选择 "%d"/"%.2f"）
// Build a number input item (optional integer mode; format defaults to "%d" or "%.2f")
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
// 构造下拉枚举项（选项数量由模板参数 N 在编译期确定）
// Build a dropdown item (option count deduced from template parameter N at compile time)
inline CrimsonModSettingItem Dropdown(const char* key, const char* title, int def_idx, const char* const (&opts)[N], const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_DROPDOWN, key, title, Value(def_idx));
    i.description = desc;
    i.constraints.options = opts;
    i.constraints.option_count = static_cast<uint32_t>(N);
    return i;
}

template <size_t N>
// 构造“枚举 + 动作按钮”项
// Build an enum-plus-action-button item
inline CrimsonModSettingItem EnumButton(const char* key, const char* title, int def_idx, const char* const (&opts)[N], const char* btn_text = "Apply", const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_ENUM_BUTTON, key, title, Value(def_idx));
    i.description = desc;
    i.constraints.options = opts;
    i.constraints.option_count = static_cast<uint32_t>(N);
    i.constraints.button_text = btn_text;
    return i;
}

// 构造动作按钮项
// Build an action button item
inline CrimsonModSettingItem Button(const char* key, const char* title, const char* btn_text = "Run", const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_BUTTON, key, title);
    i.description = desc;
    i.constraints.button_text = btn_text;
    return i;
}

// 构造单行文本输入项
// Build a single-line text input item
inline CrimsonModSettingItem Text(const char* key, const char* title, const char* def_val = "", uint32_t max_len = 64, const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_TEXT, key, title, Value(def_val));
    i.description = desc;
    i.constraints.max_length = max_len;
    return i;
}

// 构造多行文本输入项
// Build a multi-line text input item
inline CrimsonModSettingItem MultilineText(const char* key, const char* title, const char* def_val = "", uint32_t max_len = 512, const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_MULTILINE_TEXT, key, title, Value(def_val));
    i.description = desc;
    i.constraints.max_length = max_len;
    return i;
}

// 构造日期项（YYYY-MM-DD，长度上限固定为 10）
// Build a date item (YYYY-MM-DD, max length fixed to 10)
inline CrimsonModSettingItem Date(const char* key, const char* title, const char* def_yyyy_mm_dd = "2026-01-01", const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_DATE, key, title, Value(def_yyyy_mm_dd));
    i.description = desc;
    i.constraints.max_length = 10;
    return i;
}

// 构造时间项（HH:MM:SS，长度上限固定为 8）
// Build a time item (HH:MM:SS, max length fixed to 8)
inline CrimsonModSettingItem Time(const char* key, const char* title, const char* def_hh_mm_ss = "12:00:00", const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_TIME, key, title, Value(def_hh_mm_ss));
    i.description = desc;
    i.constraints.max_length = 8;
    return i;
}

// 构造键盘按键绑定项
// Build a keyboard keybind item
inline CrimsonModSettingItem Keybind(const char* key, const char* title, const char* def_val = "", const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_KEYBIND, key, title, Value(def_val));
    i.description = desc;
    return i;
}

// 构造手柄按键绑定项
// Build a gamepad button bind item
inline CrimsonModSettingItem GamepadBind(const char* key, const char* title, const char* def_val = "", const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_GAMEPAD_BIND, key, title, Value(def_val));
    i.description = desc;
    return i;
}

// 构造 RGBA 颜色选择项
// Build an RGBA color picker item
inline CrimsonModSettingItem Color(const char* key, const char* title, CrimsonColorRGBA def_val, const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_COLOR, key, title, Value(def_val));
    i.description = desc;
    return i;
}

// 构造只读长文本说明块（正文放在 description，read_only 置 1）
// Build a read-only long-text block (body goes to description, read_only set to 1)
inline CrimsonModSettingItem LongText(const char* key, const char* title, const char* body) {
    auto i = Item(CRIMSON_CONTROL_LONG_TEXT, key, title);
    i.description = body;
    i.read_only = 1;
    return i;
}

// 构造完全自绘配置行（初始高度可调，之后可由模组实时修改）
// Build a fully custom-drawn row (adjustable initial height, changeable at runtime)
inline CrimsonModSettingItem CustomRow(const char* key, const char* title, float height = 64.0f, const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_CUSTOM_ROW, key, title);
    i.description = desc;
    i.constraints.custom_height = height;
    return i;
}

// 构造空设置行 / 空动作行（右侧无控件，类似空白按钮；整行可点击激活或作为排版项）
// Build an empty setting / action row (no right-side control, acts like a blank action button)
inline CrimsonModSettingItem EmptyRow(const char* key, const char* title, const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_EMPTY_ROW, key, title);
    i.description = desc;
    return i;
}

// 构造原生排序项控件（原生支持上下移动调整次序与开关启用）
// Build a native reorder item control (native support for moving up/down and toggling enabled state)
inline CrimsonModSettingItem ReorderItem(const char* key, const char* title, bool enabled, int32_t order_idx, int32_t order_tot, const char* desc = nullptr) {
    auto i = Item(CRIMSON_CONTROL_REORDER_ITEM, key, title, Value(enabled));
    i.description = desc;
    i.constraints.order_index = order_idx;
    i.constraints.order_total = order_tot;
    return i;
}

// 按键绑定描述：gamepad=true 为手柄绑定，否则为键盘绑定（code=VK 码，modifiers=0..7 修饰键位掩码）
// Binding descriptor: gamepad=true means a gamepad binding, otherwise keyboard (code=VK, modifiers=0..7 modifier bitmask)
struct Binding { bool gamepad = false; unsigned code = 0, modifiers = 0; };
// 解析 "Pad:<code>" 或 "Key:<mods>+<vk>" 格式的绑定字符串
// Parse a binding string of the form "Pad:<code>" or "Key:<mods>+<vk>"
inline bool ParseBinding(std::string_view s, Binding& b) {
    // 十进制子串解析为无符号整数：要求非空且整串被消费
    // Parse a decimal substring into an unsigned int; must be non-empty and fully consumed
    const auto number = [](std::string_view token, unsigned& n) {
        if (token.empty()) return false;
        auto [p, ec] = std::from_chars(token.data(), token.data() + token.size(), n);
        return ec == std::errc{} && p == token.data() + token.size();
    };
    b = {};
    // 手柄绑定：code 须非零且不超出 0x3f3ff 掩码（XINPUT 按钮位 + 两个扳机位）
    // Gamepad binding: code must be non-zero and within the 0x3f3ff mask (XINPUT button bits + 2 trigger bits)
    if (s.starts_with("Pad:")) { b.gamepad = true; return number(s.substr(4), b.code) && b.code && (b.code & ~0x3f3ffu) == 0; }
    // 缺少 "Key:" 前缀视为非法
    // A missing "Key:" prefix is invalid
    if (!s.starts_with("Key:")) return false;
    s.remove_prefix(4);
    // 键盘与鼠标绑定：修饰键为 0..7 的位掩码（Shift/Ctrl/Alt），VK 取值范围 1..254（支持鼠标按键 1..6）
    // Keyboard and mouse binding: modifiers are a 0..7 bitmask (Shift/Ctrl/Alt), VK range 1..254 (supports mouse buttons 1..6)
    auto sep = s.find('+');
    return sep != s.npos && number(s.substr(0, sep), b.modifiers) && b.modifiers < 8 && number(s.substr(sep + 1), b.code) && b.code >= 1 && b.code <= 254;
}

// 序列化绑定结构体为字符串表示（"Pad:..." 或 "Key:modifiers+code"）
// Serialize a binding structure to its string representation ("Pad:..." or "Key:modifiers+code")
inline std::string SerializeBinding(const Binding& b) {
    if (!b.code) return {};
    if (b.gamepad) return "Pad:" + std::to_string(b.code);
    return "Key:" + std::to_string(b.modifiers) + "+" + std::to_string(b.code);
}

// 汇总手柄输入位：保留 wButtons 的 0xf3ff 位，左右扳机超过阈值时分别置位 65536(bit16)/131072(bit17)
// Gather gamepad input bits: keep the 0xf3ff bits of wButtons; left/right trigger past threshold set 65536 (bit16) or 131072 (bit17)
inline unsigned PadButtons(const XINPUT_GAMEPAD& p) {
    return (p.wButtons & 0xf3ffu) | (p.bLeftTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD ? 65536u : 0u) | (p.bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD ? 131072u : 0u);
}

// 判断绑定是否命中当前输入状态
// Check whether the binding matches the current input state
inline bool Matches(const Binding& b, unsigned modifiers, unsigned vk, bool keyDown, unsigned padButtons) {
    // code 为 0 表示未绑定，永不匹配
    // code == 0 means unbound, never matches
    if (!b.code) return false;
    // 手柄按位与命中；键盘要求按键按下且 VK 与修饰键完全一致
    // Gamepad matches by bitwise AND; keyboard requires key down plus exact VK and modifiers
    return b.gamepad ? (padButtons & b.code) == b.code : keyDown && vk == b.code && modifiers == b.modifiers;
}

namespace detail {
// 获取宿主模块句柄：优先取 CrimsonModMenu.asi，失败则回退到当前进程主模块
// Get the host module handle: prefer CrimsonModMenu.asi, fall back to the process main module
inline HMODULE HostModule() {
    HMODULE host = GetModuleHandleW(L"CrimsonModMenu.asi");
    return host ? host : GetModuleHandleW(nullptr);
}
} // namespace detail

// 以下封装均通过 GetProcAddress 动态解析宿主（CrimsonModMenu.asi）的导出函数
// All wrappers below resolve host (CrimsonModMenu.asi) exports dynamically via GetProcAddress
// 注册或更新模组，返回宿主是否接受
// Register or update a mod; returns whether the host accepted it
inline bool Register(const CrimsonModRegistration* reg) {
    if (!reg) return false;
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuRegisterFn>(GetProcAddress(host, "CrimsonModMenu_Register")) : nullptr;
    return fn ? (fn(reg) != 0) : false;
}

// 注销指定模组
// Unregister the given mod
inline bool Unregister(const char* mod_id) {
    if (!mod_id) return false;
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuUnregisterFn>(GetProcAddress(host, "CrimsonModMenu_Unregister")) : nullptr;
    return fn ? (fn(mod_id) != 0) : false;
}

// 立即刷新指定模组页签（tab_key 为空时刷新页签列表及当前页签）
// Immediately refresh a mod tab (null tab_key refreshes the tab list and current tab)
inline bool RefreshTab(const char* mod_id, const char* tab_key = nullptr) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuRefreshTabFn>(GetProcAddress(host, "CrimsonModMenu_RefreshTab")) : nullptr;
    return fn ? (fn(mod_id, tab_key) != 0) : false;
}

// 立即刷新模组列表信息
// Immediately refresh the mod list info
inline void RefreshModList() {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuRefreshModListFn>(GetProcAddress(host, "CrimsonModMenu_RefreshModList")) : nullptr;
    if (fn) fn();
}

// 为按钮项注册触发回调
// Register a click callback for a button item
inline bool RegisterButton(const char* mod_id, const char* item_key, CrimsonModButtonCallbackFn cb, void* user_data = nullptr) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuRegisterButtonFn>(GetProcAddress(host, "CrimsonModMenu_RegisterButton")) : nullptr;
    return fn ? (fn(mod_id, item_key, cb, user_data) != 0) : false;
}

// 为设置项注册激活事件回调
// Register an activation callback for a setting item
inline bool RegisterItemActivated(const char* mod_id, const char* item_key, CrimsonModItemActivatedFn cb, void* user_data = nullptr) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuRegisterItemActivatedFn>(GetProcAddress(host, "CrimsonModMenu_RegisterItemActivated")) : nullptr;
    return fn ? (fn(mod_id, item_key, cb, user_data) != 0) : false;
}

// 标记页签列表需要更新（仅当前模组且菜单打开时才刷新）
// Mark the tab list as needing an update (applied only for the current mod while the menu is open)
inline bool UpdateTabs(const char* mod_id) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuUpdateTabsFn>(GetProcAddress(host, "CrimsonModMenu_UpdateTabs")) : nullptr;
    return fn ? (fn(mod_id) != 0) : false;
}

// 实时更新任意页签的分组与内容（非当前页或菜单未打开时不触发渲染）
// Update any tab's sections and content at runtime (no render unless it is the current tab with menu open)
inline bool UpdateTabContent(const char* mod_id, const char* tab_key, const CrimsonModTabContent* new_content = nullptr) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuUpdateTabContentFn>(GetProcAddress(host, "CrimsonModMenu_UpdateTabContent")) : nullptr;
    return fn ? (fn(mod_id, tab_key, new_content) != 0) : false;
}

// 实时设置配置分组可见性
// Set a section's visibility at runtime
inline bool SetSectionVisible(const char* mod_id, const char* tab_key, const char* section_key, bool visible) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuSetSectionVisibleFn>(GetProcAddress(host, "CrimsonModMenu_SetSectionVisible")) : nullptr;
    return fn ? (fn(mod_id, tab_key, section_key, visible ? 1 : 0) != 0) : false;
}

// 打开第三层模组完全自绘页面（完整接管键盘/手柄/鼠标生命周期）
// Open a third-level fully custom page (takes over the full keyboard/gamepad/mouse lifecycle)
inline bool OpenCustomPage(const char* mod_id, const char* page_id, const CrimsonModCustomPageCallbacks* callbacks, void* user_data = nullptr) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuOpenCustomPageFn>(GetProcAddress(host, "CrimsonModMenu_OpenCustomPage")) : nullptr;
    return fn ? (fn(mod_id, page_id, callbacks, user_data) != 0) : false;
}

// 自绘文本框的持久句柄包装，析构自动释放；在宿主渲染线程创建与使用。
// Persistent custom text-field handle wrapper with automatic destruction; create and use on the host render thread.
class TextEditor {
public:
    TextEditor(const char* initial = "", uint32_t maxBytes = 4096, bool multiline = false) {
        if (auto fn = Resolve<decltype(&CrimsonModMenu_CreateTextEditor)>("CrimsonModMenu_CreateTextEditor")) handle_ = fn(initial, maxBytes, multiline);
    }
    ~TextEditor() { if (auto fn = Resolve<decltype(&CrimsonModMenu_DestroyTextEditor)>("CrimsonModMenu_DestroyTextEditor")) fn(handle_); }
    TextEditor(const TextEditor&) = delete;
    TextEditor& operator=(const TextEditor&) = delete;
    TextEditor(TextEditor&& other) noexcept : handle_(other.handle_) { other.handle_ = 0; }
    uint32_t Draw(void* target, float x, float y, float width, float height, const CrimsonTextEditorStyle* style = nullptr) {
        auto fn = Resolve<decltype(&CrimsonModMenu_DrawTextEditor)>("CrimsonModMenu_DrawTextEditor");
        return fn ? fn(handle_, target, x, y, width, height, style) : 0;
    }
    std::string GetText() const {
        auto fn = Resolve<decltype(&CrimsonModMenu_GetTextEditorText)>("CrimsonModMenu_GetTextEditorText");
        const auto count = fn ? fn(handle_, nullptr, 0) : 0;
        if (!count) return {};
        std::string text(count, '\0');
        fn(handle_, text.data(), count); text.pop_back(); return text;
    }
    bool SetText(const char* text) {
        auto fn = Resolve<decltype(&CrimsonModMenu_SetTextEditorText)>("CrimsonModMenu_SetTextEditorText");
        return fn && fn(handle_, text);
    }
    bool Focus() {
        auto fn = Resolve<decltype(&CrimsonModMenu_FocusTextEditor)>("CrimsonModMenu_FocusTextEditor");
        return fn && fn(handle_);
    }
    static CrimsonTextEditorStyle DefaultStyle() {
        CrimsonTextEditorStyle style{};
        if (auto fn = Resolve<decltype(&CrimsonModMenu_DefaultTextEditorStyle)>("CrimsonModMenu_DefaultTextEditorStyle")) fn(&style);
        return style;
    }
private:
    template<class T> static T Resolve(const char* name) {
        auto host = detail::HostModule();
        return host ? reinterpret_cast<T>(GetProcAddress(host, name)) : nullptr;
    }
    CrimsonTextEditorHandle handle_ = 0;
};

// 关闭第三层自定义页面，返回设置页
// Close the third-level custom page and return to the settings page
inline bool CloseCustomPage(const char* mod_id) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuCloseCustomPageFn>(GetProcAddress(host, "CrimsonModMenu_CloseCustomPage")) : nullptr;
    return fn ? (fn(mod_id) != 0) : false;
}

// 查询当前屏幕上实际可见的配置项列表
// Query the setting items actually visible on screen right now
inline bool GetVisibleItems(const char* mod_id, CrimsonVisibleItemInfo* out_items, uint32_t max_count, uint32_t* out_total_count) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuGetVisibleItemsFn>(GetProcAddress(host, "CrimsonModMenu_GetVisibleItems")) : nullptr;
    return fn ? (fn(mod_id, out_items, max_count, out_total_count) != 0) : false;
}

// 查询模组菜单当前是否处于打开状态
// Query whether the mod menu is currently open
inline bool IsMenuOpen() {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuIsMenuOpenFn>(GetProcAddress(host, "CrimsonModMenu_IsMenuOpen")) : nullptr;
    return fn ? (fn() != 0) : false;
}

// 注册游戏叠加层绘制层（每帧直接绘制到游戏画面，不接管输入）
// Register a game overlay layer (drawn onto the game frame every frame, no input capture)
inline bool RegisterOverlayLayer(const char* mod_id, const char* layer_id, const char* display_name, int32_t z_order, CrimsonModOverlayRenderFn render_fn, void* user_data = nullptr) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuRegisterOverlayLayerFn>(GetProcAddress(host, "CrimsonModMenu_RegisterOverlayLayer")) : nullptr;
    return fn ? (fn(mod_id, layer_id, display_name, z_order, render_fn, user_data) != 0) : false;
}

// 注销指定的叠加层
// Unregister the given overlay layer
inline bool UnregisterOverlayLayer(const char* mod_id, const char* layer_id) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuUnregisterOverlayLayerFn>(GetProcAddress(host, "CrimsonModMenu_UnregisterOverlayLayer")) : nullptr;
    return fn ? (fn(mod_id, layer_id) != 0) : false;
}

// 调整叠加层的 z 序（Mod Menu 自身始终在最顶层）
// Change an overlay layer's z-order (the Mod Menu itself always stays on top)
inline bool SetOverlayLayerOrder(const char* mod_id, const char* layer_id, int32_t z_order) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuSetOverlayLayerOrderFn>(GetProcAddress(host, "CrimsonModMenu_SetOverlayLayerOrder")) : nullptr;
    return fn ? (fn(mod_id, layer_id, z_order) != 0) : false;
}

// 启用或禁用指定的叠加层
// Enable or disable the given overlay layer
inline bool SetOverlayLayerEnabled(const char* mod_id, const char* layer_id, bool enabled) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuSetOverlayLayerEnabledFn>(GetProcAddress(host, "CrimsonModMenu_SetOverlayLayerEnabled")) : nullptr;
    return fn ? (fn(mod_id, layer_id, enabled ? 1 : 0) != 0) : false;
}

// 配置按键类别与黑白名单；独立接口不会改变已发布设置项的二进制布局。
// Configure binding categories and allow/deny lists without changing the published setting-item binary layout.
inline bool SetBindingFilter(const char* mod_id, const char* tab_key, const char* item_key, const CrimsonBindingFilter* filter) {
    HMODULE host=detail::HostModule();
    auto fn=host ? reinterpret_cast<CrimsonModMenuSetBindingFilterFn>(GetProcAddress(host,"CrimsonModMenu_SetBindingFilter")) : nullptr;
    return fn && fn(mod_id,tab_key,item_key,filter)!=0;
}

// 实时彻底更新设置项的完整数据（类型、值、约束、标题、说明、可见性与只读等）
// Thoroughly update a setting item's complete data at runtime (type, value, constraints, title, description, visibility, etc.)
inline bool UpdateItem(const char* mod_id, const char* tab_key, const char* item_key, const CrimsonModSettingItem& new_item) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuUpdateItemFn>(GetProcAddress(host, "CrimsonModMenu_UpdateItem")) : nullptr;
    return fn ? (fn(mod_id, tab_key, item_key, &new_item) != 0) : false;
}

// 在叠加层上使用游戏原生字体绘制 UTF-8 文本（支持自定义字号、颜色、原生阴影开关、对齐方式与自定义字体族）
// Render UTF-8 text on the overlay using the game's native font (supports custom size, color, shadow toggle, alignment, and custom font family)
inline bool DrawText(void* d2d1_render_target, const char* text_utf8, float x, float y, float width, float height,
                     float font_size = 18.0f, const CrimsonColorRGBA* color = nullptr, bool shadowed = true,
                     int align = 0, int valign = 1, const wchar_t* custom_font = nullptr) {
    HMODULE host = detail::HostModule();
    CrimsonDrawTextParams params{};
    params.font_size = font_size;
    params.color = color;
    params.shadowed = shadowed ? 1 : 0;
    params.text_alignment = align;
    params.paragraph_alignment = valign;
    params.custom_font_family = custom_font;
    auto fnEx = host ? reinterpret_cast<CrimsonModMenuDrawTextUtf8ExFn>(GetProcAddress(host, "CrimsonModMenu_DrawTextUtf8Ex")) : nullptr;
    if (fnEx) return fnEx(d2d1_render_target, text_utf8, x, y, width, height, &params) != 0;
    auto fn = host ? reinterpret_cast<CrimsonModMenuDrawTextUtf8Fn>(GetProcAddress(host, "CrimsonModMenu_DrawTextUtf8")) : nullptr;
    return fn ? (fn(d2d1_render_target, text_utf8, x, y, width, height, font_size, color, shadowed ? 1 : 0) != 0) : false;
}

// 在叠加层上使用游戏原生字体绘制宽字符文本（支持自定义字号、颜色、原生阴影开关、对齐方式与自定义字体族）
// Render wide-character text on the overlay using the game's native font (supports custom size, color, shadow toggle, alignment, and custom font family)
inline bool DrawText(void* d2d1_render_target, const wchar_t* text_wide, float x, float y, float width, float height,
                     float font_size = 18.0f, const CrimsonColorRGBA* color = nullptr, bool shadowed = true,
                     int align = 0, int valign = 1, const wchar_t* custom_font = nullptr) {
    HMODULE host = detail::HostModule();
    CrimsonDrawTextParams params{};
    params.font_size = font_size;
    params.color = color;
    params.shadowed = shadowed ? 1 : 0;
    params.text_alignment = align;
    params.paragraph_alignment = valign;
    params.custom_font_family = custom_font;
    auto fnEx = host ? reinterpret_cast<CrimsonModMenuDrawTextWideExFn>(GetProcAddress(host, "CrimsonModMenu_DrawTextWideEx")) : nullptr;
    if (fnEx) return fnEx(d2d1_render_target, text_wide, x, y, width, height, &params) != 0;
    auto fn = host ? reinterpret_cast<CrimsonModMenuDrawTextWideFn>(GetProcAddress(host, "CrimsonModMenu_DrawTextWide")) : nullptr;
    return fn ? (fn(d2d1_render_target, text_wide, x, y, width, height, font_size, color, shadowed ? 1 : 0) != 0) : false;
}

// 通过扩展参数结构体在叠加层上绘制 UTF-8 文本
// Render UTF-8 text on the overlay using the extended parameter struct
inline bool DrawText(void* d2d1_render_target, const char* text_utf8, float x, float y, float width, float height, const CrimsonDrawTextParams& params) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuDrawTextUtf8ExFn>(GetProcAddress(host, "CrimsonModMenu_DrawTextUtf8Ex")) : nullptr;
    return fn ? (fn(d2d1_render_target, text_utf8, x, y, width, height, &params) != 0) : false;
}

// 通过扩展参数结构体在叠加层上绘制宽字符文本
// Render wide-character text on the overlay using the extended parameter struct
inline bool DrawText(void* d2d1_render_target, const wchar_t* text_wide, float x, float y, float width, float height, const CrimsonDrawTextParams& params) {
    HMODULE host = detail::HostModule();
    auto fn = host ? reinterpret_cast<CrimsonModMenuDrawTextWideExFn>(GetProcAddress(host, "CrimsonModMenu_DrawTextWideEx")) : nullptr;
    return fn ? (fn(d2d1_render_target, text_wide, x, y, width, height, &params) != 0) : false;
}

// 序列化与解析范围双滑块值（"low,high" 格式）
// Serialize and parse dual-thumb range slider values ("low,high" format)
inline std::string FormatRangeValue(float low, float high, bool is_integer = false) {
    char buf[64]{};
    if (is_integer) {
        std::snprintf(buf, sizeof(buf), "%d,%d", static_cast<int>(std::lround(low)), static_cast<int>(std::lround(high)));
    } else {
        // 保留 float 往返精度，避免小于 0.01 的范围步进在写回时被截掉。
        // Preserve float round-trip precision so range steps below 0.01 survive serialization.
        std::snprintf(buf, sizeof(buf), "%.9g,%.9g", low, high);
    }
    return buf;
}

// 解析范围双滑块值（支持 "low,high" 或 "low~high"）
// Parse a range slider string (supports "low,high" or "low~high")
inline bool ParseRangeValue(std::string_view text, float& out_low, float& out_high) {
    const std::size_t sep = text.find_first_of(",~");
    if (sep == std::string_view::npos) return false;
    try {
        const float a = std::stof(std::string(text.substr(0, sep)));
        const float b = std::stof(std::string(text.substr(sep + 1)));
        out_low = (a <= b) ? a : b;
        out_high = (a <= b) ? b : a;
        return true;
    } catch (...) {
        return false;
    }
}

} // namespace crimson
