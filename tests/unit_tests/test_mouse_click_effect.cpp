#include "overlay/cmm_overlay_input.h"
#include "overlay/ui/cmm_ui_controller.h"
#include "overlay/ui/cmm_ui_widgets.h"

#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace cmm::ui {
struct NativeClickEffectTestAccess {
    static const MouseClickEffect& Effect(const UiController& controller) { return controller.m_clickEffect; }
};
}

// 覆盖点击事件跨帧传递、移动后定位、重播与清理，以及真实 D2D 圆环像素和渲染状态恢复。
// Cover click transfer across frames, anchoring after movement, restart and cleanup, plus real D2D ring pixels and render-state restoration.
int TestNativeMouseClickEffect() {
    using namespace cmm;
    using namespace cmm::ui;
    using Microsoft::WRL::ComPtr;
#define CLICK_CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "Mouse click effect check failed at %d: %s\n", __LINE__, #condition); return 1; } } while (false)

    auto& input = OverlayInput::Instance();
    input.Reset();
    input.SetTextEditing(false, false);
    input.CancelKeybindCapture();
    for (const UINT message : {WM_LBUTTONDOWN, WM_LBUTTONDBLCLK, WM_RBUTTONDOWN, WM_RBUTTONDBLCLK}) {
        input.HandleWin32Message(nullptr, message, 0, MAKELPARAM(64, 64));
        input.HandleWin32Message(nullptr, WM_MOUSEMOVE, 0, MAKELPARAM(220, 160));
        const auto mouse = input.GetMouseStateAndClearEvents();
        CLICK_CHECK(mouse.clickEffect.pending && mouse.clickEffect.x == 64 && mouse.clickEffect.y == 64);
        CLICK_CHECK(mouse.x == 220 && mouse.y == 160);
        CLICK_CHECK(!input.GetMouseStateAndClearEvents().clickEffect.pending);
    }
    input.HandleWin32Message(nullptr, WM_LBUTTONUP, 0, MAKELPARAM(220, 160));
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_SPACE, 0);
    CLICK_CHECK(!input.GetMouseStateAndClearEvents().clickEffect.pending);
    input.HandleWin32Message(nullptr, WM_LBUTTONDOWN, 0, MAKELPARAM(64, 64));
    input.HandleWin32Message(nullptr, WM_LBUTTONDOWN, 0, MAKELPARAM(100, 80));
    CLICK_CHECK(input.GetMouseStateAndClearEvents().clickEffect.x == 100);
    input.HandleWin32Message(nullptr, WM_LBUTTONDOWN, 0, MAKELPARAM(64, 64));
    input.HandleWin32Message(nullptr, WM_KILLFOCUS, 0, 0);
    CLICK_CHECK(!input.GetMouseStateAndClearEvents().clickEffect.pending);
    input.HandleWin32Message(nullptr, WM_LBUTTONDOWN, 0, MAKELPARAM(64, 64));
    input.Reset();
    CLICK_CHECK(!input.GetMouseStateAndClearEvents().clickEffect.pending);

    // [GameCSS] clickeffectpanel.html:9,30-35：零时刻可见、350ms 后透明；重新点击从新位置重新开始。
    // [GameCSS] clickeffectpanel.html:9,30-35: visible at time zero, transparent after 350ms; another click restarts at the new position.
    MouseClickEffect effect;
    CLICK_CHECK(effect.Sample(0).opacity == 0);
    effect.Start(64, 64, 0);
    const auto initial = effect.Sample(0);
    const auto middle = effect.Sample(175);
    CLICK_CHECK(std::abs(initial.opacity - .4f) < .00001f && middle.opacity > 0 && middle.opacity < initial.opacity);
    CLICK_CHECK(middle.radius > initial.radius && middle.strokeWidth < initial.strokeWidth);
    CLICK_CHECK(effect.Sample(350).opacity == 0 && effect.Sample(100000).opacity == 0);
    effect.Start(100, 80, 1000);
    CLICK_CHECK(effect.clientX == 100 && effect.clientY == 80 && effect.Sample(1000).opacity == initial.opacity);
    CLICK_CHECK(effect.Sample(999).opacity == initial.opacity);

    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    CLICK_CHECK(SUCCEEDED(comResult));
    struct ComScope { ~ComScope() { CoUninitialize(); } } comScope;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> bitmap;
    ComPtr<ID2D1Factory> factory;
    ComPtr<ID2D1RenderTarget> target;
    ComPtr<IDWriteFactory> dwrite;
    CLICK_CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))));
    CLICK_CHECK(SUCCEEDED(wic->CreateBitmap(320, 200, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)));
    CLICK_CHECK(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())));
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    CLICK_CHECK(SUCCEEDED(factory->CreateWicBitmapRenderTarget(bitmap.Get(), props, &target)));
    CLICK_CHECK(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))));
    UiController controller;
    CLICK_CHECK(controller.Initialize(target.Get(), dwrite.Get(), GetModuleHandleW(nullptr)));
    controller.NotifyOpened();
    input.Reset();
    input.HandleWin32Message(nullptr, WM_LBUTTONDOWN, 0, MAKELPARAM(64, 64));
    input.HandleWin32Message(nullptr, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(220, 160));
    target->BeginDraw();
    CLICK_CHECK(controller.RenderFrame(target.Get(), 320, 200, "eng"));
    CLICK_CHECK(SUCCEEDED(target->EndDraw()));
    const auto captured = NativeClickEffectTestAccess::Effect(controller);
    CLICK_CHECK(captured.active && captured.clientX == 64 && captured.clientY == 64);
    target->BeginDraw();
    CLICK_CHECK(controller.RenderFrame(target.Get(), 320, 200, "eng"));
    CLICK_CHECK(SUCCEEDED(target->EndDraw()));
    CLICK_CHECK(NativeClickEffectTestAccess::Effect(controller).started == captured.started);
    controller.NotifyClosing();
    controller.NotifyOpened();
    CLICK_CHECK(!NativeClickEffectTestAccess::Effect(controller).active);

    RenderContext ctx;
    ctx.dc = target.Get();
    ctx.theme = &controller.GetTheme();
    ctx.clickEffect = &effect;
    ctx.viewport = ComputeViewportMetrics(1920, 1080);
    ctx.mouseValid = true;
    ctx.mouseX = 220;
    ctx.mouseY = 160;
    effect.Start(64, 64, 1000);
    auto* white = ctx.theme->PureWhite();
    CLICK_CHECK(white != nullptr);
    white->SetOpacity(.73f);
    std::vector<BYTE> pixels(320 * 200 * 4);
    const auto render = [&](ULONGLONG tick) {
        ctx.frameTick = tick;
        target->BeginDraw();
        target->SetTransform(D2D1::Matrix3x2F::Scale(ctx.viewport.scale, ctx.viewport.scale) *
                             D2D1::Matrix3x2F::Translation(ctx.viewport.originX, ctx.viewport.originY));
        target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
        target->Clear(D2D1::ColorF(0, 0, 0, 0));
        Widgets::RenderMouseClickEffect(ctx);
        return SUCCEEDED(target->EndDraw()) &&
            SUCCEEDED(bitmap->CopyPixels(nullptr, 320 * 4, static_cast<UINT>(pixels.size()), pixels.data()));
    };
    CLICK_CHECK(render(1000));
    CLICK_CHECK(white->GetOpacity() == .73f && target->GetAntialiasMode() == D2D1_ANTIALIAS_MODE_ALIASED);
    const auto alphaAt = [&](int x, int y) { return pixels[(y * 320 + x) * 4 + 3]; };
    // [GameCSS] clickeffectpanel.html:8,30：空心圆环应出现在按下点，移动后的指针位置不应产生像素。
    // [GameCSS] clickeffectpanel.html:8,30: the hollow ring appears at the press point, leaving the moved pointer position untouched.
    CLICK_CHECK(alphaAt(68, 68) == 0 && alphaAt(76, 68) > 90 && alphaAt(220, 160) == 0);
    const auto firstPixels = pixels;
    CLICK_CHECK(render(1175) && pixels != firstPixels);
    CLICK_CHECK(render(1350) && std::all_of(pixels.begin(), pixels.end(), [](BYTE b) { return b == 0; }));
    ctx.device = InputDevice::Gamepad;
    CLICK_CHECK(render(1000) && std::all_of(pixels.begin(), pixels.end(), [](BYTE b) { return b == 0; }));
    ctx.forceShowCursor = true;
    CLICK_CHECK(render(1000) && pixels == firstPixels);

    // 客户区和渲染分辨率不同时，点击必须经过与光标相同的一次坐标转换。
    // When client and render resolutions differ, clicks must use the same single coordinate conversion as the cursor.
    ctx.viewport = ComputeViewportMetrics(3840, 2160, 1920, 1080);
    CLICK_CHECK(render(1000) && alphaAt(152, 136) > 90 && alphaAt(76, 68) == 0);
    input.Reset();
    std::printf("[PASS] TestNativeMouseClickEffect\n");
    return 0;
#undef CLICK_CHECK
}
