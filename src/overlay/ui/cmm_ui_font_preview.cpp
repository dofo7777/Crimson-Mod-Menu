#include "cmm_ui_font_preview.h"
#include "cmm_ui_theme.h"
#include "../cmm_font_loader.h"
#include "../../core/cmm_log.h"
#include <dwrite_3.h>
#include <wincodec.h>
#include <cmath>
#include <stdexcept>

namespace cmm::ui {
namespace {
using Microsoft::WRL::ComPtr;
using PreviewRenderer = FontPreviewPixels (*)(const FontPreviewRequest&);
#ifdef CMM_UNIT_TESTS
std::atomic<PreviewRenderer> g_renderer{nullptr};
#endif

void Check(HRESULT hr) {
    if (FAILED(hr)) throw std::runtime_error("Font preview resource unavailable");
}

struct PrivateFontLoader {
    ComPtr<IDWriteFactory5> factory;
    ComPtr<IDWriteInMemoryFontFileLoader> loader;
    bool registered = false;
    ~PrivateFontLoader() { if (registered) factory->UnregisterFontFileLoader(loader.Get()); }
};

FontPreviewPixels RasterizeFontPreview(const FontPreviewRequest& request) {
    // 字节和字体工厂都归本任务所有，任务结束后只把普通像素交给渲染线程。
    // Font bytes and factories belong to this task; only plain pixels reach the render thread afterward.
    std::vector<std::uint8_t> gameBytes;
    auto family = request.family;
    if (family == L"Game" || family == L"Auto") {
        const bool useGame = family == L"Game" || request.allowGameFont;
        if (!useGame || !FontLoader::Instance().CopyGameFontBytes(family, gameBytes))
            family = FontLoader::Instance().GetFallbackFontFamily(request.language);
    }
    ComPtr<IDWriteFactory> dwrite;
    Check(DWriteCreateFactory(DWRITE_FACTORY_TYPE_ISOLATED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(dwrite.GetAddressOf())));
    PrivateFontLoader privateFont;
    ComPtr<IDWriteFontCollection1> collection;
    if (!gameBytes.empty()) {
        Check(dwrite.As(&privateFont.factory));
        Check(privateFont.factory->CreateInMemoryFontFileLoader(&privateFont.loader));
        Check(privateFont.factory->RegisterFontFileLoader(privateFont.loader.Get()));
        privateFont.registered = true;
        ComPtr<IDWriteFontFile> file;
        Check(privateFont.loader->CreateInMemoryFontFileReference(dwrite.Get(), gameBytes.data(),
            static_cast<UINT32>(gameBytes.size()), nullptr, &file));
        ComPtr<IDWriteFontSetBuilder1> builder;
        Check(privateFont.factory->CreateFontSetBuilder(&builder));
        Check(builder->AddFontFile(file.Get()));
        ComPtr<IDWriteFontSet> set;
        Check(builder->CreateFontSet(&set));
        Check(privateFont.factory->CreateFontCollectionFromFontSet(set.Get(), &collection));
    }
    ComPtr<IDWriteTextFormat> format;
    // [GameCSS] cdcommon_font.css:10 .font-text-main：沿用原有预览的 24px 正文及默认换行。
    // [GameCSS] cdcommon_font.css:10 .font-text-main: retain the preview's 24px body text and default wrapping.
    Check(dwrite->CreateTextFormat(family.c_str(), collection.Get(), DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 24.0f, L"", &format));

    // [GameCSS] cdcommon_font.css:10 text-shadow:2px 2px 1px；四像素逻辑留边容纳阴影和抗锯齿。
    // [GameCSS] cdcommon_font.css:10 text-shadow:2px 2px 1px; four logical pixels of padding contain the shadow and antialiasing.
    const float padX = std::ceil(4.0f * request.scaleX), padY = std::ceil(4.0f * request.scaleY);
    const float pixelWidth = std::ceil(request.width * request.scaleX) + 2 * padX + 1;
    const float pixelHeight = std::ceil(request.height * request.scaleY) + 2 * padY + 1;
    if (!std::isfinite(pixelWidth) || !std::isfinite(pixelHeight) || pixelWidth < 1 || pixelHeight < 1 ||
        pixelWidth > 8192 || pixelHeight > 8192 || pixelWidth * pixelHeight > 8 * 1024 * 1024)
        throw std::runtime_error("Font preview exceeds bitmap limits");
    FontPreviewPixels result;
    result.width = static_cast<UINT>(pixelWidth);
    result.height = static_cast<UINT>(pixelHeight);
    result.offsetX = -(padX + request.phaseX) / request.scaleX;
    result.offsetY = -(padY + request.phaseY) / request.scaleY;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> bitmap;
    ComPtr<ID2D1Factory> d2d;
    ComPtr<ID2D1RenderTarget> target;
    Check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)));
    Check(wic->CreateBitmap(result.width, result.height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap));
    Check(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf()));
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    Check(d2d->CreateWicBitmapRenderTarget(bitmap.Get(), props, &target));
    // [GameCSS] gamecommon.css:78 .reference-size：按实际视口缩放及子像素相位生成预览，上传后无需二次缩放。
    // [GameCSS] gamecommon.css:78 .reference-size: rasterize at the viewport scale and subpixel phase without rescaling after upload.
    target->SetTransform(D2D1::Matrix3x2F::Scale(request.scaleX, request.scaleY) *
        D2D1::Matrix3x2F::Translation(padX + request.phaseX, padY + request.phaseY));
    target->BeginDraw();
    target->Clear(D2D1::ColorF(0, 0, 0, 0));
    const bool drawn = UiTheme::DrawIsolatedPreviewText(target.Get(), dwrite.Get(), format.Get(), request.sample,
        D2D1::RectF(0, 0, request.width, request.height));
    Check(target->EndDraw());
    if (!drawn) throw std::runtime_error("Font preview drawing failed");
    result.pixels.resize(static_cast<size_t>(result.width) * result.height * 4);
    Check(bitmap->CopyPixels(nullptr, result.width * 4, static_cast<UINT>(result.pixels.size()), result.pixels.data()));
    return result;
}
}

