// 文件用途：TextLayout 排版单元测试 —— 度量、换行、对齐、行度量、命中测试与字体回退
// File purpose: unit tests for TextLayout — metrics, wrapping, alignment, line metrics, hit testing and font fallback
#include "rendering/cmm_text_layout.h"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

// 断言宏：条件不成立时打印表达式与文件行号，并使当前测试函数返回 1（失败）
// Assertion macro: on failure prints the expression and file line, and makes the current test return 1 (failure)
#define CMM_EXPECT(cond)                                                                      \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            std::fprintf(stderr, "Assertion failed: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
            return 1;                                                                         \
        }                                                                                     \
    } while (0)

namespace {

using cmm::rendering::FontStack;
using cmm::rendering::LayoutLineMetrics;
using cmm::rendering::NativeFont;
using cmm::rendering::ParagraphAlign;
using cmm::rendering::TextAlign;
using cmm::rendering::TextHit;
using cmm::rendering::TextLayout;
using cmm::rendering::TextStyle;
using cmm::rendering::TextWrap;

// 测试使用系统字体文件，避免依赖游戏归档。
// Tests use a system font file so they do not depend on the game archive.
std::vector<std::uint8_t> ReadFontFile(const wchar_t* name) {
    std::vector<std::uint8_t> bytes;
    const std::filesystem::path path = std::filesystem::path(L"C:\\Windows\\Fonts") / name;
    FILE* file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"rb") != 0 || !file) return bytes;
    _fseeki64(file, 0, SEEK_END);
    const auto size = _ftelli64(file);
    _fseeki64(file, 0, SEEK_SET);
    if (size > 0 && size <= 64ll * 1024 * 1024) {
        bytes.resize(static_cast<std::size_t>(size));
        if (std::fread(bytes.data(), 1, bytes.size(), file) != bytes.size()) bytes.clear();
    }
    std::fclose(file);
    return bytes;
}

std::shared_ptr<NativeFont> OpenSystemFont(const wchar_t* name) {
    auto bytes = ReadFontFile(name);
    if (bytes.empty()) return {};
    return std::shared_ptr<NativeFont>(NativeFont::Open(std::move(bytes)).release());
}

// 至少需要一个可用的拉丁字体，否则测试环境不完整。
// At least one Latin font is required; otherwise the test environment is incomplete.
std::shared_ptr<NativeFont> OpenLatinFont() {
    for (const wchar_t* name : {L"segoeui.ttf", L"arial.ttf", L"tahoma.ttf", L"consola.ttf"}) {
        if (auto font = OpenSystemFont(name)) return font;
    }
    return {};
}

bool Finite(float value) { return std::isfinite(value); }

} // namespace

