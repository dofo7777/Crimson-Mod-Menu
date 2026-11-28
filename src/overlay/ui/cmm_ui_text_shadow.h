#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

namespace cmm::ui {

// 复用滤波暂存区；坐标采样权重只按行列计算，不在每个像素重复 floor 与边界换算。
// Reuse filter scratch space; compute sampling weights per row and column instead of repeating floor and bounds arithmetic per pixel.
struct TextShadowFilterScratch {
    struct Sample { int first = -1, second = -1; float fraction = 0; };
    struct Pair { Sample minus, plus; };
    std::vector<float> horizontal;
    std::vector<Pair> columns, rows;
};

// [GameCSS] cdcommon_font.css:6 .font-title-main 的 text-shadow 第三个长度为 1px；DXIL font.dxil.txt:1570-1632 使用双线性九点加权。
// [GameCSS] cdcommon_font.css:6 .font-title-main uses 1px as the third text-shadow length; font.dxil.txt:1570-1632 uses nine weighted bilinear samples.
// 原生核为 [1,2,1] 的二维外积除以 16；透明边界避免字形边缘扩展成整块颜色。
// The native kernel is the outer product of [1,2,1] divided by 16; transparent boundaries prevent extending glyph edges into solid color.
inline bool FilterGameTextShadowCoverage(std::span<const uint8_t> coverage,
                                         uint32_t width, uint32_t height,
                                         float stepX, float stepY,
                                         std::vector<uint8_t>& filtered,
                                         TextShadowFilterScratch* reusable = nullptr) {
    filtered.clear();
    const size_t count = static_cast<size_t>(width) * height;
    if (width == 0 || height == 0 || coverage.size() != count ||
        !std::isfinite(stepX) || !std::isfinite(stepY) || stepX < 0.0f || stepY < 0.0f)
        return false;
    TextShadowFilterScratch local;
    auto& scratch = reusable ? *reusable : local;
    scratch.horizontal.resize(count);
    scratch.columns.resize(width);
    scratch.rows.resize(height);
    const auto sampleAt = [](float position, uint32_t size) {
        TextShadowFilterScratch::Sample sample;
        if (position <= -1.0f || position >= static_cast<float>(size)) return sample;
        const int first = static_cast<int>(std::floor(position));
        sample.first = first;
        sample.second = first + 1 < static_cast<int>(size) ? first + 1 : -1;
        sample.fraction = position - static_cast<float>(first);
        return sample;
    };
    for (uint32_t x = 0; x < width; ++x)
        scratch.columns[x] = {sampleAt(static_cast<float>(x) - stepX, width), sampleAt(static_cast<float>(x) + stepX, width)};
    for (uint32_t y = 0; y < height; ++y)
        scratch.rows[y] = {sampleAt(static_cast<float>(y) - stepY, height), sampleAt(static_cast<float>(y) + stepY, height)};
    const auto sampleRow = [](const uint8_t* row, const TextShadowFilterScratch::Sample& sample) {
        const float a = sample.first >= 0 ? static_cast<float>(row[sample.first]) : 0.0f;
        const float b = sample.second >= 0 ? static_cast<float>(row[sample.second]) : 0.0f;
        return a + (b - a) * sample.fraction;
    };
    for (uint32_t y = 0; y < height; ++y) {
        const auto* row = coverage.data() + static_cast<size_t>(y) * width;
        auto* output = scratch.horizontal.data() + static_cast<size_t>(y) * width;
        for (uint32_t x = 0; x < width; ++x) {
            output[x] = (sampleRow(row, scratch.columns[x].minus) + 2.0f * row[x] +
                         sampleRow(row, scratch.columns[x].plus)) * 0.25f;
        }
    }
    const auto rowAt = [&](int y) { return y < 0 ? nullptr : scratch.horizontal.data() + static_cast<size_t>(y) * width; };
    const auto sampleColumn = [](const float* first, const float* second, uint32_t x, float fraction) {
        const float a = first ? first[x] : 0.0f, b = second ? second[x] : 0.0f;
        return a + (b - a) * fraction;
    };
    filtered.resize(count);
    for (uint32_t y = 0; y < height; ++y) {
        const auto& pair = scratch.rows[y];
        const auto* minus0 = rowAt(pair.minus.first);
        const auto* minus1 = rowAt(pair.minus.second);
        const auto* plus0 = rowAt(pair.plus.first);
        const auto* plus1 = rowAt(pair.plus.second);
        const auto* center = rowAt(static_cast<int>(y));
        auto* output = filtered.data() + static_cast<size_t>(y) * width;
        for (uint32_t x = 0; x < width; ++x) {
            const float value = (sampleColumn(minus0, minus1, x, pair.minus.fraction) + 2.0f * center[x] +
                                 sampleColumn(plus0, plus1, x, pair.plus.fraction)) * 0.25f;
            output[x] = static_cast<uint8_t>(std::clamp(std::lround(value), 0L, 255L));
        }
    }
    return true;
}

}
