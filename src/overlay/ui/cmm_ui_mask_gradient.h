#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace cmm::ui::shader {

// [GameCSS] templatecommon.css:1535 .color-long-bg、settingsview.html:19,20,66,68 的遮罩方向；枚举来自 EXE RVA 0x316F40。
// [GameCSS] templatecommon.css:1535 .color-long-bg and settingsview.html:19,20,66,68 mask directions; enum from EXE RVA 0x316F40.
// 游戏的 vertical 表示左右边缘，horizontal 表示上下边缘；all 依赖形状距离，本辅助函数不处理。
// Native vertical selects left/right edges and horizontal selects top/bottom edges; all requires shape distance and is outside this helper.
enum class MaskGradientDirection : std::uint8_t {
    None = 0, Top = 1, Bottom = 2, Left = 3, Right = 4, Vertical = 5, Horizontal = 6
};

// [GameCSS] templatecommon.css:1535 mask-gradient-*；[DXIL] generic.dxil.txt:2249-2272 的整数百分比解包字段。
// [GameCSS] templatecommon.css:1535 mask-gradient-*; [DXIL] generic.dxil.txt:2249-2272 integer-percent unpacked fields.
struct QuantizedMaskGradient {
    std::uint8_t widthPercent = 100;
    std::uint8_t startPercent = 0;
    std::uint8_t startOpacityPercent = 100;
    std::uint8_t endOpacityPercent = 0;
    std::uint8_t directionBits = 0;
    bool operator==(const QuantizedMaskGradient&) const = default;
};

// [GameCSS] templatecommon.css:1535、settingsview.html:19,20,66,68：像素长度与省略值的打包由 EXE RVA 0x3A5F170-0x3A5F6C4 证明。
// [GameCSS] templatecommon.css:1535 and settingsview.html:19,20,66,68: pixel-length and omitted-value packing proven by EXE RVA 0x3A5F170-0x3A5F6C4.
// 物理轴尺寸和 CSS 缩放须来自同一坐标空间；省略宽度为 100%，省略起点为 100-widthPercent。
// Physical axis sizes and CSS scale must share a coordinate space; omitted width is 100%, omitted start is 100-widthPercent.
// 仅接受已核实的正常范围；宽度量化为零或超出有符号字节时返回空值，避免假造原生退化行为。
// Only the verified regular range is accepted; zero quantized width or signed-byte overflow returns empty instead of inventing native degenerate behavior.
inline std::optional<QuantizedMaskGradient> QuantizeMaskGradient(
    MaskGradientDirection direction, float physicalWidth, float physicalHeight, float cssScale,
    std::optional<float> widthCssPx = std::nullopt,
    std::optional<float> startCssPx = std::nullopt,
    float startOpacity = 1.0f, float endOpacity = 0.0f) {
    constexpr std::array<std::uint8_t, 7> bits{0, 8, 2, 1, 4, 5, 10};
    const auto index = static_cast<std::size_t>(direction);
    if (index >= bits.size()) return std::nullopt;
    if (direction == MaskGradientDirection::None) return QuantizedMaskGradient{};
    const bool useWidth = direction == MaskGradientDirection::Left
        || direction == MaskGradientDirection::Right || direction == MaskGradientDirection::Vertical;
    const float axis = useWidth ? physicalWidth : physicalHeight;
    if (!std::isfinite(axis) || axis <= 0.0f || !std::isfinite(cssScale) || cssScale <= 0.0f
        || !std::isfinite(startOpacity) || !std::isfinite(endOpacity)
        || startOpacity < 0.0f || startOpacity > 1.0f || endOpacity < 0.0f || endOpacity > 1.0f)
        return std::nullopt;
    const float width = widthCssPx ? std::trunc((*widthCssPx * cssScale / axis) * 100.0f) : 100.0f;
    if (!std::isfinite(width) || width < 1.0f || width > 127.0f) return std::nullopt;
    const float start = startCssPx ? std::trunc((*startCssPx * cssScale / axis) * 100.0f) : 100.0f - width;
    if (!std::isfinite(start) || start < 0.0f || start > 255.0f) return std::nullopt;
    return QuantizedMaskGradient{
        static_cast<std::uint8_t>(width), static_cast<std::uint8_t>(start),
        static_cast<std::uint8_t>(std::trunc(startOpacity * 100.0f)),
        static_cast<std::uint8_t>(std::trunc(endOpacity * 100.0f)), bits[index]};
}

// [GameCSS] templatecommon.css:1535、settingsview.html:19,20,66,68；[DXIL] generic.dxil.txt:2291-2333：线性距离，不是平方衰减。
// [GameCSS] templatecommon.css:1535 and settingsview.html:19,20,66,68; [DXIL] generic.dxil.txt:2291-2333: linear distance, not squared attenuation.
// 多边缘重叠时游戏使用加法并保留未饱和值；覆盖率合成和最终 alpha 饱和由调用方负责。
// Overlapping edges use addition and preserve the unsaturated result; coverage composition and final alpha saturation belong to the caller.
inline float SampleMaskGradient(const QuantizedMaskGradient& params, float u, float v) {
    if (!params.directionBits) return 1.0f;
    if (!params.widthPercent) return 0.0f;
    const float width = params.widthPercent * 0.01f;
    const float start = params.startPercent * 0.01f;
    const std::array<float, 4> distance{1.0f - start - v, u - start, v - start, 1.0f - start - u};
    constexpr std::array<std::uint8_t, 4> bits{8, 4, 2, 1};
    float combined = 0.0f;
    for (std::size_t i = 0; i < bits.size(); ++i) {
        const float ramp = std::min(std::max(distance[i], 0.0f) / width, 1.0f);
        combined += (params.directionBits & bits[i]) ? 1.0f - ramp : 1.0f;
    }
    combined -= 3.0f;
    return (combined * params.startOpacityPercent + (1.0f - combined) * params.endOpacityPercent) * 0.01f;
}

}
