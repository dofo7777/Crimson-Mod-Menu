#pragma once

#include "crimson_mod_menu.hpp"
#include <array>
#include <bit>

namespace cmm::ui {
// [GameCSS] cdcommon.css:250-251 中央键与触摸板。图标和文本沿用配置顺序，跳过保留位。
// [GameCSS] cdcommon.css:250-251 center buttons and touchpad. Icons and labels follow binding order and skip reserved bits.
inline constexpr auto kPadIconOrder = [] {
    std::array<unsigned, std::size(crimson::binding_detail::kButtons)> order{};
    std::size_t i = 0;
    for (const auto& button : crimson::binding_detail::kButtons) order[i++] = std::countr_zero(button.code);
    return order;
}();
static_assert([] {
    unsigned mask = 0;
    for (unsigned bit : kPadIconOrder) mask |= 1u << bit;
    return mask == CRIMSON_GAMEPAD_BINDING_MASK && std::popcount(mask) == kPadIconOrder.size();
}());
}
