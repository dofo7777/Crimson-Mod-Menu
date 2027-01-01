#pragma once
#include "crimson_mod_menu_api.h"
#include <algorithm>
#include <bit>
#include <cstdint>
#include <vector>

namespace cmm {
// 捕获和写入验证共用策略；类别与白名单取交集，黑名单最后否决。
// Capture and write validation share a policy; categories intersect the allow list, and the deny list vetoes last.
struct BindingFilter {
    std::uint32_t categories=CRIMSON_BIND_KEYBOARD|CRIMSON_BIND_GAMEPAD;
    std::vector<std::uint32_t> allow,deny;
    static std::uint32_t Category(std::uint32_t key) {
        if (key==1 || key==2 || key==4 || key==5 || key==6) return CRIMSON_BIND_MOUSE;
        if (key>='A' && key<='Z') return CRIMSON_BIND_LETTERS;
        if ((key>='0' && key<='9') || (key>=0x60 && key<=0x69)) return CRIMSON_BIND_DIGITS;
        if (key>=0x70 && key<=0x87) return CRIMSON_BIND_FUNCTION;
        if ((key>=0x21 && key<=0x28) || key==0x2d || key==0x2e || key==0x09) return CRIMSON_BIND_NAVIGATION;
        if ((key>=0x10 && key<=0x12) || (key>=0xa0 && key<=0xa5) || key==0x5b || key==0x5c) return CRIMSON_BIND_MODIFIERS;
        return CRIMSON_BIND_OTHER_KEYS;
    }
    bool Allows(bool gamepad,std::uint32_t code) const {
        if (!code) return false;
        const auto one=[&](std::uint32_t value) {
            return (categories & (gamepad ? CRIMSON_BIND_GAMEPAD : Category(value))) &&
                (allow.empty() || std::find(allow.begin(),allow.end(),value)!=allow.end()) &&
                std::find(deny.begin(),deny.end(),value)==deny.end();
        };
        if (!gamepad) return code<=255 && one(code);
        if (code & ~CRIMSON_GAMEPAD_BINDING_MASK) return false;
        for (; code; code &= code - 1)
            if (!one(1u << std::countr_zero(code))) return false;
        return true;
    }
    static bool Copy(const CrimsonBindingFilter& input,BindingFilter& out) {
        if (input.struct_size<sizeof(CrimsonBindingFilter) || (input.categories&~CRIMSON_BIND_ALL) ||
            input.allow_count>256 || input.deny_count>256 || (input.allow_count && !input.allow_codes) || (input.deny_count && !input.deny_codes)) return false;
        out={};out.categories=input.categories;
        if (input.allow_count) out.allow.assign(input.allow_codes,input.allow_codes+input.allow_count);
        if (input.deny_count) out.deny.assign(input.deny_codes,input.deny_codes+input.deny_count);
        return true;
    }
};
}