void DrawFontPreview(FontPreviewState& state, ID2D1RenderTarget* dc,
                     FontPreviewRequest request, const D2D1_RECT_F& bounds, bool frozen) {
    if (!dc || request.width <= 0 || request.height <= 0) return;
    D2D1_MATRIX_3X2_F transform{};
    dc->GetTransform(&transform);
    float dpiX = 96, dpiY = 96;
    dc->GetDpi(&dpiX, &dpiY);
    request.scaleX = transform._11 * dpiX / 96;
    request.scaleY = transform._22 * dpiY / 96;
    if (!std::isfinite(request.scaleX) || !std::isfinite(request.scaleY) || request.scaleX <= 0 || request.scaleY <= 0) return;
    const float originX = (bounds.left * transform._11 + transform._31) * dpiX / 96;
    const float originY = (bounds.top * transform._22 + transform._32) * dpiY / 96;
    request.phaseX = originX - std::floor(originX);
    request.phaseY = originY - std::floor(originY);
    if (!frozen && request != state.request) { state = {}; state.request = request; }
    if (!frozen && !state.task) {
        PreviewRenderer render = &RasterizeFontPreview;
#ifdef CMM_UNIT_TESTS
        if (const auto substitute = g_renderer.load(std::memory_order_acquire)) render = substitute;
#endif
        state.task = SubmitBackgroundTask<FontPreviewPixels>(BackgroundLane::FontPreview, BackgroundApartment::Mta,
            [request, render] {
                try { return render(request); }
                catch (...) { LogWarn("Font preview could not be prepared"); throw; }
            });
    }
    if (state.target != dc) { state.target = dc; state.bitmap.Reset(); state.uploadAttempted = false; }
    const auto* pixels = state.task ? state.task->Get() : nullptr;
    if (pixels && !state.uploadAttempted) {
        state.uploadAttempted = true;
        const auto props = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        dc->CreateBitmap(D2D1::SizeU(pixels->width, pixels->height), pixels->pixels.data(), pixels->width * 4, props, &state.bitmap);
    }
    if (state.bitmap && pixels) {
        // [GameCSS] settingsview.css:35 .setting-desc-wrap：在原详情区域绘制已完成预览，保留阴影留边及模态层透明度。
        // [GameCSS] settingsview.css:35 .setting-desc-wrap: draw completed previews in the existing details region, preserving shadow padding and modal layer opacity.
        const float left = bounds.left + pixels->offsetX, top = bounds.top + pixels->offsetY;
        dc->DrawBitmap(state.bitmap.Get(), D2D1::RectF(left, top, left + pixels->width / state.request.scaleX,
            top + pixels->height / state.request.scaleY), 1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    }
}

#ifdef CMM_UNIT_TESTS
void SetFontPreviewRendererForTests(PreviewRenderer render) { g_renderer.store(render, std::memory_order_release); }
#endif
}
