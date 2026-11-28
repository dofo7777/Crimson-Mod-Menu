#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

namespace cmm::ui {

// [GameCSS] cdcommon_font.css:6 .font-title-main 的 text-shadow 第三个长度为 1px；DXIL font.dxil.txt:1570-1632 使用双线性九点加权。
// [GameCSS] cdcommon_font.css:6 .font-title-main uses 1px as the third text-shadow length; font.dxil.txt:1570-1632 uses nine weighted bilinear samples.
// 原生核为 [1,2,1] 的二维外积除以 16；透明边界避免字形边缘扩展成整块颜色。
// The native kernel is the outer product of [1,2,1] divided by 16; transparent boundaries prevent extending glyph edges into solid color.
inline bool FilterGameTextShadowCoverage(std::span<const uint8_t> coverage,
                                         uint32_t width, uint32_t height,
                                         float stepX, float stepY,
                                         std::vector<uint8_t>& filtered) {
    filtered.clear();
    const size_t count = static_cast<size_t>(width) * height;
    if (width == 0 || height == 0 || coverage.size() != count ||
        !std::isfinite(stepX) || !std::isfinite(stepY) || stepX < 0.0f || stepY < 0.0f)
        return false;
    std::vector<float> horizontal(count);
    const auto sampleRow = [&](uint32_t y, float x) {
        if (x <= -1.0f || x >= static_cast<float>(width)) return 0.0f;
        const int x0 = static_cast<int>(std::floor(x));
        const float t = x - static_cast<float>(x0);
        const float a = x0 >= 0 ? static_cast<float>(coverage[static_cast<size_t>(y) * width + x0]) : 0.0f;
        const float b = x0 + 1 < static_cast<int>(width) ? static_cast<float>(coverage[static_cast<size_t>(y) * width + x0 + 1]) : 0.0f;
        return a + (b - a) * t;
    };
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            horizontal[static_cast<size_t>(y) * width + x] =
                (sampleRow(y, static_cast<float>(x) - stepX) +
                 2.0f * coverage[static_cast<size_t>(y) * width + x] +
                 sampleRow(y, static_cast<float>(x) + stepX)) * 0.25f;
        }
    }
    const auto sampleColumn = [&](uint32_t x, float y) {
        if (y <= -1.0f || y >= static_cast<float>(height)) return 0.0f;
        const int y0 = static_cast<int>(std::floor(y));
        const float t = y - static_cast<float>(y0);
        const float a = y0 >= 0 ? horizontal[static_cast<size_t>(y0) * width + x] : 0.0f;
        const float b = y0 + 1 < static_cast<int>(height) ? horizontal[static_cast<size_t>(y0 + 1) * width + x] : 0.0f;
        return a + (b - a) * t;
    };
    filtered.resize(count);
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const float value = (sampleColumn(x, static_cast<float>(y) - stepY) +
                                 2.0f * horizontal[static_cast<size_t>(y) * width + x] +
                                 sampleColumn(x, static_cast<float>(y) + stepY)) * 0.25f;
            filtered[static_cast<size_t>(y) * width + x] =
                static_cast<uint8_t>(std::clamp(std::lround(value), 0L, 255L));
        }
    }
    return true;
}

}
