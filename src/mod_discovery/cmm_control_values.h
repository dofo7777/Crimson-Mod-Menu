#pragma once
// 文件用途：模组控件取值的安全校验工具（内联函数，供注册表与配置解析复用）
// File purpose: safety validation helpers for mod control values (inline functions reused by the registry and config parsing)
#include "mod_discovery/cmm_registry.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <string_view>

namespace cmm {
// 校验模组 ID：非空、长度不超过 80，且只含字母/数字/下划线/连字符
// Validate a mod ID: non-empty, at most 80 chars, letters/digits/underscore/hyphen only
inline bool SafeModId(std::string_view s) {
    return !s.empty() && s.size() <= 80 && s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == s.npos;
}
// 校验 INI 键名：非空、长度不超过 256、不含分隔符，且首尾不能是空格
// Validate an INI key name: non-empty, at most 256 chars, no delimiters, no leading/trailing space
inline bool SafeIniName(std::string_view s) {
    return !s.empty() && s.size() <= 256 && s.find_first_of("\r\n=[];#") == s.npos && s.front() != ' ' && s.back() != ' ';
}
// 严格解析数字字符串（必须整串消耗且结果为有限值）
// Strictly parse a numeric string (the whole input must be consumed and the result must be finite)
template<class T> inline bool Number(std::string_view s, T& value) {
    if (s.empty()) return false;
    const auto [end, error] = std::from_chars(s.data(), s.data()+s.size(), value);
    return error == std::errc{} && end == s.data()+s.size() && std::isfinite(static_cast<double>(value));
}
// 按 UTF-8 码点计数字符串长度，与公开的“最大长度（字符数）”语义一致。
// Count a string's length in UTF-8 code points, matching the public "max length (characters)" semantics.
inline std::size_t Utf8Length(std::string_view text) {
    std::size_t count = 0;
    for (const unsigned char c : text) if ((c & 0xC0) != 0x80) ++count;
    return count;
}
// 按控件类型校验设置值是否合法（类型匹配 + 范围/长度/字符集检查）
// Validate a setting value against its control type (type match plus range/length/charset checks)
inline bool ValidValue(const RegisteredItem& item, const OwnedSettingValue& v) {
    const auto text=std::string_view(v.str_val);
    const auto integer=v.int_val;
    switch (item.control_type) {
    case CRIMSON_CONTROL_BUTTON:
    case CRIMSON_CONTROL_EMPTY_ROW: return v.type==CRIMSON_VALUE_NONE; // 按钮或空行不携带任何值
                                                                        // A button or empty row carries no value
    case CRIMSON_CONTROL_LONG_TEXT: return false;                   // 长文本控件不接受持久化值
                                                                        // Long-text control accepts no persisted value
    case CRIMSON_CONTROL_TOGGLE:
    case CRIMSON_CONTROL_REORDER_ITEM:
        return v.type==CRIMSON_VALUE_BOOL;                           // 开关与排序项必须是布尔值
                                                                        // Toggles and reorder items must be bool values
    case CRIMSON_CONTROL_SLIDER:
    case CRIMSON_CONTROL_NUMBER: {
        // 滑条/数值框：类型须与是否整数匹配，且必须在 [min_value, max_value] 范围内
        // Slider/number box: type must match the integer flag, and the value must be within [min_value, max_value]
        if (v.type!=(item.is_integer ? CRIMSON_VALUE_INT : CRIMSON_VALUE_FLOAT)) return false;
        const double n=item.is_integer ? static_cast<double>(integer) : v.float_val;
        return std::isfinite(n) && n>=item.min_value && n<=item.max_value;
    }
    case CRIMSON_CONTROL_DROPDOWN:
    case CRIMSON_CONTROL_ENUM_BUTTON:
        // 下拉框/枚举按钮：必须是有效的选项下标
        // Dropdown/enum button: must be a valid option index
        return v.type==CRIMSON_VALUE_INT && integer>=0 && static_cast<size_t>(integer)<item.options.size();
    case CRIMSON_CONTROL_MULTI_SELECT: {
        // 选项对应整数的低 32 位；最高位允许使用负数表示，空选项只接受零。
        // Options map to the low 32 bits; signed values may carry the top bit, and an empty list accepts only zero.
        if (v.type != CRIMSON_VALUE_INT) return false;
        const auto count = std::min<std::size_t>(item.options.size(), 32u);
        const auto allowed = count == 32u ? UINT32_MAX : ((std::uint32_t{1} << count) - 1u);
        return (static_cast<std::uint32_t>(integer) & ~allowed) == 0u;
    }
    case CRIMSON_CONTROL_COLOR_RGB:
    case CRIMSON_CONTROL_COLOR: return v.type==CRIMSON_VALUE_COLOR; // 颜色选择器必须是颜色值
                                                                    // Color picker must be a color value
    default: break;
    }
    // 以下控件统一按字符串校验：类型、最大长度（UTF-8 码点）、不得嵌入空字符
    // The remaining controls are validated as strings: type, max length in UTF-8 code points, no embedded NUL
    if (v.type!=CRIMSON_VALUE_STRING || Utf8Length(text)>item.max_length || text.find('\0')!=text.npos) return false;
    switch (item.control_type) {
    case CRIMSON_CONTROL_FONT:
        return !text.empty() && text.size() < 256 && text.find_first_of("\r\n")==text.npos &&
            (text != "Game" || std::find(item.options.begin(), item.options.end(), "Game") != item.options.end());
    case CRIMSON_CONTROL_TEXT:
    case CRIMSON_CONTROL_KEYBIND:
    case CRIMSON_CONTROL_GAMEPAD_BIND:
    case CRIMSON_CONTROL_DATE:
    case CRIMSON_CONTROL_TIME:
    case CRIMSON_CONTROL_FILE_PATH:
        return text.find_first_of("\r\n")==text.npos; // 单行文本与文件路径类控件禁止换行
                                                     // Single-line text and file-path controls forbid line breaks
    case CRIMSON_CONTROL_RANGE_SLIDER:
        return true;                                  // 范围滑块按 "low,high" 字符串存储，具体解析由控件负责
                                                     // Range sliders store a "low,high" string; parsing is up to the control
    case CRIMSON_CONTROL_MULTILINE_TEXT:
        return true;                                  // 多行文本允许任意内容
                                                     // Multiline text allows any content
    default: return false;
    }
}
// RGB 控件共用 COLOR 值类型，Alpha 固定为 255。
// RGB controls use the COLOR value type with alpha fixed at 255.
inline void MakeRgbOpaque(CrimsonControlType control, OwnedSettingValue& value) noexcept {
    if (control == CRIMSON_CONTROL_COLOR_RGB && value.type == CRIMSON_VALUE_COLOR) {
        value.color_val.a = 255;
    }
}
// 把滑条/数值框的 INT/FLOAT 值统一为 is_integer 所指的类型，并在范围有效时夹取到 [min, max]。
// Coerce a slider/number INT/FLOAT value to the type implied by is_integer, clamping to [min, max] when the range is valid.
inline void CoerceNumericValue(const RegisteredItem& item, OwnedSettingValue& v) {
    if (v.type!=CRIMSON_VALUE_INT && v.type!=CRIMSON_VALUE_FLOAT) return;
    double n=v.type==CRIMSON_VALUE_INT ? static_cast<double>(v.int_val) : static_cast<double>(v.float_val);
    const bool ranged=std::isfinite(item.min_value) && std::isfinite(item.max_value) && item.min_value<item.max_value;
    if (!std::isfinite(n)) n=ranged ? item.min_value : 0.0;
    if (ranged) n=std::clamp(n,static_cast<double>(item.min_value),static_cast<double>(item.max_value));
    if (item.is_integer) {
        v.type=CRIMSON_VALUE_INT;
        v.int_val=static_cast<std::int32_t>(std::lround(std::clamp(n,-2147483648.0,2147483647.0)));
    } else {
        v.type=CRIMSON_VALUE_FLOAT;
        v.float_val=static_cast<float>(n);
    }
}
// 校验模组自定义格式串：仅允许一个 %d（整数）或 %f/%g（浮点），可带一位精度如 %.2f
// Validate a mod-supplied format string: only one %d (integer) or %f/%g (float) conversion, optionally with one-digit precision like %.2f
inline bool SafeFormat(std::string_view fmt,bool integer) {
    bool used=false;
    for(size_t i=0;i<fmt.size();++i) {
        if(fmt[i]!='%') continue;
        if(++i==fmt.size()) return false; // '%' 悬尾非法
                                          // Trailing '%' is invalid
        if(fmt[i]=='%') continue;         // "%%" 是字面量百分号
                                          // "%%" is a literal percent sign
        if(used) return false;            // 只允许一个转换说明符
                                          // Only one conversion specifier is allowed
        used=true;
        if(fmt[i]=='.') { ++i; if(i>=fmt.size() || fmt[i]<'0' || fmt[i]>'9') return false; ++i; } // 精度必须是一位数字
                                                                                                  // Precision must be a single digit
        if(i>=fmt.size() || (integer ? fmt[i]!='d' : fmt[i]!='f' && fmt[i]!='g')) return false;  // 转换字符必须匹配整数/浮点
                                                                                                 // Conversion char must match integer/float
    }
    return used; // 必须实际使用过一次转换说明符
                 // At least one conversion specifier must be present
}
}
