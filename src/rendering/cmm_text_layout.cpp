#include "cmm_text_layout.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

// 本文件：TextLayout 实现 —— 段落切分、逐字回退选字、HarfBuzz 整形、视觉顺序换行与命中测试
// This file: the TextLayout implementation — paragraph splitting, per-character font fallback,
// HarfBuzz shaping, visual-order wrapping and hit testing.

namespace cmm::rendering {
namespace {

struct Codepoint {
    std::uint32_t value = 0;
    std::uint32_t offset = 0;
    std::uint32_t units = 1;
};

bool Space(std::uint32_t value) {
    return value == U' ' || value == U'\t' || value == 0x00A0u;
}

// 东亚宽字与全角标点可在任意两字之间断行。
// East Asian wide glyphs and full-width punctuation break between any two characters.
bool Cjk(std::uint32_t value) {
    return (value >= 0x1100u && value <= 0x11FFu) || (value >= 0x2E80u && value <= 0xA4CFu) ||
        (value >= 0xAC00u && value <= 0xD7A3u) || (value >= 0xF900u && value <= 0xFAFFu) ||
        (value >= 0xFE30u && value <= 0xFE6Fu) || (value >= 0xFF00u && value <= 0xFF60u) ||
        (value >= 0xFFE0u && value <= 0xFFE6u) || (value >= 0x20000u && value <= 0x3FFFDu);
}

void AppendUtf8(std::string& out, std::uint32_t value) {
    if (value < 0x80u) {
        out.push_back(static_cast<char>(value));
    } else if (value < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (value >> 6)));
        out.push_back(static_cast<char>(0x80u | (value & 0x3Fu)));
    } else if (value < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (value >> 12)));
        out.push_back(static_cast<char>(0x80u | ((value >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (value & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (value >> 18)));
        out.push_back(static_cast<char>(0x80u | ((value >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((value >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (value & 0x3Fu)));
    }
}

std::vector<Codepoint> Decode(std::wstring_view text, std::size_t begin, std::size_t end) {
    std::vector<Codepoint> result;
    result.reserve(end - begin);
    for (std::size_t i = begin; i < end; ++i) {
        const auto low = static_cast<std::uint32_t>(text[i]) & 0xFFFFu;
        if (low >= 0xD800u && low <= 0xDBFFu && i + 1 < end) {
            const auto high = static_cast<std::uint32_t>(text[i + 1]) & 0xFFFFu;
            if (high >= 0xDC00u && high <= 0xDFFFu) {
                result.push_back({0x10000u + ((low - 0xD800u) << 10) + (high - 0xDC00u),
                                  static_cast<std::uint32_t>(i), 2});
                ++i;
                continue;
            }
        }
        result.push_back({low, static_cast<std::uint32_t>(i), 1});
    }
    return result;
}

// 按同一字体切段整形；簇字节偏移换算回 UTF-16 码元，与 DirectWrite 的度量口径一致。
// Shape runs grouped by font; map cluster byte offsets back to UTF-16 code units to match DirectWrite metrics.
bool ShapeRun(NativeFont* font, const std::vector<Codepoint>& codepoints, std::size_t begin, std::size_t end,
              unsigned fontIndex, float size, std::vector<GlyphPlacement>& out, float& cursor) {
    if (!font || begin >= end) return false;
    std::string utf8;
    utf8.reserve((end - begin) * 3);
    struct ByteStop { std::size_t bytes; std::uint32_t position; };
    std::vector<ByteStop> stops;
    stops.reserve(end - begin);
    for (std::size_t i = begin; i < end; ++i) {
        stops.push_back({utf8.size(), codepoints[i].offset});
        AppendUtf8(utf8, codepoints[i].value);
    }
    std::vector<PositionedGlyph> shaped;
    if (!font->ShapeLine(utf8, size, shaped)) return false;
    // ShapeLine 已经累加了段内推进量，只加上前面各字体段的总宽度。
    // ShapeLine already includes advances within the run. Only offset it by the preceding runs.
    const float runStart = cursor;
    for (const auto& glyph : shaped) {
        // HarfBuzz 以 UTF-8 字节给出簇起点，取不大于该字节的最后一个码元起点。
        // HarfBuzz reports cluster starts as UTF-8 byte offsets; take the last codepoint starting at or before it.
        std::uint32_t position = stops.empty() ? 0u : stops.front().position;
        for (const auto& stop : stops) {
            if (stop.bytes > glyph.cluster) break;
            position = stop.position;
        }
        out.push_back({fontIndex, glyph.index, position, runStart + glyph.x, glyph.y, glyph.advance});
        cursor += glyph.advance;
    }
    return true;
}

} // namespace

void FontStack::Clear() {
    fonts_.clear();
    ++revision_;
}

bool FontStack::Add(std::shared_ptr<NativeFont> font) {
    if (!font) return false;
    for (const auto& existing : fonts_) {
        if (existing == font) return false;
    }
    fonts_.push_back(std::move(font));
    ++revision_;
    return true;
}

bool FontStack::Resolve(std::uint32_t codepoint, unsigned& fontIndex, std::uint32_t& glyphIndex) const {
    for (std::size_t i = 0; i < fonts_.size(); ++i) {
        const auto glyph = fonts_[i]->GlyphIndex(codepoint);
        if (!glyph) continue;
        fontIndex = static_cast<unsigned>(i);
        glyphIndex = glyph;
        return true;
    }
    return false;
}

void TextLayout::Clear() {
    lines_.clear();
    metrics_ = {};
    maxWidth_ = 0.0f;
    size_ = 0.0f;
}

bool TextLayout::Build(const FontStack& fonts, std::wstring_view text, const TextStyle& style,
                       float maxWidth, float maxHeight) {
    Clear();
    if (!std::isfinite(style.size) || style.size < 1.0f || style.size > 512.0f) return false;
    maxWidth_ = (std::isfinite(maxWidth) && maxWidth > 0.0f) ? maxWidth : 0.0f;
    size_ = style.size;
    const bool boundedHeight = std::isfinite(maxHeight) && maxHeight > 0.0f;
    // 空文本与 DirectWrite 一致：没有行，度量全为零，调用方据此跳过绘制。
    // Empty text matches DirectWrite: no lines and zero metrics, so callers skip drawing.
    if (text.empty()) return true;

    FaceMetrics face{};
    if (NativeFont* primary = fonts.Font(0)) {
        if (!primary->Metrics(style.size, face)) face = {};
    }
    if (face.ascent <= 0.0f) {
        face.ascent = style.size * 0.8f;
        face.descent = style.size * 0.2f;
        face.lineHeight = style.size * 1.2f;
    }
    const float lineHeight = style.lineHeight > 0.0f ? style.lineHeight : face.lineHeight;
    const float baseline = style.baseline > 0.0f
        ? style.baseline
        : face.ascent + (lineHeight - (face.ascent + face.descent)) * 0.5f;

    // 段落切分：\r\n、\n、\r 均产生新行，换行符计入行长度。
    // Paragraph splitting: \r\n, \n and \r each start a new line and count towards the line length.
    std::size_t cursor = 0;
    float top = 0.0f;
    float widest = 0.0f;
    // 仅统计文本自身推进宽度（含尾随空白），不含对齐偏移 line.x；
    // 与 DirectWrite 的 widthIncludingTrailingWhitespace 口径一致。
    // Text advance width only (trailing whitespace included), excluding the alignment offset line.x;
    // matches DirectWrite's widthIncludingTrailingWhitespace semantics.
    float widestText = 0.0f;
    while (cursor <= text.size()) {
        std::size_t end = cursor;
        while (end < text.size() && text[end] != L'\n' && text[end] != L'\r') ++end;
        std::uint32_t newline = 0;
        if (end < text.size())
            newline = (text[end] == L'\r' && end + 1 < text.size() && text[end + 1] == L'\n') ? 2u : 1u;

        const auto codepoints = Decode(text, cursor, end);
        // 以 UTF-16 偏移索引段落内字符，供断行判定与尾随空白统计使用。代理对占两个码元却只占一个
        // 向量元素，因此必须按 Codepoint::offset 二分查找，不能用位置差直接当下标。
        // Index the paragraph's characters by UTF-16 offset for break decisions and trailing whitespace counts. A
        // surrogate pair spans two code units but occupies one vector element, so the lookup must binary-search
        // Codepoint::offset rather than using the position delta as an index.
        const auto findCodepoint = [&](std::uint32_t position) {
            return std::lower_bound(codepoints.begin(), codepoints.end(), position,
                [](const Codepoint& cp, std::uint32_t value) { return cp.offset < value; });
        };
        auto charAt = [&](std::uint32_t position) -> std::uint32_t {
            if (position < cursor || position >= end) return 0xFFFFFFFFu;
            const auto it = findCodepoint(position);
            return it != codepoints.end() && it->offset == position ? it->value : 0xFFFFFFFFu;
        };
        // 码元数查询：行长度按 UTF-16 码元计算，代理对计 2 而不是 1。
        // Unit-count query: line lengths count UTF-16 code units, so a surrogate pair counts 2 rather than 1.
        auto unitsAt = [&](std::uint32_t position) -> std::uint32_t {
            const auto it = findCodepoint(position);
            return it != codepoints.end() && it->offset == position ? it->units : 1u;
        };

        std::vector<GlyphPlacement> glyphs;
        float advance = 0.0f;
        for (std::size_t i = 0; i < codepoints.size();) {
            unsigned fontIndex = 0;
            std::uint32_t glyphIndex = 0;
            if (!fonts.Resolve(codepoints[i].value, fontIndex, glyphIndex)) {
                // 无字体提供该字符：跳过，保持后续字符位置。
                // No font provides the character: skip it and keep the following characters in place.
                ++i;
                continue;
            }
            std::size_t run = i + 1;
            while (run < codepoints.size()) {
                unsigned nextFont = 0;
                std::uint32_t nextGlyph = 0;
                if (!fonts.Resolve(codepoints[run].value, nextFont, nextGlyph) || nextFont != fontIndex) break;
                ++run;
            }
            if (!ShapeRun(fonts.Font(fontIndex), codepoints, i, run, fontIndex, style.size, glyphs, advance)) {
                // 整形失败（字体/OOM/HarfBuzz 失败）不是「空白排版」：清空已排结果并返回失败，
                // 否则调用方会把失败误判成一次成功的空排版。
                // A shaping failure (font/OOM/HarfBuzz) is not a "blank layout": clear what was laid out and return
                // failure, or callers would mistake the failure for a successful empty layout.
                Clear();
                return false;
            }
            i = run;
        }

        // 只在上一个字符是空白、相邻字符为东亚宽字或前一个字符是连字符时断行。
        // Break only after whitespace, around East Asian wide glyphs, or after a hyphen.
        const auto legalBreak = [&](std::size_t index) {
            if (index == 0) return true;
            if (style.wrap == TextWrap::EmergencyBreak) return true;
            if (index >= glyphs.size()) return true;
            const auto previous = charAt(glyphs[index - 1].position);
            const auto current = charAt(glyphs[index].position);
            if (previous == 0xFFFFFFFFu || current == 0xFFFFFFFFu) return true;
            return Space(previous) || Cjk(previous) || Cjk(current) || previous == U'-';
        };

        std::size_t lineStart = 0;
        do {
            std::size_t lineEnd = glyphs.size();
            if (maxWidth_ > 0.0f && style.wrap != TextWrap::None && glyphs.size() > 1) {
                const float origin = glyphs[lineStart].x;
                std::size_t limit = lineStart + 1;
                while (limit < glyphs.size() &&
                       glyphs[limit].x + glyphs[limit].advance - origin <= maxWidth_) ++limit;
                if (limit < glyphs.size()) {
                    lineEnd = limit;
                    for (std::size_t i = limit; i > lineStart; --i) {
                        if (legalBreak(i)) { lineEnd = i; break; }
                    }
                    lineEnd = (std::max)(lineStart + 1, lineEnd);
                }
            }

            LayoutLine line;
            line.top = top;
            line.height = lineHeight;
            line.baseline = baseline;
            line.start = glyphs.empty() ? static_cast<std::uint32_t>(cursor) : glyphs[lineStart].position;
            if (!glyphs.empty()) {
                const float origin = glyphs[lineStart].x;
                for (std::size_t i = lineStart; i < lineEnd; ++i) {
                    auto glyph = glyphs[i];
                    glyph.x -= origin;
                    line.clusters.push_back({glyph.position, glyph.x});
                    line.glyphs.push_back(glyph);
                }
                const auto& last = line.glyphs.back();
                line.width = last.x + last.advance;
            }
            if (lineEnd >= glyphs.size()) {
                // 行长度包含换行符，与 DirectWrite 的行度量口径一致。
                // The line length counts the newline characters, matching DirectWrite's line metrics.
                line.length = static_cast<std::uint32_t>(end - cursor) + newline;
                line.newline = newline;
                for (std::size_t i = line.clusters.size(); i > 0; --i) {
                    if (!Space(charAt(line.clusters[i - 1].position))) break;
                    ++line.trailing;
                }
            } else {
                std::uint32_t last = line.start;
                for (const auto& cluster : line.clusters)
                    last = (std::max)(last, cluster.position + unitsAt(cluster.position));
                line.length = last - line.start;
            }
            line.x = maxWidth_ > 0.0f
                ? (std::max)(0.0f, (maxWidth_ - line.width) * (style.align == TextAlign::Center ? 0.5f
                    : style.align == TextAlign::Trailing ? 1.0f : 0.0f))
                : 0.0f;
            widest = (std::max)(widest, line.x + line.width);
            widestText = (std::max)(widestText, line.width);
            lines_.push_back(std::move(line));
            top += lineHeight;
            lineStart = lineEnd;
            if (glyphs.empty() || lineStart >= glyphs.size()) break;
            if (boundedHeight && top >= maxHeight) break;
        } while (true);

        if (end >= text.size()) break;
        cursor = end + newline;
        if (cursor > text.size()) break;
        if (boundedHeight && top >= maxHeight) break;
    }

    float left = 0.0f;
    if (!lines_.empty()) {
        left = lines_.front().x;
        for (const auto& line : lines_) left = (std::min)(left, line.x);
    }

    // 整块垂直对齐：超出可用高度时按 Near 处理，避免内容被推出可视区。
    // Vertical block alignment; content past the available height stays Near so it is never pushed out of view.
    const float blockHeight = top;
    if (boundedHeight && blockHeight < maxHeight && style.paragraph != ParagraphAlign::Near) {
        const float shift = (maxHeight - blockHeight) *
            (style.paragraph == ParagraphAlign::Center ? 0.5f : 1.0f);
        for (auto& line : lines_) line.top += shift;
        metrics_.top = shift;
    } else {
        metrics_.top = 0.0f;
    }

    metrics_.left = left;
    metrics_.width = widest - left;
    metrics_.height = blockHeight;
    metrics_.widthIncludingTrailingWhitespace = widestText;
    metrics_.layoutWidth = maxWidth_ > 0.0f ? maxWidth_ : widest;
    metrics_.layoutHeight = boundedHeight ? maxHeight : blockHeight;
    metrics_.lineCount = static_cast<std::uint32_t>(lines_.size());
    return true;
}

bool TextLayout::LineMetrics(std::size_t index, LayoutLineMetrics& out) const {
    if (index >= lines_.size()) return false;
    const auto& line = lines_[index];
    out.length = line.length;
    out.trailing = line.trailing;
    out.newline = line.newline;
    out.height = line.height;
    out.baseline = line.baseline;
    return true;
}

bool TextLayout::HitTestPoint(float x, float y, TextHit& out) const {
    out = {};
    if (lines_.empty()) return false;
    std::size_t index = lines_.size() - 1;
    for (std::size_t i = 0; i < lines_.size(); ++i) {
        if (y < lines_[i].top + lines_[i].height) { index = i; break; }
    }
    const auto& line = lines_[index];
    out.inside = y >= line.top && y < line.top + line.height;
    if (line.clusters.empty()) {
        // 空白行没有字形，点击仍应定位到该行的起点。
        // A blank line has no glyphs, but a click still resolves to its start.
        out.position = line.start;
        return true;
    }
    const float local = x - line.x;
    std::size_t nearest = 0;
    float distance = std::fabs(local - (line.clusters.front().x + line.glyphs.front().advance * 0.5f));
    for (std::size_t i = 1; i < line.glyphs.size(); ++i) {
        const float middle = line.clusters[i].x + line.glyphs[i].advance * 0.5f;
        const float current = std::fabs(local - middle);
        if (current <= distance) {
            distance = current;
            nearest = i;
        }
    }
    const auto& cluster = line.clusters[nearest];
    const auto& glyph = line.glyphs[nearest];
    out.position = cluster.position;
    out.trailing = local >= cluster.x + glyph.advance * 0.5f;
    out.length = nearest + 1 < line.clusters.size()
        ? (std::max)(1u, line.clusters[nearest + 1].position - cluster.position)
        : 1u;
    return true;
}

bool TextLayout::HitTestRange(std::uint32_t start, std::uint32_t length, std::vector<Rect>& out) const {
    out.clear();
    if (lines_.empty()) return false;
    // 端点用 64 位计算：32 位无符号加法会回绕，让本应拒绝或覆盖多行的查询被错误跳过或匹配到错误行。
    // Endpoints are computed in 64-bit: 32-bit unsigned addition wraps, which would make queries that should be
    // refused or span multiple lines get skipped or matched against the wrong line.
    const std::uint64_t end = std::uint64_t(start) + length;
    std::uint64_t textEnd = 0;
    for (const auto& line : lines_) textEnd = (std::max)(textEnd, std::uint64_t(line.start) + line.length);
    // 查询起点已经超出源文本总长：没有可命中的行。
    // A query starting past the total source text length cannot hit any line.
    if (std::uint64_t(start) >= textEnd) return false;
    for (const auto& line : lines_) {
        const std::uint64_t lineEnd = std::uint64_t(line.start) + line.length;
        if (lineEnd < start || std::uint64_t(line.start) > end) continue;
        bool any = false;
        float left = 0.0f, right = 0.0f;
        for (std::size_t i = 0; i < line.glyphs.size(); ++i) {
            const auto position = line.clusters[i].position;
            if (std::uint64_t(position) < start || std::uint64_t(position) >= end) continue;
            const float glyphLeft = line.x + line.clusters[i].x;
            const float glyphRight = glyphLeft + line.glyphs[i].advance;
            if (!any) {
                left = glyphLeft;
                right = glyphRight;
                any = true;
            } else {
                left = (std::min)(left, glyphLeft);
                right = (std::max)(right, glyphRight);
            }
        }
        if (!any) continue;
        out.push_back({left, line.top, right, line.top + line.height});
    }
    return !out.empty();
}

} // namespace cmm::rendering
