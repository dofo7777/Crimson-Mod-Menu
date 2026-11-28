#include "overlay/cmm_overlay_assets.h"
#include "overlay/ui/cmm_ui_texture.h"
#include "resources/cmm_resource_ids.h"

#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>

// [GameHTML] settingsview.html:66-69,318-321；[GameCSS] templatecommon.css:1535：验证生产三层材质，不另写一套合成器。
// [GameHTML] settingsview.html:66-69,318-321; [GameCSS] templatecommon.css:1535: test the three production materials without another compositor implementation.
int TestNativeRowMaterial() {
    using namespace cmm;
    using Microsoft::WRL::ComPtr;
    using Surface = OverlayAssets::NativeGlow;
#define ROW_CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "Row material check failed at %d: %s\n", __LINE__, #condition); return 1; } } while (false)

    ROW_CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
    struct ComScope { ~ComScope() { CoUninitialize(); } } comScope;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<ID2D1Factory> factory;
    ComPtr<IWICBitmap> bitmap;
    ComPtr<ID2D1RenderTarget> target;
    ROW_CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))));
    ROW_CHECK(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())));
    auto& assets = OverlayAssets::Instance();
    struct AssetScope { OverlayAssets& assets; ~AssetScope() { assets.ReleaseResources(); } } assetScope{assets};

    // [GameTexture] cd_itemslot_00.xml:2、cd_common_pattern_00.xml:17：直接读内嵌原图裁片作为颜色与轮廓参考。
    // [GameTexture] cd_itemslot_00.xml:2, cd_common_pattern_00.xml:17: read original embedded atlas crops as color and contour references.
    ui::UiTexturePixels ink, diagonal;
    ROW_CHECK(ui::ReadUiTextureCrop(wic.Get(), GetModuleHandleW(nullptr), IDR_TEX_ITEMSLOT_00, {1,162,1000,102}, ink));
    ROW_CHECK(ui::ReadUiTextureCrop(wic.Get(), GetModuleHandleW(nullptr), IDR_TEX_PATTERN_00, {818,379,60,60}, diagonal));
    ROW_CHECK(ink.width == 1000 && ink.height == 102 && diagonal.width == 60 && diagonal.height == 60);

    constexpr UINT width = 1000;
    const std::array<Surface,3> kinds{Surface::RowBase, Surface::RowDiagonal, Surface::RowFocus};
    // [GameHTML] settingsview.html:66,69；[GameCSS] templatecommon.css:1535：BGRA 顺序的真实 multiply 颜色。
    // [GameHTML] settingsview.html:66,69; [GameCSS] templatecommon.css:1535: actual multiply colors in BGRA channel order.
    const std::array<std::array<double,3>,3> tints{{{35,36,37}, {54,59,63}, {166,214,238}}};
    for (const UINT height : {53u, 102u}) {
        assets.ReleaseResources();
        target.Reset();
        bitmap.Reset();
        ROW_CHECK(SUCCEEDED(wic->CreateBitmap(width, height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)));
        const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        ROW_CHECK(SUCCEEDED(factory->CreateWicBitmapRenderTarget(bitmap.Get(), props, &target)));
        ROW_CHECK(assets.LoadResources(target.Get(), GetModuleHandleW(nullptr)));
        const auto initialBuilds = assets.NativeSurfaceBuildCount();
        std::vector<BYTE> pixels(std::size_t(width)*height*4);
        const auto render = [&](Surface kind, float opacity, int dx, int dy) {
            target->BeginDraw();
            target->Clear(D2D1::ColorF(0,0,0,0));
            assets.DrawNativeGlow(target.Get(), kind,
                {float(dx),float(dy),float(dx)+width,float(dy)+height}, opacity);
            return SUCCEEDED(target->EndDraw()) &&
                SUCCEEDED(bitmap->CopyPixels(nullptr,width*4,UINT(pixels.size()),pixels.data()));
        };
        for (std::size_t layer = 0; layer < kinds.size(); ++layer) {
            ROW_CHECK(render(kinds[layer],1,0,0));
            const auto baseline = pixels;
            const auto built = assets.NativeSurfaceBuildCount();
            ROW_CHECK(built == initialBuilds+layer+1);

            // [GameHTML] settingsview.html:66,69：矩形内部必须有墨纹透明轮廓，102px 高时可与源像素直接对应。
            // [GameHTML] settingsview.html:66,69: ink leaves transparent contours inside the rectangle, with direct source-pixel correspondence at 102px height.
            unsigned transparent = 0, visible = 0, sourceHoles = 0, sourceInteriorHoles = 0, sourceSolid = 0, colorSignal = 0;
            double sourceColorError = 0, flatTintError = 0;
            for (UINT y = 0; y < height; ++y) for (UINT x = 0; x < width; ++x) {
                const std::size_t p = (std::size_t(y)*width+x)*4;
                const int alpha = pixels[p+3];
                if (alpha == 0) {
                    if (x > 0 && x+1 < width) ++transparent;
                    ROW_CHECK(pixels[p] == 0 && pixels[p+1] == 0 && pixels[p+2] == 0);
                }
                if (alpha >= 20) ++visible;
                for (unsigned c = 0; c < 3; ++c) ROW_CHECK(pixels[p+c] <= alpha);

                // 53px 缩放会混合相邻源行，单像素孔不一定保留；只验证采样足迹全透明或全不透明的不变量。
                // Scaling to 53px mixes adjacent source rows and can fill single-pixel holes; assert only fully transparent or opaque sampling footprints.
                const double sourceY = (double(y)+.5)*ink.height/height-.5;
                const UINT lowY = UINT(std::clamp(int(std::floor(sourceY)),0,int(ink.height)-1));
                const UINT highY = UINT(std::clamp(int(std::ceil(sourceY)),0,int(ink.height)-1));
                const BYTE lowAlpha = ink.bgra[(std::size_t(lowY)*width+x)*4+3];
                const BYTE highAlpha = ink.bgra[(std::size_t(highY)*width+x)*4+3];
                if (lowAlpha == 0 && highAlpha == 0) {
                    ++sourceHoles;
                    if (x > 0 && x+1 < width) ++sourceInteriorHoles;
                    ROW_CHECK(alpha == 0);
                }
                if (lowAlpha == 255 && highAlpha == 255) { ++sourceSolid; ROW_CHECK(alpha >= 24); }
                if (height != ink.height) continue;
                if (alpha < 30) continue;
                const auto& source = layer == 1 ? diagonal : ink;
                const std::size_t q = layer == 1 ? (std::size_t(y%60)*60+x%60)*4 : p;
                double signal = 0;
                for (unsigned c = 0; c < 3; ++c) {
                    const double solid = tints[layer][c]*alpha/255;
                    const double expected = solid*source.bgra[q+c]/255;
                    ROW_CHECK(std::abs(pixels[p+c]-expected) <= 1.25);
                    signal = std::max(signal,solid-expected);
                }
                if (signal < .7) continue;
                ++colorSignal;
                for (unsigned c = 0; c < 3; ++c) {
                    const double solid = tints[layer][c]*alpha/255;
                    const double expected = solid*source.bgra[q+c]/255;
                    sourceColorError += std::pow(pixels[p+c]-expected,2);
                    flatTintError += std::pow(pixels[p+c]-solid,2);
                }
            }
            std::printf("[ROW] height=%u layer=%zu transparent=%u visible=%u sourceHoles=%u colorSignal=%u sourceError=%.6f flatError=%.6f\n",
                height,layer,transparent,visible,sourceHoles,colorSignal,sourceColorError,flatTintError);
            ROW_CHECK(sourceInteriorHoles > 0 && transparent >= sourceInteriorHoles);
            ROW_CHECK(sourceSolid > width*height/2 && visible >= sourceSolid);
            if (height == ink.height) {
                ROW_CHECK(sourceHoles > 500 && colorSignal > 10);
                ROW_CHECK(sourceColorError < flatTintError*.5);
            }

            // 相同尺寸与材质必须命中缓存；绝对位置变化只能平移像素，不能移动局部渐变或图案相位。
            // Identical dimensions and material must hit the cache; absolute placement only translates pixels, never local gradients or pattern phase.
            ROW_CHECK(render(kinds[layer],1,0,0));
            ROW_CHECK(pixels == baseline && assets.NativeSurfaceBuildCount() == built);
            ROW_CHECK(render(kinds[layer],1,17,7));
            ROW_CHECK(assets.NativeSurfaceBuildCount() == built);
            for (UINT y = 0; y < height; ++y) for (UINT x = 0; x < width; ++x) {
                const std::size_t p = (std::size_t(y)*width+x)*4;
                for (unsigned c = 0; c < 4; ++c) {
                    const BYTE expected = x >= 17 && y >= 7 ? baseline[(std::size_t(y-7)*width+x-17)*4+c] : 0;
                    ROW_CHECK(pixels[p+c] == expected);
                }
            }

            // DrawNativeGlow 接收已编码的绘制透明度，改变透明度不能重建材质或改变 RGB/alpha 的比例。
            // DrawNativeGlow receives encoded drawing opacity; varying it must neither rebuild the surface nor change its RGB/alpha ratio.
            ROW_CHECK(render(kinds[layer],.37f,0,0));
            ROW_CHECK(assets.NativeSurfaceBuildCount() == built);
            for (std::size_t p = 0; p < pixels.size(); ++p) ROW_CHECK(std::abs(pixels[p]-baseline[p]*.37) <= 1.1);
        }

        // 模拟多行交错绘制；所有行复用三份同尺寸材质，不允许每行重新合成或上传。
        // Simulate interleaved row draws; every row reuses the three same-sized materials without per-row composition or upload.
        const auto warmBuilds = assets.NativeSurfaceBuildCount();
        target->BeginDraw();
        for (unsigned row = 0; row < 24; ++row) {
            const float y = float(row*3);
            for (const auto kind : kinds) assets.DrawNativeGlow(target.Get(),kind,{0,y,float(width),y+height},.5f);
        }
        ROW_CHECK(SUCCEEDED(target->EndDraw()));
        ROW_CHECK(assets.NativeSurfaceBuildCount() == warmBuilds);

        // 菜单的小按钮复用行材质；窄宽度适配不能因渐变量化失败而把三层全部变透明。
        // Small menu buttons reuse row materials; narrow-width adaptation must not make the layers transparent when gradient quantization is unsupported.
        for (const auto kind : kinds) {
            target->BeginDraw();
            target->Clear(D2D1::ColorF(0,0,0,0));
            assets.DrawNativeGlow(target.Get(),kind,{12,0,212,float(height)},1);
            ROW_CHECK(SUCCEEDED(target->EndDraw()));
            ROW_CHECK(SUCCEEDED(bitmap->CopyPixels(nullptr,width*4,UINT(pixels.size()),pixels.data())));
            unsigned narrowVisible = 0;
            for (UINT y = 0; y < height; ++y) for (UINT x = 0; x < width; ++x) {
                const BYTE alpha = pixels[(std::size_t(y)*width+x)*4+3];
                if (x >= 12 && x < 212) narrowVisible += alpha > 10;
                else ROW_CHECK(alpha == 0);
            }
            ROW_CHECK(narrowVisible > 1000);
        }
        ROW_CHECK(assets.NativeSurfaceBuildCount() == warmBuilds+3);
    }
    std::printf("[PASS] TestNativeRowMaterial (real ink/diagonal RGB, 1000x53/102, translated bounds, stable cache)\n");
#undef ROW_CHECK
    return 0;
}
