#pragma once

#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

namespace cmm::ui {

// [GameCSS] templatecommon.css:366 .interaction-keyguide-text 描边为 1px；[GameDXIL] font.dxil.txt:747-825 取屏幕像素九邻域最大覆盖率。
// [GameCSS] templatecommon.css:366 .interaction-keyguide-text uses a 1px stroke; [GameDXIL] font.dxil.txt:747-825 takes the maximum coverage over nine screen-pixel neighbors.
// UV 导数给出一屏幕像素的偏移；输入已栅格化为目标像素，因此这里不再按 UI 缩放放大半径。
// UV derivatives provide one screen-pixel offsets; the input is already rasterized at target resolution, so UI scaling does not enlarge this radius again.
inline bool DilateGameTextStrokeCoverage(std::span<const uint8_t> coverage,
                                         uint32_t width, uint32_t height,
                                         std::vector<uint8_t>& dilated) {
    dilated.clear();
    const size_t count = static_cast<size_t>(width) * height;
    if (width == 0 || height == 0 || coverage.size() != count) return false;
    dilated.resize(count);
    for (uint32_t y = 0; y < height; ++y) {
        const uint32_t y0 = y > 0 ? y - 1 : 0;
        const uint32_t y1 = std::min(y + 1, height - 1);
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t x0 = x > 0 ? x - 1 : 0;
            const uint32_t x1 = std::min(x + 1, width - 1);
            uint8_t value = 0;
            for (uint32_t yy = y0; yy <= y1; ++yy)
                for (uint32_t xx = x0; xx <= x1; ++xx)
                    value = std::max(value, coverage[static_cast<size_t>(yy) * width + xx]);
            dilated[static_cast<size_t>(y) * width + x] = value;
        }
    }
    return true;
}

}
