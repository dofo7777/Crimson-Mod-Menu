// v1 的纯数据构造与绑定辅助函数，不依赖宿主导出解析。
// Pure v1 data builders and binding helpers, independent of host export resolution.
#pragma once
#include "crimson_mod_menu_api_v1.h"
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

// 标记设置项在保存更改后需要重启游戏；实际延迟应用由模组负责。
// Mark an item as requiring a game restart after saving changes; the mod owns deferred application.
inline CrimsonModSettingItem RequiresRestart(CrimsonModSettingItem item, bool required = true) {
    item.requires_restart = required ? 1 : 0;
    return item;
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

// 构造自绘行，默认纯展示；交互行需显式启用 focusable，初始高度之后可实时修改。
// Build a display-only custom row by default; interactive rows explicitly enable focusable and may update their height later.
inline CrimsonModSettingItem CustomRow(const char* key, const char* title, float height = 64.0f, const char* desc = nullptr, bool focusable = false) {
    auto i = Item(CRIMSON_CONTROL_CUSTOM_ROW, key, title);
    i.description = desc;
    i.constraints.custom_height = height;
    i.read_only = focusable ? 0 : 1;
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

// 按键绑定描述：手柄使用按钮位掩码，键鼠使用 VK；修饰位 1=Ctrl、2=Alt、4=Shift。
// Binding descriptor: gamepad uses button bits, keyboard and mouse use VK; modifier bits are 1=Ctrl, 2=Alt, 4=Shift.
struct Binding { bool gamepad = false; unsigned code = 0, modifiers = 0; };

namespace binding_detail {

struct NamedCode { std::string_view name; unsigned code; };

// 配置名称与 CrimsonRoute 对齐；额外覆盖鼠标、左右修饰键和标点键。
// Config names match CrimsonRoute, with additional mouse, sided modifier and punctuation keys.
inline constexpr NamedCode kKeys[] = {
    {"MouseLeft", VK_LBUTTON}, {"MouseRight", VK_RBUTTON}, {"Cancel", VK_CANCEL},
    {"MouseMiddle", VK_MBUTTON}, {"MouseX1", VK_XBUTTON1}, {"MouseX2", VK_XBUTTON2},
    {"Backspace", VK_BACK}, {"Tab", VK_TAB}, {"Clear", VK_CLEAR}, {"Enter", VK_RETURN},
    {"Shift", VK_SHIFT}, {"Ctrl", VK_CONTROL}, {"Alt", VK_MENU}, {"Pause", VK_PAUSE},
    {"CapsLock", VK_CAPITAL}, {"Escape", VK_ESCAPE}, {"Space", VK_SPACE},
    {"PageUp", VK_PRIOR}, {"PageDown", VK_NEXT}, {"End", VK_END}, {"Home", VK_HOME},
    {"Left", VK_LEFT}, {"Up", VK_UP}, {"Right", VK_RIGHT}, {"Down", VK_DOWN},
    {"Select", VK_SELECT}, {"Print", VK_PRINT}, {"Execute", VK_EXECUTE},
    {"PrintScreen", VK_SNAPSHOT}, {"Insert", VK_INSERT}, {"Delete", VK_DELETE}, {"Help", VK_HELP},
    {"LeftWin", VK_LWIN}, {"RightWin", VK_RWIN}, {"Apps", VK_APPS}, {"Sleep", VK_SLEEP},
    {"NumpadMultiply", VK_MULTIPLY}, {"NumpadAdd", VK_ADD}, {"NumpadSeparator", VK_SEPARATOR},
    {"NumpadSubtract", VK_SUBTRACT}, {"NumpadDecimal", VK_DECIMAL}, {"NumpadDivide", VK_DIVIDE},
    {"NumLock", VK_NUMLOCK}, {"ScrollLock", VK_SCROLL},
    {"LeftShift", VK_LSHIFT}, {"RightShift", VK_RSHIFT}, {"LeftCtrl", VK_LCONTROL},
    {"RightCtrl", VK_RCONTROL}, {"LeftAlt", VK_LMENU}, {"RightAlt", VK_RMENU},
    {"BrowserBack", VK_BROWSER_BACK}, {"BrowserForward", VK_BROWSER_FORWARD},
    {"BrowserRefresh", VK_BROWSER_REFRESH}, {"BrowserStop", VK_BROWSER_STOP},
    {"BrowserSearch", VK_BROWSER_SEARCH}, {"BrowserFavorites", VK_BROWSER_FAVORITES},
    {"BrowserHome", VK_BROWSER_HOME}, {"VolumeMute", VK_VOLUME_MUTE},
    {"VolumeDown", VK_VOLUME_DOWN}, {"VolumeUp", VK_VOLUME_UP},
    {"MediaNext", VK_MEDIA_NEXT_TRACK}, {"MediaPrevious", VK_MEDIA_PREV_TRACK},
    {"MediaStop", VK_MEDIA_STOP}, {"MediaPlayPause", VK_MEDIA_PLAY_PAUSE},
    {"Semicolon", VK_OEM_1}, {"Plus", VK_OEM_PLUS}, {"Comma", VK_OEM_COMMA},
    {"Minus", VK_OEM_MINUS}, {"Period", VK_OEM_PERIOD}, {"Slash", VK_OEM_2},
    {"Backtick", VK_OEM_3}, {"LeftBracket", VK_OEM_4}, {"Backslash", VK_OEM_5},
    {"RightBracket", VK_OEM_6}, {"Quote", VK_OEM_7}, {"Oem8", VK_OEM_8}, {"Oem102", VK_OEM_102},
};

// 手柄名称及输出次序与 CrimsonRoute 一致，另加本项目支持的左右扳机。
// Gamepad names and output order match CrimsonRoute, extended with this project's trigger support.
inline constexpr NamedCode kButtons[] = {
    {"DPadUp", XINPUT_GAMEPAD_DPAD_UP}, {"DPadDown", XINPUT_GAMEPAD_DPAD_DOWN},
    {"DPadLeft", XINPUT_GAMEPAD_DPAD_LEFT}, {"DPadRight", XINPUT_GAMEPAD_DPAD_RIGHT},
    {"Start", XINPUT_GAMEPAD_START}, {"Back", XINPUT_GAMEPAD_BACK},
    {"LeftStick", XINPUT_GAMEPAD_LEFT_THUMB}, {"RightStick", XINPUT_GAMEPAD_RIGHT_THUMB},
    {"LeftShoulder", XINPUT_GAMEPAD_LEFT_SHOULDER}, {"RightShoulder", XINPUT_GAMEPAD_RIGHT_SHOULDER},
    {"A", XINPUT_GAMEPAD_A}, {"B", XINPUT_GAMEPAD_B},
    {"X", XINPUT_GAMEPAD_X}, {"Y", XINPUT_GAMEPAD_Y},
    {"LeftTrigger", 65536u}, {"RightTrigger", 131072u},
};

inline std::string_view Trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

inline bool NameEquals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; };
    for (std::size_t i = 0; i < a.size(); ++i) if (lower(a[i]) != lower(b[i])) return false;
    return true;
}

inline bool Number(std::string_view text, unsigned& value) {
    if (text.empty()) return false;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size();
}

inline unsigned KeyCode(std::string_view name) {
    if (name.size() == 1) {
        char c = name.front();
        if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return c;
    }
    unsigned n = 0;
    if (NameEquals(name.substr(0, 1), "F") && Number(name.substr(1), n) && n >= 1 && n <= 24)
        return VK_F1 + n - 1;
    if (NameEquals(name.substr(0, 6), "Numpad") && Number(name.substr(6), n) && n <= 9)
        return VK_NUMPAD0 + n;
    for (const auto& key : kKeys) if (NameEquals(name, key.name)) return key.code;
    if (NameEquals(name, "Control")) return VK_CONTROL;
    if (NameEquals(name, "Esc")) return VK_ESCAPE;
    // 无通用名称的扩展虚拟键保留明确的 VK_ 名称，确保录制结果可往返。
    // Unnamed extended virtual keys use explicit VK_ names so captured bindings round-trip.
    if (NameEquals(name.substr(0, 3), "VK_") && Number(name.substr(3), n) && n >= 1 && n <= 254) return n;
    return 0;
}

inline std::string KeyName(unsigned code) {
    if ((code >= 'A' && code <= 'Z') || (code >= '0' && code <= '9')) return std::string(1, static_cast<char>(code));
    if (code >= VK_F1 && code <= VK_F24) return "F" + std::to_string(code - VK_F1 + 1);
    if (code >= VK_NUMPAD0 && code <= VK_NUMPAD9) return "Numpad" + std::to_string(code - VK_NUMPAD0);
    for (const auto& key : kKeys) if (code == key.code) return std::string(key.name);
    return "VK_" + std::to_string(code);
}

// 绑定名称内部工具命名空间结束。
// End of the internal binding-name helpers.
}

