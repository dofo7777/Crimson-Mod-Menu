#pragma once
#include "mod_discovery/cmm_registry.h"
#include <charconv>
#include <cmath>
#include <string_view>

namespace cmm {
inline bool SafeModId(std::string_view s) {
    return !s.empty() && s.size() <= 80 && s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == s.npos;
}
inline bool SafeIniName(std::string_view s) {
    return !s.empty() && s.size() <= 256 && s.find_first_of("\r\n=[];#") == s.npos && s.front() != ' ' && s.back() != ' ';
}
template<class T> inline bool Number(std::string_view s, T& value) {
    if (s.empty()) return false;
    const auto [end, error] = std::from_chars(s.data(), s.data()+s.size(), value);
    return error == std::errc{} && end == s.data()+s.size() && std::isfinite(static_cast<double>(value));
}
inline bool ValidValue(const RegisteredItem& item, const OwnedSettingValue& v) {
    const auto text=std::string_view(v.str_val);
    const auto integer=v.int_val;
    switch (item.control_type) {
    case CRIMSON_CONTROL_BUTTON: return v.type==CRIMSON_VALUE_NONE;
    case CRIMSON_CONTROL_LONG_TEXT: return false;
    case CRIMSON_CONTROL_TOGGLE:
        return v.type==CRIMSON_VALUE_BOOL;
    case CRIMSON_CONTROL_SLIDER:
    case CRIMSON_CONTROL_NUMBER: {
        if (v.type!=(item.is_integer ? CRIMSON_VALUE_INT : CRIMSON_VALUE_FLOAT)) return false;
        const double n=item.is_integer ? static_cast<double>(integer) : v.float_val;
        return std::isfinite(n) && n>=item.min_value && n<=item.max_value;
    }
    case CRIMSON_CONTROL_DROPDOWN:
    case CRIMSON_CONTROL_ENUM_BUTTON:
        return v.type==CRIMSON_VALUE_INT && integer>=0 && static_cast<size_t>(integer)<item.options.size();
    case CRIMSON_CONTROL_COLOR: return v.type==CRIMSON_VALUE_COLOR;
    default: break;
    }
    if (v.type!=CRIMSON_VALUE_STRING || text.size()>item.max_length || text.find('\0')!=text.npos) return false;
    switch (item.control_type) {
    case CRIMSON_CONTROL_TEXT:
    case CRIMSON_CONTROL_KEYBIND:
    case CRIMSON_CONTROL_DATE:
    case CRIMSON_CONTROL_TIME:
        return text.find_first_of("\r\n")==text.npos;
    case CRIMSON_CONTROL_MULTILINE_TEXT:
        return true;
    default: return false;
    }
}
inline bool SafeFormat(std::string_view fmt,bool integer) {
    bool used=false;
    for(size_t i=0;i<fmt.size();++i) {
        if(fmt[i]!='%') continue;
        if(++i==fmt.size()) return false;
        if(fmt[i]=='%') continue;
        if(used) return false;
        used=true;
        if(fmt[i]=='.') { ++i; if(i>=fmt.size() || fmt[i]<'0' || fmt[i]>'9') return false; ++i; }
        if(i>=fmt.size() || (integer ? fmt[i]!='d' : fmt[i]!='f' && fmt[i]!='g')) return false;
    }
    return used;
}
}
