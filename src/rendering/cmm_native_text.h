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

// 字体拥有原始字节。每个实例应在单个线程使用。
// The font owns its input bytes. Use each instance from one thread.
class NativeFont {
public:
    static std::vector<NativeFaceInfo> Describe(const std::vector<std::uint8_t>& bytes);
    static std::unique_ptr<NativeFont> Open(std::vector<std::uint8_t> bytes, unsigned faceIndex = 0);
    ~NativeFont();
    std::uint64_t Id() const noexcept { return id_; }

    // 单段单行文字按视觉顺序排列，保留 UTF-8 字节索引用于命中定位。
    // Shape one paragraph line in visual order with UTF-8 byte offsets for hit testing.
    bool ShapeLine(std::string_view utf8, float pixelSize, std::vector<PositionedGlyph>& result);
    bool Rasterize(std::uint32_t index, float pixelSize, GlyphMask& result);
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
    std::uint64_t id_;
};

}
