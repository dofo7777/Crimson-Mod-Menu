#include "overlay/ui/cmm_ui_theme.h"
#include "overlay/ui/cmm_ui_model.h"
#include "overlay/ui/cmm_ui_text_shadow.h"
#include "overlay/cmm_overlay_assets.h"
#include "overlay/ui/cmm_ui_controller.h"
#include "overlay/cmm_font_loader.h"
#include "crimson_mod_menu.hpp"
#include "test_api_access.h"

#include <d3d11.h>
#include <algorithm>
#include <wincodec.h>
#include <wrl/client.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <vector>

// 全尺寸实际菜单基准覆盖硬件提交及 GPU 完成时间，读取像素不进入计时区间。
// The full-size real-menu benchmark measures hardware submission and GPU completion, excluding pixel readbacks.
int BenchmarkMenuScrolling() {
    using namespace cmm;
    using namespace cmm::ui;
    using Microsoft::WRL::ComPtr;
#define MENU_CHECK(x) do { if (!(x)) { std::fprintf(stderr,"Menu benchmark failed at %d: %s\n",__LINE__,#x); return 1; } } while (false)
    MENU_CHECK(SUCCEEDED(CoInitializeEx(nullptr,COINIT_MULTITHREADED)));
    struct ComScope { ~ComScope() { CoUninitialize(); } } comScope;
    auto& registry=ModRegistry::Instance();
    registry.Clear();
    const std::string language=std::getenv("CMM_BENCH_LANGUAGE") ? std::getenv("CMM_BENCH_LANGUAGE") : "eng";
    struct Content {
        std::vector<std::string> keys, titles;
        std::vector<CrimsonModSettingItem> items;
        CrimsonModSection section{};
    } content;
    for (int i=0;i<240;++i) {
        content.keys.push_back("setting_"+std::to_string(i));
        content.titles.push_back(language=="zho-cn" ? "滚动设置 "+std::to_string(i)+"  最小值 & 最大值" : "Scrolling setting "+std::to_string(i)+"  Minimum & Maximum");
    }
    for (int i=0;i<240;++i) {
        auto item=crimson::Slider(content.keys[i].c_str(),content.titles[i].c_str(),float(i%100),0,100,1,"%.0f",
            language=="zho-cn" ? "完整菜单滚动基准：保留原生纹理、字体阴影、聚焦效果和页签高光动画。" :
            "A complete menu benchmark with native textures, text shadows, focus and animated tab highlights.");
        if (i%3==1) item.control_type=CRIMSON_CONTROL_TOGGLE;
        content.items.push_back(item);
    }
    content.section={"settings","Settings",content.items.data(),static_cast<uint32_t>(content.items.size())};
    CrimsonModRegistration registration{};
    registration.abi_version=CRIMSON_MOD_SETTINGS_ABI_VERSION;
    registration.struct_size=sizeof(registration);
    registration.mod_id="scroll_benchmark";registration.fallback_name="Scrolling Benchmark";
    registration.user_data=&content;
    registration.get_tabs=[](const char*,CrimsonModTabList* out,void*) -> int {
        static CrimsonModTabDescriptor tabs[]={{"settings","Settings"},{"other","Other settings"}};
        out->tabs=tabs;out->tab_count=2;return 1;
    };
    registration.get_tab_content=[](const char*,const char*,CrimsonModTabContent* out,void* user) -> int {
        out->sections=&static_cast<Content*>(user)->section;out->section_count=1;return 1;
    };
    MENU_CHECK(TestApi().register_mod(&registration));
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    MENU_CHECK(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context)));
    ComPtr<IDXGIDevice> dxgi;ComPtr<IDXGIAdapter> adapter;
    MENU_CHECK(SUCCEEDED(device.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter)));
    DXGI_ADAPTER_DESC desc{};adapter->GetDesc(&desc);
    std::printf("[BENCH] hardware=%ls\n",desc.Description);
    ComPtr<ID2D1Factory> factory;
    ComPtr<IDWriteFactory> dwrite;
    MENU_CHECK(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,factory.GetAddressOf())));
    MENU_CHECK(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))));
    if (const auto gameRoot=std::getenv("CMM_BENCH_GAME_ROOT"))
        MENU_CHECK(FontLoader::Instance().Initialize(GetModuleHandleW(nullptr),dwrite.Get(),gameRoot));
    for (const UINT height : {1080u,1200u}) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width=1920;td.Height=height;td.MipLevels=td.ArraySize=1;
        td.Format=DXGI_FORMAT_B8G8R8A8_UNORM;td.SampleDesc.Count=1;
        td.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> texture;ComPtr<IDXGISurface> surface;
        ComPtr<ID2D1RenderTarget> target;
        MENU_CHECK(SUCCEEDED(device->CreateTexture2D(&td,nullptr,&texture)) && SUCCEEDED(texture.As(&surface)));
        const auto props=D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_HARDWARE,
            D2D1::PixelFormat(td.Format,D2D1_ALPHA_MODE_PREMULTIPLIED),96,96);
        MENU_CHECK(SUCCEEDED(factory->CreateDxgiSurfaceRenderTarget(surface.Get(),props,&target)));
        D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT,0};ComPtr<ID3D11Query> done;
        MENU_CHECK(SUCCEEDED(device->CreateQuery(&qd,&done)));
        UiController controller;
        MENU_CHECK(controller.Initialize(target.Get(),dwrite.Get(),GetModuleHandleW(nullptr)));
        controller.NotifyOpened();
        auto& model=controller.TestModel();
        model.inDetail=true;model.activeModId=registration.mod_id;model.fadeProgress=1;
        OverlayInput::Instance().Reset();
        for (int pass=0;pass<2;++pass) {
            std::vector<double> cpu,complete;
            controller.GetTheme().cacheCounters={};
            const auto before=OverlayAssets::Instance().NativeSurfaceBuildCount();
            for (int frame=0;frame<180;++frame) {
                // 两遍使用相同的连续滚动位置；不降低材质、字号、阴影或渲染分辨率。
                // Both passes use identical continuous scroll positions without reducing textures, fonts, shadows or resolution.
                model.scrollOffset=model.targetScrollOffset=float(frame*7);
                model.fadeLastTick=GetTickCount64()-16;
                const auto start=std::chrono::steady_clock::now();
                target->BeginDraw();
                target->Clear(D2D1::ColorF(0,0,0,0));
                MENU_CHECK(controller.RenderFrame(target.Get(),1920,float(height),language));
                MENU_CHECK(SUCCEEDED(target->EndDraw()));
                cpu.push_back(std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count());
                context->End(done.Get());context->Flush();
                HRESULT finished;
                while ((finished=context->GetData(done.Get(),nullptr,0,0))==S_FALSE) SwitchToThread();
                MENU_CHECK(SUCCEEDED(finished));
                complete.push_back(std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count());
            }
            std::sort(cpu.begin(),cpu.end());std::sort(complete.begin(),complete.end());
            const auto counters=controller.GetTheme().cacheCounters;
            std::printf("[BENCH] menu 1920x%u pass=%d frames=180 cpu_ms median=%.3f p95=%.3f max=%.3f complete_ms median=%.3f p95=%.3f max=%.3f mask=%llu/%llu layout=%llu/%llu surfaces=%llu\n",
                height,pass,cpu[90],cpu[171],cpu.back(),complete[90],complete[171],complete.back(),
                counters.maskHits,counters.maskMisses,counters.layoutHits,counters.layoutMisses,
                OverlayAssets::Instance().NativeSurfaceBuildCount()-before);
            std::printf("[BENCH] mask miss stages raster_ms=%.3f filter_ms=%.3f upload_ms=%.3f scratch_pixels=%llu glyph_pixels=%llu\n",counters.rasterMs,counters.filterMs,counters.uploadMs,counters.scratchPixels,counters.glyphPixels);
        }
    }
    registry.Clear();
    FontLoader::Instance().Shutdown();
    return 0;
#undef MENU_CHECK
}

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
        const int frames = benchmark ? 120 : 24;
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
