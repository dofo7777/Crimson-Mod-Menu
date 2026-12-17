// 文件用途：gfx 绘制目标单元测试 —— 变换、裁剪、图层不透明度、渐变、位图与文字实例的折算
// File purpose: unit tests for the gfx drawing target — transform, clip, layer opacity, gradient, bitmap and
// text folding into instances
#include "rendering/cmm_gfx.h"

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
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

using cmm::gfx::Bitmap;
using cmm::gfx::BitmapHolder;
using cmm::gfx::Brush;
using cmm::gfx::BrushHolder;
using cmm::gfx::Color;
using cmm::gfx::Ellipse;
using cmm::gfx::Matrix;
using cmm::gfx::Point;
using cmm::gfx::Rect;
using cmm::gfx::RoundedRect;
using cmm::gfx::Surface;
using cmm::gfx::TextFormat;
using cmm::gfx::TextFormatHolder;
using cmm::gfx::TextLayoutHolder;
using cmm::rendering::FontStack;
using cmm::rendering::GpuDrawBatch;
using cmm::rendering::NativeFont;

std::shared_ptr<NativeFont> OpenLatinFont() {
    for (const wchar_t* name : {L"segoeui.ttf", L"arial.ttf", L"tahoma.ttf"}) {
        const std::filesystem::path path = std::filesystem::path(L"C:\\Windows\\Fonts") / name;
        FILE* file = nullptr;
        if (_wfopen_s(&file, path.c_str(), L"rb") != 0 || !file) continue;
        _fseeki64(file, 0, SEEK_END);
        const auto size = _ftelli64(file);
        _fseeki64(file, 0, SEEK_SET);
        std::vector<std::uint8_t> bytes;
        if (size > 0 && size <= 64ll * 1024 * 1024) {
            bytes.resize(static_cast<std::size_t>(size));
            if (std::fread(bytes.data(), 1, bytes.size(), file) != bytes.size()) bytes.clear();
        }
        std::fclose(file);
        if (bytes.empty()) continue;
        if (auto* font = NativeFont::Open(std::move(bytes)).release())
            return std::shared_ptr<NativeFont>(font);
    }
    return {};
}

bool Near(float left, float right) { return std::fabs(left - right) <= 0.01f; }

BrushHolder MakeBrush(Surface& surface, float r, float g, float b, float a) {
    Brush* raw = nullptr;
    if (!surface.CreateSolidColorBrush({r, g, b, a}, &raw) || !raw) return {};
    return BrushHolder(raw);
}

} // namespace

