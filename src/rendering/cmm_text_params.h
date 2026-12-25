#pragma once

#include "crimson_mod_menu_api.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

// 本文件：CrimsonDrawTextParams 的归一化读取 —— 同时兼容无 struct_size 的旧版 40 字节布局与
// 首字段为 struct_size 的新版布局，调用方（绘制、度量、批次）只消费归一化后的 DrawTextStyle。
// This file: normalized reading of CrimsonDrawTextParams — accepts both the legacy 40-byte layout without
// struct_size and the versioned layout with struct_size first; consumers (drawing, measuring, the instance
// batch) only read the normalized DrawTextStyle.

namespace cmm::rendering {

// 归一化后的文本绘制样式。hasBold/hasStroke/hasNoWrap 表示调用方的结构体覆盖对应尾字段；
// 旧版布局调用方三项均为 false， bold/strokeWidth/strokeColor/noWrap 保持零值（noWrap 为 0 即默认换行）。
// Normalized text draw style. hasBold/hasStroke/hasNoWrap tell whether the caller's struct covers the
// corresponding tail fields; legacy-layout callers have all three false and bold/strokeWidth/strokeColor/
// noWrap stay zero (noWrap 0 means the default word wrap).
struct DrawTextStyle {
    float fontSize = 0.0f;
    const CrimsonColorRGBA* color = nullptr;
    int shadowed = 0;
    int textAlignment = 0;
    int paragraphAlignment = 0;
    const wchar_t* customFontFamily = nullptr;
    std::uint32_t bold = 0;
    float strokeWidth = 0.0f;
    CrimsonColorRGBA strokeColor{};
    std::uint32_t noWrap = 0;
    bool hasBold = false;
    bool hasStroke = false;
    bool hasNoWrap = false;
    // 调用方声称的布局与任何已知布局都不一致时为 false（见 ReadDrawTextStyle），调用方应拒绝而不是按旧布局读取。
    // False when the caller's declared layout matches no known layout (see ReadDrawTextStyle); callers should
    // refuse instead of reading it as the legacy layout.
    bool valid = true;
};

// API 扩展文字装饰：加粗与矢量描边，由 CrimsonDrawTextParams 的新增尾字段派生，
// 贯穿 gfx::Surface::DrawTextLayout 与 GpuDrawBatch::AddLayout 直到字形栅格化。
// Extra text decoration from the API: bold and vector stroke, derived from the new tail fields of
// CrimsonDrawTextParams, threaded through gfx::Surface::DrawTextLayout and GpuDrawBatch::AddLayout down to
// glyph rasterization.
struct TextStyleEx {
    bool bold = false;
    // 逻辑像素；<=0 或非有限值表示不描边。AddLayout 按绘制变换缩放到设备像素并取整为膨胀半径。
    // Logical pixels; <= 0 or non-finite disables the stroke. AddLayout scales it to device pixels by the draw
    // transform and rounds it up to the dilation radius.
    float strokeWidth = 0.0f;
    CrimsonColorRGBA strokeColor{};
};

// 旧版探测窗口上界：合理的 struct_size 不会超过 64KiB，而旧调用方首字（font_size 浮点位模式）
// 只有在字号为无意义的正 denormal（~1e-41）时才会落进窗口，属于已损输入，接受该极端误判。
// Upper bound of the legacy-probe window: a plausible struct_size never exceeds 64 KiB, and a legacy caller's
// first word (the font_size float bit pattern) only lands inside the window for a meaningless positive
// denormal size (~1e-41) — already-corrupt input, so that extreme misjudgement is accepted.
inline constexpr std::uint32_t kTextParamsSizeWindowMax = 65535u;

// 读取调用方给定的 CrimsonDrawTextParams（可能为旧版布局）。所有字段都按字节偏移用 memcpy 读取，
// 避免把旧版布局对象按新版类型解引用；font_size 是唯一偏移变化的既有字段（旧版 @0，新版 @4）。
// Reads a caller-supplied CrimsonDrawTextParams (possibly legacy layout). Every field is read by byte offset
// with memcpy so a legacy-layout object is never dereferenced as the new type; font_size is the only existing
// field whose offset moves (legacy @0, versioned @4).
inline DrawTextStyle ReadDrawTextStyle(const CrimsonDrawTextParams* params) {
    DrawTextStyle style{};
    if (!params) return style;
    const auto* bytes = reinterpret_cast<const unsigned char*>(params);
    std::uint32_t head = 0;
    std::memcpy(&head, bytes, sizeof(head));
    // 首字落进 [旧版字节数, 64KiB] 窗口即为新版布局；旧版调用方首字是 font_size 浮点位模式，
    // 任何合理字号（<=0 得 0 或负数位模式，>=1 得 >=0x3F800000）都不在窗口内。
    // A first word inside [legacy bytes, 64 KiB] means the versioned layout; a legacy caller's first word is
    // the font_size float bit pattern, which no sane size (<=0 gives 0 or a negative pattern, >=1 gives
    // >=0x3F800000) lands inside the window.
    const bool versioned = head >= CRIMSON_DRAW_TEXT_PARAMS_LEGACY_BYTES && head <= kTextParamsSizeWindowMax;
    // 首字非零却小于旧版字节数：这样的 struct_size 连旧版字段都覆盖不了，与任何已知布局都不一致。
    // 旧版调用方的首字是 font_size 浮点位模式，落进 [1,39] 只可能是无意义的正 denormal（~1e-44），
    // 属于已损输入；与其按旧布局越界读取调用方声明边界之外的字段，不如明确标记无效。
    // A non-zero first word below the legacy byte count is a struct_size that cannot cover even the legacy
    // fields and matches no known layout. A legacy caller's first word is the font_size bit pattern, which lands
    // in [1,39] only for a meaningless positive denormal (~1e-44) — already-corrupt input; rather than reading
    // past the caller's declared bound as the legacy layout, mark it invalid explicitly.
    if (head != 0 && head < CRIMSON_DRAW_TEXT_PARAMS_LEGACY_BYTES) {
        style.valid = false;
        return style;
    }
    const std::uint32_t size = versioned ? head : CRIMSON_DRAW_TEXT_PARAMS_LEGACY_BYTES;
    const std::size_t fontSizeOffset = versioned ? offsetof(CrimsonDrawTextParams, font_size) : 0u;
    if (size >= fontSizeOffset + sizeof(style.fontSize))
        std::memcpy(&style.fontSize, bytes + fontSizeOffset, sizeof(style.fontSize));
    // 其余既有字段在新旧布局中偏移相同，按 size 守卫读取；旧版调用方 size 取 40，行为与旧宿主逐字节一致。
    // Every other existing field keeps the same offset in both layouts and is read behind the size guard; a
    // legacy caller takes size 40, byte-identical to the old host's behaviour.
    if (size >= offsetof(CrimsonDrawTextParams, color) + sizeof(style.color))
        std::memcpy(&style.color, bytes + offsetof(CrimsonDrawTextParams, color), sizeof(style.color));
    if (size >= offsetof(CrimsonDrawTextParams, shadowed) + sizeof(style.shadowed))
        std::memcpy(&style.shadowed, bytes + offsetof(CrimsonDrawTextParams, shadowed), sizeof(style.shadowed));
    if (size >= offsetof(CrimsonDrawTextParams, text_alignment) + sizeof(style.textAlignment))
        std::memcpy(&style.textAlignment, bytes + offsetof(CrimsonDrawTextParams, text_alignment),
                    sizeof(style.textAlignment));
    if (size >= offsetof(CrimsonDrawTextParams, paragraph_alignment) + sizeof(style.paragraphAlignment))
        std::memcpy(&style.paragraphAlignment, bytes + offsetof(CrimsonDrawTextParams, paragraph_alignment),
                    sizeof(style.paragraphAlignment));
    if (size >= offsetof(CrimsonDrawTextParams, custom_font_family) + sizeof(style.customFontFamily))
        std::memcpy(&style.customFontFamily, bytes + offsetof(CrimsonDrawTextParams, custom_font_family),
                    sizeof(style.customFontFamily));
    // 新增尾字段只有新版布局才可能具备，且各自按 struct_size 守卫。
    // The new tail fields can only exist on the versioned layout, each behind its own struct_size guard.
    if (versioned && size >= offsetof(CrimsonDrawTextParams, bold) + sizeof(style.bold)) {
        std::memcpy(&style.bold, bytes + offsetof(CrimsonDrawTextParams, bold), sizeof(style.bold));
        style.hasBold = true;
    }
    if (versioned &&
        size >= offsetof(CrimsonDrawTextParams, stroke_color) + sizeof(style.strokeColor)) {
        std::memcpy(&style.strokeWidth, bytes + offsetof(CrimsonDrawTextParams, stroke_width),
                    sizeof(style.strokeWidth));
        std::memcpy(&style.strokeColor, bytes + offsetof(CrimsonDrawTextParams, stroke_color),
                    sizeof(style.strokeColor));
        style.hasStroke = true;
    }
    if (versioned && size >= offsetof(CrimsonDrawTextParams, no_wrap) + sizeof(style.noWrap)) {
        std::memcpy(&style.noWrap, bytes + offsetof(CrimsonDrawTextParams, no_wrap), sizeof(style.noWrap));
        style.hasNoWrap = true;
    }
    return style;
}

} // namespace cmm::rendering