// 解析可读绑定：键盘用 Ctrl+A，手柄用 A,B；调用方必须按字段类型区分同名按键。
// Parse readable bindings: Ctrl+A for keyboard, A,B for gamepad; callers select the device from the field type.
inline bool ParseBinding(std::string_view text, Binding& out, bool gamepad = false) {
    using namespace binding_detail;
    out = {};
    text = Trim(text);
    if (text.empty()) return false;
    Binding parsed{gamepad};
    while (true) {
        const auto separator = text.find(gamepad ? ',' : '+');
        const auto token = Trim(text.substr(0, separator));
        if (token.empty()) return false;
        if (gamepad) {
            unsigned code = 0;
            for (const auto& button : kButtons) if (NameEquals(token, button.name)) { code = button.code; break; }
            if (!code || (parsed.code & code)) return false;
            parsed.code |= code;
        } else if (separator != text.npos) {
            const unsigned key = KeyCode(token);
            const unsigned modifier = key == VK_CONTROL ? 1u : key == VK_MENU ? 2u : key == VK_SHIFT ? 4u : 0u;
            if (!modifier || (parsed.modifiers & modifier)) return false;
            parsed.modifiers |= modifier;
        } else {
            parsed.code = KeyCode(token);
            if (!parsed.code) return false;
        }
        if (separator == text.npos) break;
        text.remove_prefix(separator + 1);
    }
    out = parsed;
    return true;
}

// 保存统一的可读名称：键盘修饰键以加号连接，手柄按钮以逗号连接，空串表示解绑。
// Save canonical readable names: plus-separated keyboard modifiers, comma-separated gamepad buttons, empty for unbound.
inline std::string SerializeBinding(const Binding& b) {
    if (!b.code) return {};
    std::string text;
    if (b.gamepad) {
        if (b.code & ~0x3f3ffu) return {};
        for (const auto& button : binding_detail::kButtons) {
            if (!(b.code & button.code)) continue;
            if (!text.empty()) text += ',';
            text += button.name;
        }
    } else {
        if (b.code > 254 || b.modifiers > 7) return {};
        if (b.modifiers & 1) text += "Ctrl+";
        if (b.modifiers & 2) text += "Alt+";
        if (b.modifiers & 4) text += "Shift+";
        text += binding_detail::KeyName(b.code);
    }
    return text;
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

// crimson 辅助函数命名空间结束。
// End of the crimson helper namespace.
}
