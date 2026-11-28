#include "core/cmm_background_task.h"
#include "overlay/ui/cmm_ui_font_preview.h"
#include "overlay/ui/cmm_ui_widgets.h"
#include "overlay/cmm_font_loader.h"
#include <wincodec.h>
#include <atomic>
#include <cstdio>
#include <stdexcept>

namespace {
using namespace cmm;
using namespace cmm::ui;

template<class Predicate> bool Await(Predicate predicate) {
    const auto start = GetTickCount64();
    while (!predicate()) {
        if (GetTickCount64() - start >= 5000) return false;
        Sleep(1);
    }
    return true;
}

struct PreviewProbe {
    HANDLE entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::atomic<unsigned> calls{0};
    std::atomic<bool> timedOut{false};
    DWORD worker = 0;
    bool fail = false;
    ~PreviewProbe() {
        SetEvent(release);
        Await([] { return !IsBackgroundLaneBusy(BackgroundLane::FontPreview); });
        SetFontPreviewRendererForTests(nullptr);
        CloseHandle(entered);
        CloseHandle(release);
    }
};
PreviewProbe* g_probe = nullptr;

FontPreviewPixels BlockPreview(const FontPreviewRequest& request) {
    auto& probe = *g_probe;
    ++probe.calls;
    probe.worker = GetCurrentThreadId();
    SetEvent(probe.entered);
    // 有限等待让同步回归产生测试失败，避免整套测试永久卡死。
    // A finite wait turns synchronous regressions into test failures instead of hanging the suite.
    if (WaitForSingleObject(probe.release, 5000) != WAIT_OBJECT_0) probe.timedOut.store(true);
    if (probe.fail) throw std::runtime_error("Expected font preview failure");
    FontPreviewPixels result;
    result.width = result.height = 2;
    result.pixels.assign(16, request.family == L"Segoe UI" ? 127 : 255);
    return result;
}
}