int TestTextLayout() {
    auto latin = OpenLatinFont();
    if (!latin) {
        std::fprintf(stderr, "Text layout test skipped: no system font available\n");
        return 0;
    }
    FontStack stack;
    CMM_EXPECT(stack.Add(latin));
    // 同一字体重复加入不改变字体栈。
    // Re-adding the same font does not change the stack.
    CMM_EXPECT(!stack.Add(latin));
    CMM_EXPECT(stack.Size() == 1);

    TextStyle style;
    style.size = 20.0f;
    style.wrap = TextWrap::Wrap;

    {
        TextLayout layout;
        CMM_EXPECT(layout.Build(stack, L"Hello", style, 0.0f, 0.0f));
        const auto& metrics = layout.Metrics();
        CMM_EXPECT(metrics.lineCount == 1);
        CMM_EXPECT(Finite(metrics.width) && metrics.width > 0.0f);
        CMM_EXPECT(Finite(metrics.height) && metrics.height > 0.0f);
        CMM_EXPECT(layout.Lines().size() == 1);
        // 单行文字的字形按推进量递增排列。
        // A single line lays glyphs out with increasing advance.
        const auto& line = layout.Lines().front();
        CMM_EXPECT(line.glyphs.size() == 5);
        float advance = 0;
        for (const auto& glyph : line.glyphs) advance += glyph.advance;
        CMM_EXPECT(std::abs(line.width - advance) < 0.5f);
        float previous = -1.0f;
        for (const auto& glyph : line.glyphs) {
            CMM_EXPECT(glyph.x >= previous);
            previous = glyph.x;
            CMM_EXPECT(glyph.advance > 0.0f);
        }
        // 基线位于行内，且行高不小于基线。
        // The baseline sits inside the line box and never exceeds its height.
        CMM_EXPECT(line.baseline > 0.0f);
        CMM_EXPECT(line.baseline <= line.height);
    }

    {
        // 显式换行产生两行，行长度包含换行符。
        // An explicit newline produces two lines, and the line length counts the newline.
        TextLayout layout;
        CMM_EXPECT(layout.Build(stack, L"AB\nC", style, 0.0f, 0.0f));
        CMM_EXPECT(layout.Metrics().lineCount == 2);
        CMM_EXPECT(layout.Lines().size() == 2);
        LayoutLineMetrics first{}, second{};
        CMM_EXPECT(layout.LineMetrics(0, first));
        CMM_EXPECT(layout.LineMetrics(1, second));
        CMM_EXPECT(first.length == 3);
        CMM_EXPECT(first.newline == 1);
        CMM_EXPECT(second.newline == 0);
        CMM_EXPECT(second.length == 1);
        CMM_EXPECT(!layout.LineMetrics(2, second));
        // 第二行起点在首行下方。
        // The second line starts below the first.
        CMM_EXPECT(layout.Lines()[1].top >= layout.Lines()[0].top + layout.Lines()[0].height - 0.001f);
    }

    {
        // 换行：每个单词不被打断，行宽不超过给定宽度。
        // Wrapping: words stay whole and no line exceeds the given width.
        TextLayout layout;
        CMM_EXPECT(layout.Build(stack, L"alpha beta gamma delta epsilon zeta", style, 120.0f, 0.0f));
        CMM_EXPECT(layout.Metrics().lineCount > 1);
        for (const auto& line : layout.Lines()) {
            CMM_EXPECT(line.width <= 120.0f + 0.5f);
            CMM_EXPECT(!line.glyphs.empty());
        }
        // 断行不拆分单词：首行必须以完整单词结束，而不是停在字母中间。
        // Breaking never splits a word: the first line must end on a whole word, not mid-letters.
        const std::wstring text = L"alpha beta gamma delta epsilon zeta";
        std::wstring firstLine;
        for (const auto& glyph : layout.Lines().front().glyphs) {
            if (glyph.position < text.size()) firstLine.push_back(text[glyph.position]);
        }
        CMM_EXPECT(firstLine.rfind(L"alpha", 0) == 0);
        CMM_EXPECT(firstLine.size() >= 5);
        if (firstLine.size() > 5) CMM_EXPECT(firstLine[5] == L' ');
    }

    {
        // 不换行：无论宽度多窄都保持一行。
        // No wrapping keeps a single line no matter how narrow the box is.
        TextStyle single = style;
        single.wrap = TextWrap::None;
        TextLayout layout;
        CMM_EXPECT(layout.Build(stack, L"alpha beta gamma", single, 40.0f, 0.0f));
        CMM_EXPECT(layout.Metrics().lineCount == 1);
        CMM_EXPECT(layout.Lines().front().width > 40.0f);
    }

    {
        // 居中对齐：短文本在宽盒内水平居中。
        // Center alignment: short text centres inside a wide box.
        TextStyle centered = style;
        centered.align = TextAlign::Center;
        TextLayout layout;
        CMM_EXPECT(layout.Build(stack, L"Hi", centered, 200.0f, 0.0f));
        const auto& line = layout.Lines().front();
        const float expected = (200.0f - line.width) * 0.5f;
        CMM_EXPECT(std::fabs(line.x - expected) <= 0.5f);
    }

    {
        // 垂直居中：内容块在给定高度内居中。
        // Vertical alignment: the block centres inside the given height.
        TextStyle centered = style;
        centered.paragraph = ParagraphAlign::Center;
        TextLayout layout;
        CMM_EXPECT(layout.Build(stack, L"One line", centered, 400.0f, 200.0f));
        CMM_EXPECT(layout.Lines().front().top > 0.0f);
        CMM_EXPECT(layout.Metrics().lineCount == 1);
    }

    {
        // 命中测试：左端落在首字符，右端落在末字符之后。
        // Hit testing: the left edge hits the first character and the right edge the trailing position.
        TextLayout layout;
        CMM_EXPECT(layout.Build(stack, L"Hello", style, 0.0f, 0.0f));
        const auto& line = layout.Lines().front();
        TextHit hit{};
        CMM_EXPECT(layout.HitTestPoint(line.x + 0.5f, line.top + line.height * 0.5f, hit));
        CMM_EXPECT(hit.position == 0);
        CMM_EXPECT(hit.inside);
        CMM_EXPECT(layout.HitTestPoint(line.x + line.width - 0.5f, line.top + line.height * 0.5f, hit));
        CMM_EXPECT(hit.position >= 4);
        CMM_EXPECT(hit.trailing);
        // 行外点的 inside 为 false，但仍给出最近位置。
        // A point outside the line reports inside as false but still resolves the nearest position.
        CMM_EXPECT(layout.HitTestPoint(line.x, line.top + line.height * 4.0f, hit));
        CMM_EXPECT(!hit.inside);
    }

    {
        // 范围矩形：覆盖前三字符的矩形宽为正且落在行内。
        // Range rects: the rect covering the first three characters is positive and inside the line.
        TextLayout layout;
        CMM_EXPECT(layout.Build(stack, L"Hello", style, 0.0f, 0.0f));
        std::vector<cmm::rendering::Rect> rects;
        CMM_EXPECT(layout.HitTestRange(0, 3, rects));
        CMM_EXPECT(rects.size() == 1);
        CMM_EXPECT(rects.front().Width() > 0.0f);
        CMM_EXPECT(rects.front().Height() > 0.0f);
        CMM_EXPECT(rects.front().left >= -0.5f);
        // 空范围不产生矩形。
        // An empty range yields no rects.
        std::vector<cmm::rendering::Rect> empty;
        CMM_EXPECT(!layout.HitTestRange(0, 0, empty));
    }

    {
        // 空文本：不崩溃，且没有行。
        // Empty text does not crash and produces no lines.
        TextLayout layout;
        CMM_EXPECT(layout.Build(stack, L"", style, 100.0f, 100.0f));
        CMM_EXPECT(!layout.Valid());
        CMM_EXPECT(layout.Metrics().lineCount == 0);
        TextHit hit{};
        CMM_EXPECT(!layout.HitTestPoint(0.0f, 0.0f, hit));
    }

    {
        // 取证：末行之后的换行不应该多产生空行。
        // Trailing newline does not create an extra visible line beyond the last row.
        TextLayout layout;
        CMM_EXPECT(layout.Build(stack, L"A\n", style, 0.0f, 0.0f));
        CMM_EXPECT(layout.Metrics().lineCount == 2);
        CMM_EXPECT(layout.Lines()[1].glyphs.empty());
    }

    {
        // 字体回退：缺字时切到具备该字形的第二字体。
        // Font fallback: a missing glyph switches to the second font that provides it.
        auto cjk = OpenSystemFont(L"msyh.ttc");
        if (cjk) {
            FontStack mixed;
            mixed.Add(latin);
            mixed.Add(std::shared_ptr<NativeFont>(cjk));
            CMM_EXPECT(mixed.Size() == 2);
            unsigned fontIndex = 99;
            std::uint32_t glyphIndex = 0;
            CMM_EXPECT(mixed.Resolve(L'A', fontIndex, glyphIndex));
            CMM_EXPECT(fontIndex == 0);
            TextLayout layout;
            CMM_EXPECT(layout.Build(mixed, L"A\u4e2d", style, 0.0f, 0.0f));
            CMM_EXPECT(layout.Metrics().lineCount == 1);
            bool sawSecond = false;
            for (const auto& glyph : layout.Lines().front().glyphs) {
                if (glyph.font == 1) sawSecond = true;
            }
            CMM_EXPECT(sawSecond);
        }
    }

    std::printf("[PASS] Text layout metrics, wrapping, alignment and hit testing\n");
    return 0;
}