int TestGfxSurface() {
    GpuDrawBatch batch;
    batch.Begin(nullptr);
    FontStack fonts;
    auto font = OpenLatinFont();
    if (font) fonts.Add(font);

    Surface surface;
    surface.Attach(&batch, &fonts, 1920, 1080);
    CMM_EXPECT(surface.Ready());
    CMM_EXPECT(batch.FontsBound());

    // 纯色矩形折算为一个矩形实例，颜色按 8 位打包。
    // A solid rectangle folds into one rect instance with channel values packed to 8 bits.
    auto white = MakeBrush(surface, 1.0f, 1.0f, 1.0f, 0.5f);
    CMM_EXPECT(white != nullptr);
    surface.FillRectangle({10.0f, 20.0f, 110.0f, 120.0f}, white.get());
    CMM_EXPECT(batch.Instances().size() == 1);
    {
        const auto& instance = batch.Instances().front();
        CMM_EXPECT(Near(instance.bounds[0], 10.0f) && Near(instance.bounds[1], 20.0f));
        CMM_EXPECT(Near(instance.bounds[2], 110.0f) && Near(instance.bounds[3], 120.0f));
        CMM_EXPECT(Near(instance.params[0], 0.0f));
        CMM_EXPECT(instance.color[3] > 0.49f && instance.color[3] < 0.51f);
    }

    // 变换在记录时折算：平移与缩放都进入实例坐标。
    // The transform folds at record time, so translation and scale reach the instance coordinates.
    batch.Begin(nullptr);
    surface.SetTransform(Matrix::Scale(2.0f, 2.0f) * Matrix::Translation(5.0f, 7.0f));
    surface.FillRectangle({0.0f, 0.0f, 10.0f, 10.0f}, white.get());
    CMM_EXPECT(batch.Instances().size() == 1);
    CMM_EXPECT(Near(batch.Instances().front().bounds[0], 5.0f));
    CMM_EXPECT(Near(batch.Instances().front().bounds[2], 25.0f));
    surface.SetTransform(Matrix{});

    // 嵌套裁剪取交集，弹出后恢复上一层。
    // Nested clips intersect and popping restores the outer rectangle.
    batch.Begin(nullptr);
    surface.PushAxisAlignedClip({0.0f, 0.0f, 100.0f, 100.0f});
    surface.PushAxisAlignedClip({50.0f, 50.0f, 200.0f, 200.0f});
    surface.FillRectangle({0.0f, 0.0f, 200.0f, 200.0f}, white.get());
    CMM_EXPECT(batch.Instances().size() == 1);
    CMM_EXPECT(Near(batch.Instances().front().clip[0], 50.0f));
    CMM_EXPECT(Near(batch.Instances().front().clip[2], 100.0f));
    surface.PopAxisAlignedClip();
    surface.PopAxisAlignedClip();
    // 裁剪栈清空后不再写入裁剪框。
    // With the clip stack empty the clip box is left unset.
    batch.Begin(nullptr);
    surface.FillRectangle({0.0f, 0.0f, 10.0f, 10.0f}, white.get());
    CMM_EXPECT(batch.Instances().front().clip[2] <= 0.0f);

    // 图层不透明度乘以画刷 alpha。
    // Layer opacity multiplies the brush alpha.
    batch.Begin(nullptr);
    surface.PushLayer(0.5f);
    surface.FillRectangle({0.0f, 0.0f, 10.0f, 10.0f}, white.get());
    surface.PopLayer();
    CMM_EXPECT(batch.Instances().size() == 1);
    CMM_EXPECT(batch.Instances().front().color[3] > 0.24f && batch.Instances().front().color[3] < 0.26f);

    // 渐变画刷填充产生渐变实例，不再退化为纯色。
    // A gradient brush fill yields a gradient instance instead of a solid one.
    batch.Begin(nullptr);
    Brush* gradientRaw = nullptr;
    CMM_EXPECT(surface.CreateLinearGradientBrush({0.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 1.0f},
                                                 {0.0f, 0.0f}, {0.0f, 200.0f}, &gradientRaw));
    BrushHolder gradient(gradientRaw);
    surface.FillRectangle({0.0f, 0.0f, 100.0f, 200.0f}, gradient.get());
    CMM_EXPECT(batch.Instances().size() == 1);
    CMM_EXPECT(Near(batch.Instances().front().params[0], 5.0f));
    CMM_EXPECT(Near(batch.Instances().front().params[2], 1.0f));

    // 圆角矩形半径、椭圆与线段分别落到对应图元。
    // Rounded radius, ellipse and line land on their own primitives.
    batch.Begin(nullptr);
    surface.FillRoundedRectangle({{0.0f, 0.0f, 40.0f, 20.0f}, 6.0f, 6.0f}, white.get());
    surface.FillEllipse({{50.0f, 50.0f}, 10.0f, 4.0f}, white.get());
    surface.DrawLine({0.0f, 0.0f}, {100.0f, 0.0f}, white.get(), 2.0f);
    CMM_EXPECT(batch.Instances().size() == 3);
    CMM_EXPECT(Near(batch.Instances()[0].params[2], 6.0f));
    CMM_EXPECT(Near(batch.Instances()[1].params[0], 1.0f));
    CMM_EXPECT(Near(batch.Instances()[1].bounds[2], 60.0f));
    CMM_EXPECT(Near(batch.Instances()[2].params[0], 2.0f));
    CMM_EXPECT(Near(batch.Instances()[2].params[1], 2.0f));

    // 位图：注册进常驻图集后产生纹理实例，源矩形换算为图集 UV。
    // A bitmap registers into the resident atlas and yields a textured instance with UVs from the source rect.
    {
        std::vector<std::uint8_t> pixels(size_t(4) * 4 * 4, 0x80);
        for (size_t i = 3; i < pixels.size(); i += 4) pixels[i] = 0xFF;
        Bitmap* bitmapRaw = nullptr;
        CMM_EXPECT(surface.CreateBitmapFromPixels(pixels.data(), 4, 4, 16, &bitmapRaw));
        BitmapHolder bitmap(bitmapRaw);
        batch.Begin(nullptr);
        surface.DrawBitmap(bitmap.get(), {0.0f, 0.0f, 40.0f, 40.0f});
        CMM_EXPECT(batch.UiRevision() > 0);
        CMM_EXPECT(batch.Instances().size() == 1);
        const auto& instance = batch.Instances().front();
        CMM_EXPECT(Near(instance.params[0], 6.0f));
        CMM_EXPECT(instance.texture[2] > instance.texture[0]);
        CMM_EXPECT(instance.texture[3] > instance.texture[1]);
        // 同一张位图再次绘制时不重传图集。
        // Drawing the same bitmap again does not re-upload the atlas.
        const auto revision = batch.UiRevision();
        surface.DrawBitmap(bitmap.get(), {0.0f, 0.0f, 40.0f, 40.0f});
        CMM_EXPECT(batch.UiRevision() == revision);
        CMM_EXPECT(batch.Instances().size() == 2);
    }

    // A cache miss under pressure must preserve previously emitted UVs and pixels.
    {
        auto solid = [&](unsigned width, unsigned height, std::uint8_t value) {
            std::vector<std::uint8_t> pixels(size_t(width) * height * 4, value);
            Bitmap* raw = nullptr;
            surface.CreateBitmapFromPixels(pixels.data(), width, height, width * 4, &raw);
            return BitmapHolder(raw);
        };
        auto old = solid(1900, 1600, 11);
        auto first = solid(120, 120, 22);
        auto second = solid(1024, 1024, 33);
        CMM_EXPECT(old && first && second);
        batch.Begin(nullptr);
        surface.DrawBitmap(old.get(), {0, 0, 100, 100});
        batch.Begin(nullptr);
        surface.DrawBitmap(first.get(), {0, 0, 120, 120});
        surface.DrawBitmap(second.get(), {120, 0, 220, 100});
        CMM_EXPECT(batch.Instances().size() == 2);
        const auto sample = [&](size_t index) {
            const auto& uv = batch.Instances()[index].texture;
            const auto x = size_t(uv[0] * GpuDrawBatch::UiAtlasWidth);
            const auto y = size_t(uv[1] * GpuDrawBatch::UiAtlasHeight);
            return batch.UiAtlas()[(y * GpuDrawBatch::UiAtlasWidth + x) * 4];
        };
        CMM_EXPECT(sample(0) == 22 && sample(1) == 33);
    }

    // 文字：排版后逐字形写入批次，裁剪框来自当前裁剪栈。
    // Text lays out and emits glyph instances clipped by the active clip stack.
    if (font) {
        TextFormatHolder format = cmm::gfx::CreateTextFormat();
        CMM_EXPECT(format != nullptr);
        format->SetFontSize(20.0f);
        format->SetWordWrapping(cmm::rendering::TextWrap::None);
        batch.Begin(nullptr);
        surface.PushAxisAlignedClip({0.0f, 0.0f, 400.0f, 100.0f});
        surface.DrawText(L"Hello", format.get(), {10.0f, 10.0f, 300.0f, 60.0f}, white.get());
        surface.PopAxisAlignedClip();
        CMM_EXPECT(!batch.Instances().empty());
        for (const auto& instance : batch.Instances()) CMM_EXPECT(Near(instance.params[0], 4.0f));
        CMM_EXPECT(Near(batch.Instances().front().clip[2], 400.0f));

        // 缩放变换下字形按设备像素栅格化，字形包围框随之放大。
        // Under a scale transform glyphs rasterize in device pixels, so the glyph boxes grow too.
        batch.Begin(nullptr);
        surface.DrawText(L"Hello", format.get(), {10.0f, 10.0f, 300.0f, 60.0f}, white.get());
        const float plainWidth = batch.Instances().back().bounds[2];
        batch.Begin(nullptr);
        surface.SetTransform(Matrix::Scale(2.0f, 2.0f));
        surface.DrawText(L"Hello", format.get(), {10.0f, 10.0f, 300.0f, 60.0f}, white.get());
        surface.SetTransform(Matrix{});
        CMM_EXPECT(batch.Instances().back().bounds[2] > plainWidth * 1.5f);
    }

    surface.Detach();
    CMM_EXPECT(!surface.Ready());
    std::printf("[PASS] Gfx surface transform, clip, layer, gradient, bitmap and text folding\n");
    return 0;
}
