#pragma once

#include <algorithm>
#include <cmath>

namespace cmm::ui::shader {

// [GameCSS] tabbar.css:77,80 opacity 与 opacity-weight；[GameEXE] detail-opacity-compose-body.txt:209-240 保持两者独立。
// [GameCSS] tabbar.css:77,80 opacity and opacity-weight; [GameEXE] detail-opacity-compose-body.txt:209-240 keeps them separate.
// [DXIL] docs/ui-pixel-audit-2026-11-28/evidence/generic.dxil.txt:2750-2759：实例透明度先按分段函数编码。
// [DXIL] docs/ui-pixel-audit-2026-11-28/evidence/generic.dxil.txt:2750-2759: encode instance opacity with the piecewise function first.
inline float EncodeNativeOpacity(float opacity) {
    const float value = std::clamp(opacity, 0.0f, 1.0f);
    return value <= 0.0031308f ? 12.92f * value
                             : 1.055f * std::pow(value, 1.0f / 2.4f) - 0.055f;
}

// [GameCSS] tabbar.css:77 的 weight=.5；[DXIL] generic.dxil.txt:2899-2930 在编码之后乘权重，不编码两者的乘积。
// [GameCSS] tabbar.css:77 weight=.5; [DXIL] generic.dxil.txt:2899-2930 applies weight after encoding, never encoding their product.
inline float NativeTextureOpacity(float opacity, float weight = 1.0f) {
    return EncodeNativeOpacity(opacity) * std::clamp(weight, 0.0f, 1.0f);
}

}
