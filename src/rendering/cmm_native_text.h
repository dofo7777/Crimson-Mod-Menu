#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace cmm::rendering {

struct PositionedGlyph {
    std::uint32_t index;
    std::uint32_t cluster;
    float x;
    float y;
    float advance;
};

struct NativeFaceInfo {
    std::wstring family;
    unsigned faceIndex;
    bool regular;
};

struct GlyphMask {
    unsigned width = 0;
    unsigned height = 0;
    int left = 0;
    int top = 0;
    std::vector<std::uint8_t> coverage;
};

// 以像素为单位的垂直度量；lineHeight 含行距，供排版按自然行高换行。
// Vertical metrics in pixels; lineHeight includes the line gap so layout can use the natural lead.
struct FaceMetrics {
    float ascent = 0.0f;
    float descent = 0.0f;
    float lineHeight = 0.0f;
};

// 字体拥有原始字节。所有会修改 FT_Face/hb_font_t 的操作内部持同一把互斥量，
// 因此字体栈缓存共享的同一个实例在多线程排版、度量与栅格化下也是安全的。
// The font owns its input bytes. Every operation that mutates the FT_Face/hb_font_t holds one internal mutex,
// so the single instance shared by the font stack cache stays safe under concurrent shaping, metrics and
// rasterization.
class NativeFont {
public:
    static std::vector<NativeFaceInfo> Describe(const std::vector<std::uint8_t>& bytes);
    static std::unique_ptr<NativeFont> Open(std::vector<std::uint8_t> bytes, unsigned faceIndex = 0);
    ~NativeFont();
    std::uint64_t CacheId() const noexcept { return cacheId_; }

    // 单段单行文字按视觉顺序排列，保留 UTF-8 字节索引用于命中定位。
    // Shape one paragraph line in visual order with UTF-8 byte offsets for hit testing.
    bool ShapeLine(std::string_view utf8, float pixelSize, std::vector<PositionedGlyph>& result);
    // bold 为真时按合成加粗栅格化：渲染前沿轮廓法线外扩约 1/24 em（FreeType outline embolden），
    // 不改变 advance 与度量，因此排版结果无需重建；位图字形没有轮廓可扩，保持原样。
    // When bold is true the glyph is rasterized with synthetic bold: the outline is expanded along its normals
    // by about 1/24 em before rendering (FreeType outline embolden). Advances and metrics are unchanged, so
    // layouts need no rebuild; bitmap glyphs have no outline to expand and stay as they are.
    // 栅格化启用 light hinting（竖笔画网格拟合，与 DirectWrite 默认渲染口径一致），并对覆盖率套用
    // DirectWrite 默认 gamma=1.8 的校正表；两项都只影响字形位图本身，不影响 advance 与度量。
    // Rasterization enables light hinting (vertical-stem grid fitting, matching DirectWrite's default
    // rendering convention) and applies DirectWrite's default gamma=1.8 correction LUT to the coverage;
    // both only affect the glyph bitmap itself, never advances or metrics.
    bool Rasterize(std::uint32_t index, float pixelSize, GlyphMask& result, bool bold = false);
    // 读取字面垂直度量；失败时返回 false，调用方按字号比例兜底。
    // Read the face's vertical metrics; false on failure, so callers can fall back to a size ratio.
    bool Metrics(float pixelSize, FaceMetrics& result);
    // 查询字符是否由该字体提供，供逐字回退选择字体。
    // Resolve a character to this face's glyph, used to pick a font per character.
    unsigned GlyphIndex(std::uint32_t codepoint) const;

private:
    struct Impl;
    explicit NativeFont(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
    std::uint64_t cacheId_;
};

}
