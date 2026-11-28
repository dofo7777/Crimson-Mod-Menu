#include "overlay/ui/cmm_ui_theme.h"
#include "overlay/ui/cmm_ui_model.h"
#include "overlay/ui/cmm_ui_text_shadow.h"
#include "overlay/cmm_overlay_assets.h"

#include <wincodec.h>
#include <wrl/client.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <vector>

// 在真实 D2D 目标上比较滚动文字的缓存冷暖像素，并可重复测量提交及软件绘制耗时。
// Compare cold and warm scrolling-text pixels on a real D2D target and optionally measure submission plus software drawing time.
int TestScrollingTextRendering() {
    using namespace cmm::ui;
    using Microsoft::WRL::ComPtr;
#define RENDER_CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "Render performance check failed at %d: %s\n", __LINE__, #condition); return 1; } } while (false)
    RENDER_CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
    struct ComScope { ~ComScope() { CoUninitialize(); } } comScope;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> bitmap;
    ComPtr<ID2D1Factory> factory;
    ComPtr<ID2D1RenderTarget> target;
    ComPtr<IDWriteFactory> dwrite;
    RENDER_CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))));
    RENDER_CHECK(SUCCEEDED(wic->CreateBitmap(640, 320, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)));
    RENDER_CHECK(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())));
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    RENDER_CHECK(SUCCEEDED(factory->CreateWicBitmapRenderTarget(bitmap.Get(), props, &target)));
    RENDER_CHECK(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))));
    UiTheme theme;
    theme.EnsureResources(target.Get(), dwrite.Get(), GetModuleHandleW(nullptr), "eng");
    const bool benchmark = std::getenv("CMM_BENCH_RENDER") != nullptr;
    const auto hash = [](const auto& bytes, std::uint64_t value = 1469598103934665603ull) {
        for (const auto byte : bytes) { value ^= byte; value *= 1099511628211ull; }
        return value;
    };
    std::vector<BYTE> pixels(640 * 320 * 4), first;
    for (const float scale : {1.0f, 1200.0f / 1080.0f, 1.5f}) {
        double milliseconds = 0;
        std::uint64_t pixelHash = 1469598103934665603ull;
        const int frames = benchmark ? 120 : 12;
        for (int frame = 0; frame < frames; ++frame) {
            const auto start = std::chrono::steady_clock::now();
            target->BeginDraw();
            target->Clear(D2D1::ColorF(0, 0, 0, 0));
            target->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale));
            for (int row = 0; row < 6; ++row) {
                // [GameCSS] cdcommon_font.css:6-45：只改变位置与文字内容，始终使用同一原生字体阴影和描边路径。
                // [GameCSS] cdcommon_font.css:6-45: vary position and content while keeping the same native shadow and stroke paths.
                const float y = 12.0f + row * 32.0f - (frame % 12) * 1.25f;
                const auto text = L"Scrolling setting " + std::to_wstring(row) + L"  Minimum & Maximum";
                const auto bounds = D2D1::RectF(12, y, 410, y + 28);
                if (row % 2) theme.DrawTextStroked(target.Get(), text, theme.FormatSmall(), bounds, theme.White(), false);
                else theme.DrawTextShadowed(target.Get(), text, theme.FormatSmall(), bounds, theme.White());
            }
            RENDER_CHECK(SUCCEEDED(target->EndDraw()));
            milliseconds += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            RENDER_CHECK(SUCCEEDED(bitmap->CopyPixels(nullptr, 640 * 4, static_cast<UINT>(pixels.size()), pixels.data())));
            pixelHash = hash(pixels, pixelHash);
            if (frame == 0) first = pixels;
            if (frame > 0 && frame % 12 == 0) RENDER_CHECK(pixels == first);
        }
        if (benchmark) std::printf("[BENCH] scrolling text scale=%.6f frames=%d draw_ms=%.3f hash=%016llx\n",
            scale, frames, milliseconds, static_cast<unsigned long long>(pixelHash));
    }
    if (benchmark) {
        std::vector<std::uint8_t> source(1024 * 64), filtered;
        for (size_t i = 0; i < source.size(); ++i) source[i] = static_cast<std::uint8_t>((i * 37 + i / 7) % 256);
        const auto start = std::chrono::steady_clock::now();
        for (int iteration = 0; iteration < 120; ++iteration)
            RENDER_CHECK(FilterGameTextShadowCoverage(source, 1024, 64, 1.111111f, 1.5f, filtered));
        const double milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        std::printf("[BENCH] shadow kernel iterations=120 filter_ms=%.3f hash=%016llx\n", milliseconds,
            static_cast<unsigned long long>(hash(filtered)));
    }
    {
        UiModel model;
        for (int item = 0; item < 128; ++item) {
            model.expandedColors.insert("Performance.Color.Setting." + std::to_string(item));
            model.expandedMultiSelects.insert("Performance.Multi.Setting." + std::to_string(item));
            model.toggledSections.insert("Performance.Section.Group." + std::to_string(item));
        }
        model.Rebuild("eng");
        const auto key = model.lastBuild;
        const auto start = std::chrono::steady_clock::now();
        for (int frame = 0; frame < (benchmark ? 5000 : 20); ++frame) {
            model.scrollOffset = static_cast<float>(frame);
            model.Rebuild("eng");
        }
        RENDER_CHECK(model.lastBuild == key);
        if (benchmark) std::printf("[BENCH] cached model iterations=5000 expanded=384 update_ms=%.3f\n",
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        model.expandedColors.insert("Changed.Color");
        model.Rebuild("eng");
        RENDER_CHECK(model.lastBuild != key && model.lastBuild.colors.contains("Changed.Color"));
        model.search.query = "changed";
        model.Rebuild("eng");
        RENDER_CHECK(model.lastBuild.query == "changed");
    }
    theme.Release();
    cmm::OverlayAssets::Instance().ReleaseResources();
    std::printf("[PASS] TestScrollingTextRendering\n");
    return 0;
#undef RENDER_CHECK
}
