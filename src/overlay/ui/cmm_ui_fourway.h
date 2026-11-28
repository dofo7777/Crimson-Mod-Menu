#pragma once

#include "cmm_ui_native_opacity.h"

#include <d2d1.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

namespace cmm::ui::shader {

// [GameCSS] gamecommon.css:949-960 preset-list-item-focus-line：静止四向绿通道噪声，右下象限，屏幕 UV。
// [GameCSS] gamecommon.css:949-960 preset-list-item-focus-line: static four-way green noise, bottom-right quadrant, screen UV.
struct FourWayMaskParams {
    float originalMaskRatio = 1.0f;
    float fourWayMaskRatio = 0.5f;
    float intensity = 1.0f;
    float falloff = 1.0f;
    float uvTilingX = 3.0f;
    float uvTilingY = 3.0f;
    bool invert = true;
    bool operator==(const FourWayMaskParams&) const = default;
};

struct FourWayNoiseView {
    std::span<const std::uint8_t> green;
    UINT width = 0;
    UINT height = 0;
};

// [GameCSS] templatecommon.css:1514：4px、3px 圆角与双轴边界抗锯齿；输入为正向等比缩放后的屏幕矩形。
// [GameCSS] templatecommon.css:1514: 4px, 3px radius and both-axis boundary AA; input is a screen rectangle after positive uniform scaling.
// [GameDXIL] fourway.dxil.txt:830-847,1268-1331,1632-1668：圆角 SDF、屏幕边宽量化、固定 2px 的内外 smoothstep。
// [GameDXIL] fourway.dxil.txt:830-847,1268-1331,1632-1668: rounded SDF, screen border-width quantization, and fixed 2px inner/outer smoothstep.
inline float SampleNativeFocusBorderCoverage(const D2D1_RECT_F& screenBounds, float screenX,
                                             float screenY, float uniformScale) {
    if (uniformScale <= 0.0f || screenBounds.right <= screenBounds.left || screenBounds.bottom <= screenBounds.top) return 0.0f;
    const float halfWidth = (screenBounds.right - screenBounds.left) * 0.5f;
    const float halfHeight = (screenBounds.bottom - screenBounds.top) * 0.5f;
    const float radius = std::min(2.0f * std::min(halfWidth, halfHeight), 3.0f * uniformScale);
    const float qx = std::fabs(screenX - (screenBounds.left + halfWidth)) - halfWidth + radius;
    const float qy = std::fabs(screenY - (screenBounds.top + halfHeight)) - halfHeight + radius;
    const float outerX = std::max(qx, 0.0f), outerY = std::max(qy, 0.0f);
    const float distance = radius - std::min(std::max(qx, qy), 0.0f)
        - std::sqrt(outerX * outerX + outerY * outerY);
    const float roundedWidth = std::max(1.0f, std::floor(4.0f * uniformScale));
    const float width = roundedWidth < 4.0f ? std::max(roundedWidth, roundedWidth * 0.5f + 2.0f) : roundedWidth;
    if (distance <= 0.0f || distance >= width) return 0.0f;
    const auto smoothstep = [](float value) {
        const float t = std::clamp(value, 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    };
    return distance > width * 0.5f ? 1.0f - smoothstep((2.0f - width + distance) * 0.5f)
                                        : smoothstep(distance * 0.5f);
}

// [GameCSS] gamecommon.css:949-960；[DXIL] fourway.dxil.txt:2926-3039：point-clamp LOD0，四次方求和再反相/强度/幂/比例。
// [GameCSS] gamecommon.css:949-960; [DXIL] fourway.dxil.txt:2926-3039: point-clamp LOD0, sum fourth powers, then invert/intensity/power/ratio.
inline float SampleFourWayRemoval(FourWayNoiseView noise, float screenU, float screenV,
                                  const FourWayMaskParams& params) {
    if (!noise.width || !noise.height || noise.green.size() != std::size_t(noise.width) * noise.height) return 0.0f;
    constexpr std::array<std::array<float, 2>, 4> offsets{{
        {0.0f, 0.0f}, {0.20900000631809235f, 0.17749999463558197f},
        {0.4325000047683716f, 0.07400000095367432f}, {0.3255000114440918f, 0.37599998712539673f}
    }};
    float sum = 0.0f;
    for (const auto& offset : offsets) {
        const float u = (screenU + offset[0]) * params.uvTilingX;
        const float v = (screenV + offset[1]) * params.uvTilingY;
        const float texU = (u - std::floor(u) + 1.0f) * 0.5f;
        const float texV = (v - std::floor(v) + 1.0f) * 0.5f;
        const UINT x = std::min(noise.width - 1, static_cast<UINT>(texU * noise.width));
        const UINT y = std::min(noise.height - 1, static_cast<UINT>(texV * noise.height));
        const float n = noise.green[std::size_t(y) * noise.width + x] / 255.0f;
        sum += (n * n) * (n * n);
    }
    const float mask = std::clamp(params.invert ? 1.0f - sum : sum, 0.0f, 1.0f);
    return std::clamp(std::pow(std::max(0.0f, mask * params.intensity), params.falloff), 0.0f, 1.0f)
        * params.fourWayMaskRatio;
}

// [GameCSS] templatecommon.css:1526 opacity；[DXIL] fourway.dxil.txt:2753-2762,2806-2808,3063-3070：先编码实例透明度并扣减遮罩。
// [GameCSS] templatecommon.css:1526 opacity; [DXIL] fourway.dxil.txt:2753-2762,2806-2808,3063-3070: encode instance opacity before subtracting the mask.
// 此处输入是着色器实例透明度；CSS 到实例常量的 CPU 转换仍需实机确认，不能推广至其他材质。
// The input is shader instance opacity; the CPU CSS-to-instance conversion still needs capture and must not be generalized to other materials.
inline float ComposeFourWayAlpha(float coverage, float instanceOpacity, float removal,
                                 float originalMaskRatio = 1.0f, float opacityWeight = 1.0f) {
    if (coverage < 1.0e-7f) return 0.0f;
    const float encoded = EncodeNativeOpacity(instanceOpacity);
    const float original = std::clamp(coverage * encoded * originalMaskRatio, 0.0f, 1.0f);
    return opacityWeight * std::clamp(original - std::clamp(removal, 0.0f, 1.0f), 0.0f, 1.0f);
}

// [GameCSS] templatecommon.css:1514,1685：缓存 4px 金边覆盖率和屏幕噪声；稳定帧仅提交已上传的位图。
// [GameCSS] templatecommon.css:1514,1685: cache 4px border coverage and screen noise; steady frames submit only the uploaded bitmap.
class FourWayBorderRenderer {
public:
    bool Initialize(IWICImagingFactory* wic, HMODULE module, int resourceId);
    void Reset();
    bool Draw(ID2D1RenderTarget* dc, const D2D1_RECT_F& bounds, float instanceOpacity,
              const FourWayMaskParams& params);
    FourWayNoiseView Noise() const { return {m_green, m_noiseWidth, m_noiseHeight}; }
    std::uint64_t SurfaceBuildCount() const { return m_surfaceBuildCount; }

private:
    Microsoft::WRL::ComPtr<IWICImagingFactory> m_wic;
    std::vector<std::uint8_t> m_green;
    UINT m_noiseWidth = 0, m_noiseHeight = 0;
    // 多面板可同时显示焦点；独立缓存避免主列表和搜索框每帧交替重建表面。
    // Multiple panels can show focus simultaneously; separate caches prevent list and search rows rebuilding surfaces every frame.
    struct CachedBorder {
        Microsoft::WRL::ComPtr<IWICBitmap> coverage;
        Microsoft::WRL::ComPtr<ID2D1RenderTarget> scratch;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> white;
        Microsoft::WRL::ComPtr<ID2D1Bitmap> output;
        ID2D1RenderTarget* target = nullptr;
        std::vector<std::uint8_t> coveragePixels, pixels;
        std::vector<float> coverageValues, removal;
        UINT width = 0, height = 0;
        std::array<float, 14> geometryKey{};
        FourWayMaskParams params{};
        float opacity = -1.0f;
        bool valid = false;
        std::uint64_t used = 0;
    };
    std::array<CachedBorder, 4> m_cache;
    std::uint64_t m_clock = 0, m_surfaceBuildCount = 0;
};

}