// 真实控件入口验证异步预览、任务隔离、过期结果、关闭、失败以及独立字体光栅化。
// Exercise the real widget entry for asynchronous previews, task isolation, stale results, closure, failures and isolated font rasterization.
int TestBackgroundFontPreview() {
    using Microsoft::WRL::ComPtr;
#define PREVIEW_CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "Font preview check failed at %d: %s\n", __LINE__, #condition); return 1; } } while (false)
    PREVIEW_CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
    struct ComScope { ~ComScope() { CoUninitialize(); } } com;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> image;
    ComPtr<ID2D1Factory> factory;
    ComPtr<ID2D1RenderTarget> target;
    ComPtr<IDWriteFactory> dwrite;
    PREVIEW_CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))));
    PREVIEW_CHECK(SUCCEEDED(wic->CreateBitmap(1920, 1080, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &image)));
    PREVIEW_CHECK(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())));
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    PREVIEW_CHECK(SUCCEEDED(factory->CreateWicBitmapRenderTarget(image.Get(), props, &target)));
    PREVIEW_CHECK(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))));
    UiTheme theme;
    theme.EnsureResources(target.Get(), dwrite.Get(), GetModuleHandleW(nullptr), "eng");
    UiModel model;
    auto& browser = model.fileBrowser;
    browser.active = browser.fontPicker = true;
    browser.title_utf8 = "Font";
    browser.confirmBtnBounds = {1200, 850, 1400, 900};
    browser.entries.resize(2);
    browser.entries[0].name_utf8 = browser.entries[0].full_path_utf8 = "Segoe UI";
    browser.entries[1].name_utf8 = browser.entries[1].full_path_utf8 = "Arial";
    RenderContext context;
    context.dc = target.Get(); context.dwrite = dwrite.Get(); context.theme = &theme; context.model = &model;
    context.viewport = ComputeViewportMetrics(1920, 1080);
    auto draw = [&] {
        target->BeginDraw();
        target->Clear(D2D1::ColorF(0, 0, 0, 0));
        Widgets::RenderFileBrowserModal(context);
        return SUCCEEDED(target->EndDraw());
    };
    {
        PreviewProbe probe;
        PREVIEW_CHECK(probe.entered && probe.release);
        g_probe = &probe;
        SetFontPreviewRendererForTests(BlockPreview);
        const auto start = GetTickCount64();
        PREVIEW_CHECK(draw() && GetTickCount64() - start < 1000);
        PREVIEW_CHECK(WaitForSingleObject(probe.entered, 3000) == WAIT_OBJECT_0);
        PREVIEW_CHECK(probe.worker != GetCurrentThreadId() && browser.fontPreview.task);
        PREVIEW_CHECK(browser.fontPreview.task->Status() == BackgroundStatus::Pending);
        PREVIEW_CHECK(!browser.fontPreview.bitmap);

        // 字体预览阻塞期间，浏览器类别仍可独立完成任务；同类重复提交被限制。
        // While preview is blocked, the browser category still completes independently and duplicate preview submissions are bounded.
        auto independent = SubmitBackgroundTask<int>(BackgroundLane::Browser, BackgroundApartment::Sta, [] { return 42; });
        PREVIEW_CHECK(independent && Await([&] { return independent->Get() != nullptr; }) && *independent->Get() == 42);
        PREVIEW_CHECK(!SubmitBackgroundTask<int>(BackgroundLane::FontPreview, BackgroundApartment::Mta, [] { return 0; }));
        PREVIEW_CHECK(draw() && probe.calls.load() == 1);
        const auto stale = browser.fontPreview.task;
        browser.selectedEntry = 1;
        PREVIEW_CHECK(draw() && !browser.fontPreview.task && !browser.fontPreview.bitmap);
        SetEvent(probe.release);
        PREVIEW_CHECK(Await([] { return !IsBackgroundLaneBusy(BackgroundLane::FontPreview); }));
        PREVIEW_CHECK(!probe.timedOut.load() && stale->Get());
        PREVIEW_CHECK(draw());
        PREVIEW_CHECK(Await([&] { return browser.fontPreview.task && browser.fontPreview.task->Get(); }));
        PREVIEW_CHECK(draw() && browser.fontPreview.bitmap && browser.fontPreview.request.family == L"Arial");
        PREVIEW_CHECK(browser.fontPreview.task->Get()->pixels[0] == 255 && probe.calls.load() == 2);

        PREVIEW_CHECK(Await([] { return !IsBackgroundLaneBusy(BackgroundLane::FontPreview); }));
        ResetEvent(probe.entered);
        ResetEvent(probe.release);
        browser.selectedEntry = 0;
        PREVIEW_CHECK(draw());
        PREVIEW_CHECK(WaitForSingleObject(probe.entered, 3000) == WAIT_OBJECT_0);
        const auto abandoned = browser.fontPreview.task;
        const auto closeStart = GetTickCount64();
        browser.fontPreview = {};
        PREVIEW_CHECK(GetTickCount64() - closeStart < 100 && abandoned->Status() == BackgroundStatus::Pending);
        SetEvent(probe.release);
        PREVIEW_CHECK(Await([] { return !IsBackgroundLaneBusy(BackgroundLane::FontPreview); }));
        PREVIEW_CHECK(abandoned->Get() && !browser.fontPreview.task && !browser.fontPreview.bitmap);

        probe.fail = true;
        PREVIEW_CHECK(draw());
        PREVIEW_CHECK(Await([&] { return browser.fontPreview.task->Status() == BackgroundStatus::Failed; }));
        const auto failedCalls = probe.calls.load();
        PREVIEW_CHECK(draw() && !browser.fontPreview.bitmap && probe.calls.load() == failedCalls);
        PREVIEW_CHECK(Await([] { return !IsBackgroundLaneBusy(BackgroundLane::FontPreview); }));
        probe.fail = false;
        browser.selectedEntry = 1;
        PREVIEW_CHECK(draw());
        PREVIEW_CHECK(Await([&] { return browser.fontPreview.task->Get() != nullptr; }));
        PREVIEW_CHECK(draw() && browser.fontPreview.bitmap);
    }

    // 真实后台创建、排版和光栅化必须返回可见像素；缩放变化生成新请求。
    // Real background font creation, layout and rasterization must produce visible pixels; scale changes produce a new request.
    browser.fontPreview = {};
    PREVIEW_CHECK(draw());
    PREVIEW_CHECK(Await([&] { return browser.fontPreview.task->Status() != BackgroundStatus::Pending; }));
    PREVIEW_CHECK(browser.fontPreview.task->Get());
    PREVIEW_CHECK(draw() && browser.fontPreview.bitmap);
    const auto* pixels = browser.fontPreview.task->Get();
    size_t visible = 0;
    for (size_t i = 3; i < pixels->pixels.size(); i += 4) if (pixels->pixels[i]) ++visible;
    PREVIEW_CHECK(visible > 100 && visible < pixels->pixels.size() / 4);
    PREVIEW_CHECK(Await([] { return !IsBackgroundLaneBusy(BackgroundLane::FontPreview); }));
    const auto previous = browser.fontPreview.task;
    target->SetTransform(D2D1::Matrix3x2F::Scale(.75f, .75f));
    PREVIEW_CHECK(draw() && browser.fontPreview.task != previous);
    PREVIEW_CHECK(Await([&] { return browser.fontPreview.task->Status() != BackgroundStatus::Pending; }));
    PREVIEW_CHECK(draw() && browser.fontPreview.bitmap && browser.fontPreview.request.scaleX == .75f);
    PREVIEW_CHECK(Await([] { return !IsBackgroundLaneBusy(BackgroundLane::FontPreview); }));
    std::printf("[PASS] TestBackgroundFontPreview\n");
    return 0;
#undef PREVIEW_CHECK
}
