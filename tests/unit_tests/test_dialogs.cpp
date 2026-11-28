// 验证跨线程弹窗、回调生命周期及真实渲染输入隔离。
// Verify cross-thread dialogs, callback lifetime and isolation through real rendering/input paths.
#include "crimson_mod_menu.hpp"
#include "mod_discovery/cmm_registry.h"
#include "overlay/cmm_overlay.h"
#include "overlay/cmm_overlay_renderer.h"
#include "overlay/cmm_overlay_assets.h"
#include <wrl/client.h>
#include <thread>
#include <cstdio>
#include <vector>

#define DIALOG_CHECK(x) do { if (!(x)) { std::printf("[FAIL] Dialogs:%d: %s\n", __LINE__, #x); return 1; } } while (false)

namespace cmm::ui {
struct DialogExitTestAccess {
    static void Finish(UiController& c) { c.m_dialogExitStarted=GetTickCount64()-151; }
};
}

int TestModDialogs() {
    using namespace cmm;
    using Microsoft::WRL::ComPtr;
    auto& registry = ModRegistry::Instance();
    auto& overlay = Overlay::Instance();
    auto& input = OverlayInput::Instance();
    registry.Clear();
    overlay.Close(); overlay.FinishClose();
    crimson::Client client;
    DIALOG_CHECK(client.Connect());
    crimson::Mod mod(client, "dialog_test"), other(client, "dialog_other");
    DIALOG_CHECK(mod.Register() && other.Register());
    struct Results {
        const crimson::Mod* mod;
        std::vector<CrimsonDialogResult> values;
        std::thread::id thread;
        bool reenter = false;
        CrimsonDialogHandle created = 0;
    } results{&mod};
    CrimsonDialogOptions options{};
    options.title = "Title";
    options.message = "Body";
    options.yes_text = "Apply changes";
    options.no_text = "Keep current";
    options.yes_hold_ms = 900;
    options.no_hold_ms = 300;
    options.user_data = &results;
    options.on_result = [](CrimsonDialogHandle, CrimsonDialogResult value, void* user) {
        auto& r = *static_cast<Results*>(user);
        r.values.push_back(value);
        r.thread = std::this_thread::get_id();
        if (r.reenter) {
            r.reenter = false;
            CrimsonDialogOptions next{}; next.message = "Reentered";
            r.created = r.mod->ShowDialog(next);
        }
    };
    CrimsonDialogHandle first = 0;
    std::thread submit([&] {
        std::string title = "Copied title", body = "Copied body", yes = "Proceed", no = "Stay";
        auto temporary = options;
        temporary.title = title.c_str(); temporary.message = body.c_str();
        temporary.yes_text = yes.c_str(); temporary.no_text = no.c_str();
        first = mod.ShowDialog(temporary);
    });
    submit.join();
    DIALOG_CHECK(first && !client.IsMenuOpen());
    const auto request = registry.GetActiveDialog();
    DIALOG_CHECK(request && request->title == "Copied title" && request->message == "Copied body");
    DIALOG_CHECK(request->yes_text == "Proceed" && request->no_text == "Stay");
    const auto second = mod.ShowDialog(options);
    DIALOG_CHECK(second > first && !other.CloseDialog(first));
    DIALOG_CHECK(!registry.CompleteDialog(second, CRIMSON_DIALOG_YES));
    DIALOG_CHECK(mod.CloseDialog(second) && !mod.CloseDialog(second));
    DIALOG_CHECK(results.values.empty());
    results.reenter = true;
    registry.DispatchDialogResults();
    DIALOG_CHECK(results.values.size() == 1 && results.values[0] == CRIMSON_DIALOG_CANCELLED);
    DIALOG_CHECK(results.thread == std::this_thread::get_id() && results.created);
    DIALOG_CHECK(registry.GetActiveDialog()->handle == first);
    DIALOG_CHECK(registry.CompleteDialog(first, CRIMSON_DIALOG_YES));
    DIALOG_CHECK(!registry.CompleteDialog(first, CRIMSON_DIALOG_YES));
    registry.DispatchDialogResults();
    DIALOG_CHECK(results.values.size() == 2 && results.values[1] == CRIMSON_DIALOG_YES);
    DIALOG_CHECK(mod.CloseDialog(results.created));
    registry.DispatchDialogResults();
    DIALOG_CHECK(!registry.HasDialogWork());
    const auto suppressed = mod.ShowDialog(options);
    DIALOG_CHECK(mod.CloseDialog(suppressed));
    DIALOG_CHECK(mod.Unregister());
    registry.DispatchDialogResults();
    DIALOG_CHECK(results.values.size() == 2 && !registry.HasDialogWork());
    DIALOG_CHECK(mod.Register());
    for (int i = 0; i < 64; ++i) DIALOG_CHECK(mod.ShowDialog(options));
    DIALOG_CHECK(!mod.ShowDialog(options));
    registry.ClearDialogs();

    DIALOG_CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> bitmap;
    ComPtr<ID2D1Factory> d2d;
    ComPtr<IDWriteFactory> dwrite;
    ComPtr<ID2D1RenderTarget> target;
    DIALOG_CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))));
    DIALOG_CHECK(SUCCEEDED(wic->CreateBitmap(1920, 1080, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)));
    DIALOG_CHECK(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf())));
    DIALOG_CHECK(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))));
    auto props = D2D1::RenderTargetProperties();
    props.pixelFormat = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
    DIALOG_CHECK(SUCCEEDED(d2d->CreateWicBitmapRenderTarget(bitmap.Get(), props, &target)));
    auto& renderer = OverlayRenderer::Instance();
    DIALOG_CHECK(renderer.Initialize(target.Get(), dwrite.Get(), GetModuleHandleW(nullptr)));
    auto& controller = renderer.Controller();
    auto& modal = controller.TestDialogModel().confirmModal;
    auto render = [&] {
        overlay.PrepareDialogs();
        target->BeginDraw(); target->Clear(D2D1::ColorF(0,0,0,0));
        if (overlay.IsOpen()) renderer.RenderFrame(target.Get(), 1920, 1080, "eng");
        controller.RenderDialog(target.Get(), 1920, 1080, "eng");
        return SUCCEEDED(target->EndDraw());
    };
    input.SetActiveDevice(InputDevice::KeyboardMouse);
    first = mod.ShowDialog(options);
    DIALOG_CHECK(render() && !client.IsMenuOpen() && input.IsMenuOpen());
    DIALOG_CHECK(modal.title_utf8 == "Title" && modal.message_utf8 == "Body");
    DIALOG_CHECK(modal.keyguides[0].label == L"Apply changes" && modal.keyguides[1].label == L"Keep current");
    DIALOG_CHECK(modal.keyguides[0].holdMs == 900 && modal.keyguides[1].holdMs == 300);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_RETURN, 0);
    DIALOG_CHECK(render() && modal.holds[0].running);
    input.HandleWin32Message(nullptr, WM_KILLFOCUS, 0, 0);
    DIALOG_CHECK(render() && !modal.holds[0].running && registry.GetActiveDialog());
    // A 映射为应用后，独立弹窗仍须接受长按确认并在松开时取消。
    // After A maps to Apply, standalone dialogs still accept hold confirmation and cancel it on release.
    XINPUT_GAMEPAD confirmPad{}; confirmPad.wButtons = XINPUT_GAMEPAD_A;
    input.SetVirtualGamepadState(confirmPad);
    DIALOG_CHECK(render() && modal.holds[0].running);
    input.SetVirtualGamepadState({});
    DIALOG_CHECK(render() && !modal.holds[0].running && registry.GetActiveDialog());
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
    DIALOG_CHECK(render() && modal.holds[1].running && registry.GetActiveDialog());
    modal.holds[1].started = GetTickCount64() - 301;
    DIALOG_CHECK(render() && !registry.GetActiveDialog());
    overlay.PrepareDialogs();
    DIALOG_CHECK(input.IsMenuOpen() && !client.IsMenuOpen() && controller.HasDialogVisual());
    DIALOG_CHECK(results.values.back() == CRIMSON_DIALOG_NO && results.values.size() == 3);
    // 原生退场期间仍隔离输入并保留文字、按钮计时设置；结束后才归还游戏输入。
    // Native exit keeps input isolated and preserves text and hold durations until game input is restored after fading.
    DIALOG_CHECK(render() && modal.keyguides[0].holdMs==900 && modal.keyguides[1].holdMs==300);
    ui::DialogExitTestAccess::Finish(controller);
    DIALOG_CHECK(render() && !controller.HasDialogVisual());
    overlay.PrepareDialogs();
    DIALOG_CHECK(!input.IsMenuOpen());
    input.HandleWin32Message(nullptr, WM_KEYUP, VK_ESCAPE, 0);

    // 第三层页面继续绘制，但弹窗期间不接收输入；完成后原页面恢复。
    // Third-level pages continue rendering but receive no input until the dialog completes.
    int pageInputs = 0;
    CrimsonModCustomPageCallbacks callbacks{};
    callbacks.on_input = [](const char*, const CrimsonCustomInputEvent*, void* user) -> int { ++*static_cast<int*>(user); return 1; };
    DIALOG_CHECK(mod.OpenPage("canvas", callbacks, &pageInputs));
    overlay.Open();
    first = mod.ShowDialog(options);
    DIALOG_CHECK(render());
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_RIGHT, 0);
    DIALOG_CHECK(render() && pageInputs == 0 && registry.GetActiveCustomPage().active);
    const auto bounds = modal.buttonBounds[0];
    const auto position = MAKELPARAM(int((bounds.left+bounds.right)*.5f), int((bounds.top+bounds.bottom)*.5f));
    input.HandleWin32Message(nullptr, WM_MOUSEMOVE, 0, position);
    input.HandleWin32Message(nullptr, WM_LBUTTONDOWN, MK_LBUTTON, position);
    DIALOG_CHECK(render() && modal.holds[0].running);
    modal.holds[0].started = GetTickCount64() - 901;
    DIALOG_CHECK(render() && !registry.GetActiveDialog());
    input.HandleWin32Message(nullptr, WM_LBUTTONUP, 0, position);
    overlay.PrepareDialogs();
    DIALOG_CHECK(client.IsMenuOpen() && input.IsMenuOpen() && registry.GetActiveCustomPage().active);
    DIALOG_CHECK(results.values.size() == 4 && results.values.back() == CRIMSON_DIALOG_YES);
    ui::DialogExitTestAccess::Finish(controller);
    DIALOG_CHECK(render() && !controller.HasDialogVisual());
    DIALOG_CHECK(mod.ClosePage());
    overlay.Close(); overlay.FinishClose();
    // 重启通知在菜单关闭时仍显示；只有一个关闭按键组，鼠标、回车及 Esc 都能关闭。
    // Restart notices remain visible with the menu closed; the single dismissal keyguide accepts mouse, Enter and Esc.
    registry.Clear();
    CrimsonModRegistration restartReg{};
    restartReg.get_tabs = [](const char*, CrimsonModTabList* out, void*) -> int {
        static CrimsonModTabDescriptor tab{"settings", "Settings"};
        out->tabs = &tab; out->tab_count = 1; return 1;
    };
    restartReg.get_tab_content = [](const char*, const char*, CrimsonModTabContent* out, void*) -> int {
        static auto item = crimson::RequiresRestart(crimson::Toggle("startup", "Startup", false));
        static CrimsonModSection section{"settings", "Settings", &item, 1};
        out->sections = &section; out->section_count = 1; return 1;
    };
    restartReg.on_save_config = [](const CrimsonModConfigEntry*, uint32_t, void*) {};
    DIALOG_CHECK(mod.Register(restartReg));
    registry.EnsureModTabsLoaded(0, "eng");
    registry.EnsureTabContentLoaded(0, 0, "eng");
    for (const auto key : {VK_ESCAPE, VK_RETURN, 0}) {
        input.Reset();
        DIALOG_CHECK(registry.InteractWithItem(0, 0, 0, 0, 0) && registry.SaveMod(0));
        DIALOG_CHECK(render() && !client.IsMenuOpen() && modal.keyguides.size() == 1);
        DIALOG_CHECK(modal.keyguides[0].action == OverlayAction::BackOrClose && modal.keyguides[0].holdMs == 0);
        if (key) input.HandleWin32Message(nullptr, WM_KEYDOWN, key, 0);
        else {
            const auto close = modal.buttonBounds[0];
            const auto click = MAKELPARAM(int((close.left + close.right) * .5f), int((close.top + close.bottom) * .5f));
            input.HandleWin32Message(nullptr, WM_MOUSEMOVE, 0, click);
            input.HandleWin32Message(nullptr, WM_LBUTTONDOWN, MK_LBUTTON, click);
        }
        DIALOG_CHECK(render() && !registry.GetActiveDialog());
        if (key) input.HandleWin32Message(nullptr, WM_KEYUP, key, 0);
        else input.HandleWin32Message(nullptr, WM_LBUTTONUP, 0, 0);
        ui::DialogExitTestAccess::Finish(controller);
        DIALOG_CHECK(render() && !controller.HasDialogVisual());
        overlay.PrepareDialogs();
        DIALOG_CHECK(!input.IsMenuOpen());
    }
    registry.Clear(); overlay.PrepareDialogs(); input.Reset();
    renderer.Release(); OverlayAssets::Instance().ReleaseResources();
    target.Reset(); dwrite.Reset(); bitmap.Reset(); d2d.Reset(); wic.Reset();
    CoUninitialize();
    std::printf("[PASS] TestModDialogs\n");
    return 0;
}
