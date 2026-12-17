// 验证跨线程弹窗、回调生命周期及真实渲染输入隔离。
// Verify cross-thread dialogs, callback lifetime and isolation through real rendering/input paths.
#include "test_surface.h"
#include "crimson_mod_menu.hpp"
#include "mod_discovery/cmm_registry.h"
#include "overlay/cmm_overlay.h"
#include "overlay/cmm_overlay_renderer.h"
#include "overlay/cmm_overlay_assets.h"
#include "core/cmm_config.h"
#include "overlay/ui/cmm_ui_widgets.h"
#include <wrl/client.h>
#include <thread>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <vector>

#define DIALOG_CHECK(x) do { if (!(x)) { std::printf("[FAIL] Dialogs:%d: %s\n", __LINE__, #x); return 1; } } while (false)

namespace cmm::ui {
struct DialogExitTestAccess {
    static void Finish(UiController& c) { c.m_dialogExitStarted=GetTickCount64()-151; }
    // 审计出图前把入场动画推到结束，避免半透明帧。
    // Push the entrance animation to completion before audit frames so nothing renders half transparent.
    static void Entered(UiController& c) { c.m_dialogStarted=GetTickCount64()-151; }
    // 知识弹窗的分区几何只读暴露给测试，用于核对原生 CSS 的像素位置。
    // Read-only access to the knowledge popup geometry so tests can verify the native CSS pixel positions.
    static const KnowledgePanelLayout& Knowledge(const UiController& c) { return c.m_knowledgePanel; }
};
}

namespace {
// 审计插图解码：把 WIC 可解码的插图（PNG、DDS 等）读成 RGBA8 字节。
// Audit illustration decode: read any WIC decodable illustration (PNG, DDS and so on) into RGBA8 bytes.
bool LoadAuditImage(IWICImagingFactory* wic, const std::filesystem::path& path,
    std::vector<std::uint8_t>* pixels, std::uint32_t* width, std::uint32_t* height) {
    if (!wic || !pixels || !width || !height) return false;
    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
            WICDecodeMetadataCacheOnLoad, &decoder))) return false;
    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) return false;
    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(&converter))) return false;
    if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
            WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) return false;
    UINT w = 0, h = 0;
    if (FAILED(converter->GetSize(&w, &h)) || w == 0 || h == 0) return false;
    const UINT stride = w * 4u;
    pixels->assign(static_cast<std::size_t>(stride) * h, 0u);
    if (FAILED(converter->CopyPixels(nullptr, stride, static_cast<UINT>(pixels->size()), pixels->data())))
        return false;
    *width = w;
    *height = h;
    return true;
}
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

    // 注销必须等待正在运行的输入结果回调，避免调用方随后释放 user_data 造成悬空访问。
    // Unregister must wait for an active input result callback before callers can safely release user_data.
    struct BlockingResult { std::atomic<bool> entered{false}, release{false}; } blocking;
    CrimsonInputDialogOptions blockingOptions{};
    blockingOptions.struct_size = sizeof(blockingOptions);
    blockingOptions.title = "Lifetime";
    blockingOptions.user_data = &blocking;
    blockingOptions.on_result = [](CrimsonDialogHandle, CrimsonDialogResult, const char*, void* user) {
        auto& state = *static_cast<BlockingResult*>(user);
        state.entered = true;
        while (!state.release.load()) std::this_thread::yield();
    };
    const auto blockingHandle = mod.ShowInputDialog(blockingOptions);
    DIALOG_CHECK(blockingHandle && registry.CompleteInputDialog(blockingHandle, CRIMSON_DIALOG_YES, "owned"));
    std::thread dispatch([&] { registry.DispatchDialogResults(); });
    const auto callbackDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!blocking.entered.load() && std::chrono::steady_clock::now() < callbackDeadline) std::this_thread::yield();
    std::atomic<bool> removing{false}, removed{false};
    std::thread remove([&] { removing = true; removed = mod.Unregister(); });
    while (!removing.load()) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const bool waitedForCallback = !removed.load();
    blocking.release = true;
    dispatch.join(); remove.join();
    DIALOG_CHECK(blocking.entered && waitedForCallback && removed && !registry.HasDialogWork());
    DIALOG_CHECK(mod.Register());

    DIALOG_CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> bitmap;
    cmm::test::TestSurface target;
    DIALOG_CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))));
    DIALOG_CHECK(SUCCEEDED(wic->CreateBitmap(1920, 1080, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)));
    DIALOG_CHECK(target.Bind(bitmap.Get()));
    auto& renderer = OverlayRenderer::Instance();
    DIALOG_CHECK(renderer.Initialize(GetModuleHandleW(nullptr)));
    auto& controller = renderer.Controller();
    auto& modal = controller.TestDialogModel().confirmModal;
    auto render = [&] {
        overlay.PrepareDialogs();
        target.BeginDraw(); target.Clear(cmm::gfx::MakeColor(0,0,0,0));
        if (overlay.IsOpen()) renderer.RenderFrame(&target, 1920, 1080, "eng");
        controller.RenderDialog(&target, 1920, 1080, "eng");
        return SUCCEEDED(target.EndDraw());
    };
    auto saveInputFrame = [&](const wchar_t* name) {
        if (!std::getenv("CMM_DUMP_FRAMES")) return true;
        const auto directory = std::filesystem::current_path() / L"build";
        std::filesystem::create_directories(directory);
        ComPtr<IWICStream> stream; ComPtr<IWICBitmapEncoder> encoder; ComPtr<IWICBitmapFrameEncode> frame;
        return SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename((directory/name).c_str(),GENERIC_WRITE)) &&
            SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng,nullptr,&encoder)) && SUCCEEDED(encoder->Initialize(stream.Get(),WICBitmapEncoderNoCache)) &&
            SUCCEEDED(encoder->CreateNewFrame(&frame,nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
            SUCCEEDED(frame->WriteSource(bitmap.Get(),nullptr)) && SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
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

    // 输入弹窗验证 UTF-8 边界、真实键盘输入、队列与卸载生命周期。
    // Input dialogs verify UTF-8 boundaries, real keyboard input, queues and unload lifetime.
    {
        struct InputResults { std::vector<CrimsonDialogResult> values; std::string text; bool nullText = false; } received;
        CrimsonInputDialogOptions entry{};
        entry.struct_size = sizeof(entry); entry.title = "Input"; entry.initial_text = "Hi"; entry.max_bytes = 5;
        entry.user_data = &received;
        entry.on_result = [](CrimsonDialogHandle, CrimsonDialogResult result, const char* text, void* user) {
            auto& out = *static_cast<InputResults*>(user);
            out.values.push_back(result); out.nullText = text == nullptr; out.text = text ? text : "";
        };
        auto invalid = entry; invalid.struct_size = 0;
        DIALOG_CHECK(!mod.ShowInputDialog(invalid));
        invalid = entry; invalid.reserved = 1;
        DIALOG_CHECK(!mod.ShowInputDialog(invalid));
        invalid = entry; invalid.max_bytes = 131073;
        DIALOG_CHECK(!mod.ShowMultilineInputDialog(invalid));
        invalid = entry; invalid.title = nullptr;
        DIALOG_CHECK(!mod.ShowInputDialog(invalid));
        input.Reset(); input.SetActiveDevice(InputDevice::KeyboardMouse);
        CrimsonDialogHandle inputHandle = 0;
        std::thread worker([&] {
            std::string initial = "Hi", title = "Single line";
            auto copied = entry; copied.title = title.c_str(); copied.initial_text = initial.c_str();
            inputHandle = mod.ShowInputDialog(copied);
        });
        worker.join();
        DIALOG_CHECK(inputHandle && registry.GetActiveDialog()->title == "Single line");
        DIALOG_CHECK(render() && input.IsTextEditing() && !overlay.IsOpen());
        auto& editorModel = controller.TestDialogModel();
        DIALOG_CHECK(editorModel.multilineModal.active && !editorModel.editingMultiline && editorModel.Editor().text == "Hi");
        input.HandleWin32Message(nullptr, WM_CHAR, L'中', 0);
        input.HandleWin32Message(nullptr, WM_CHAR, L'x', 0);
        DIALOG_CHECK(render() && editorModel.Editor().text == "Hi中");
        ui::DialogExitTestAccess::Entered(controller);
        DIALOG_CHECK(render() && saveInputFrame(L"single-input-dialog.png"));
        input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_RETURN, 0);
        DIALOG_CHECK(render() && !registry.GetActiveDialog());
        input.HandleWin32Message(nullptr, WM_KEYUP, VK_RETURN, 0);
        overlay.PrepareDialogs();
        DIALOG_CHECK(received.values.size() == 1 && received.values.back() == CRIMSON_DIALOG_YES && received.text == "Hi中" && !received.nullText);
        DIALOG_CHECK(render());
        ui::DialogExitTestAccess::Finish(controller);
        DIALOG_CHECK(render() && !controller.HasDialogVisual());
        overlay.PrepareDialogs();
        DIALOG_CHECK(!input.IsMenuOpen() && !input.IsTextEditing());

        entry.initial_text = "Line 1\r\nLine 2"; entry.max_bytes = 64;
        inputHandle = mod.ShowMultilineInputDialog(entry);
        const auto queued = mod.ShowInputDialog(entry);
        DIALOG_CHECK(inputHandle && queued && render());
        DIALOG_CHECK(editorModel.editingMultiline && editorModel.Editor().text == "Line 1\nLine 2");
        ui::DialogExitTestAccess::Entered(controller);
        DIALOG_CHECK(render() && saveInputFrame(L"multiline-input-dialog.png"));
        input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_RETURN, 0);
        input.HandleWin32Message(nullptr, WM_KEYUP, VK_RETURN, 0);
        DIALOG_CHECK(render() && registry.GetActiveDialog()->handle == inputHandle && editorModel.Editor().text == "Line 1\nLine 2\n");
        input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_TAB, 0);
        DIALOG_CHECK(render() && registry.GetActiveDialog()->handle == queued);
        input.HandleWin32Message(nullptr, WM_KEYUP, VK_TAB, 0);
        overlay.PrepareDialogs();
        DIALOG_CHECK(received.values.size() == 2 && received.text == "Line 1\nLine 2\n");
        DIALOG_CHECK(render()); ui::DialogExitTestAccess::Finish(controller);
        DIALOG_CHECK(render() && !controller.HasDialogVisual());
        DIALOG_CHECK(render() && editorModel.Editor().text == "Line 1 Line 2");
        input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
        DIALOG_CHECK(render() && !registry.GetActiveDialog());
        input.HandleWin32Message(nullptr, WM_KEYUP, VK_ESCAPE, 0);
        overlay.PrepareDialogs();
        DIALOG_CHECK(received.values.size() == 3 && received.values.back() == CRIMSON_DIALOG_NO && received.nullText);
        DIALOG_CHECK(render()); ui::DialogExitTestAccess::Finish(controller);
        DIALOG_CHECK(render() && !controller.HasDialogVisual()); overlay.PrepareDialogs();

        inputHandle = mod.ShowInputDialog(entry);
        DIALOG_CHECK(inputHandle && !other.CloseDialog(inputHandle) && mod.CloseDialog(inputHandle));
        registry.DispatchDialogResults();
        DIALOG_CHECK(received.values.size() == 4 && received.values.back() == CRIMSON_DIALOG_CANCELLED && received.nullText);
        inputHandle = mod.ShowMultilineInputDialog(entry);
        DIALOG_CHECK(inputHandle && mod.CloseDialog(inputHandle) && mod.Unregister());
        registry.DispatchDialogResults();
        DIALOG_CHECK(received.values.size() == 4 && !registry.HasDialogWork() && mod.Register());

        // 输入弹窗点击外部不提交；点击确认键组允许返回空字符串。
        // Outside clicks never submit input dialogs; clicking the confirmation guide can return an empty string.
        entry.initial_text = "";
        inputHandle = mod.ShowInputDialog(entry);
        DIALOG_CHECK(inputHandle && render());
        input.HandleWin32Message(nullptr, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(10,10));
        DIALOG_CHECK(render() && registry.GetActiveDialog()->handle == inputHandle);
        input.HandleWin32Message(nullptr, WM_LBUTTONUP, 0, MAKELPARAM(10,10));
        const auto confirm = editorModel.multilineModal.confirmBtnBounds;
        const auto confirmPosition = MAKELPARAM(int((confirm.left + confirm.right)*.5f), int((confirm.top + confirm.bottom)*.5f));
        input.HandleWin32Message(nullptr, WM_MOUSEMOVE, 0, confirmPosition);
        DIALOG_CHECK(render());
        input.HandleWin32Message(nullptr, WM_LBUTTONDOWN, MK_LBUTTON, confirmPosition);
        DIALOG_CHECK(render() && !registry.GetActiveDialog());
        input.HandleWin32Message(nullptr, WM_LBUTTONUP, 0, confirmPosition);
        DIALOG_CHECK(render()); ui::DialogExitTestAccess::Finish(controller);
        DIALOG_CHECK(render() && !controller.HasDialogVisual()); overlay.PrepareDialogs();
        DIALOG_CHECK(received.values.size() == 5 && received.values.back() == CRIMSON_DIALOG_YES && received.text.empty() && !received.nullText);
        entry.initial_text = "Line 1\nLine 2";

        // [GameHTML] modalmessage.thtml:300：输入弹窗继续共享手柄虚拟键盘和取消动作。
        // [GameHTML] modalmessage.thtml:300: input dialogs continue to share the controller keyboard and cancellation action.
        const auto forceKeyboard = HostConfigStore::Instance().GetSnapshot().force_virtual_keyboard;
        HostConfigStore::Instance().UpdateForceVirtualKeyboard(true);
        input.Reset(); input.SetActiveDevice(InputDevice::Gamepad);
        inputHandle = mod.ShowMultilineInputDialog(entry);
        DIALOG_CHECK(inputHandle && render() && editorModel.virtualKeyboard.active);
        DIALOG_CHECK(editorModel.multilineModal.panelBounds.bottom <= editorModel.virtualKeyboard.panelBounds.top);
        ui::DialogExitTestAccess::Entered(controller);
        DIALOG_CHECK(render() && saveInputFrame(L"multiline-input-gamepad.png"));
        XINPUT_GAMEPAD cancelPad{}; cancelPad.wButtons = XINPUT_GAMEPAD_B;
        input.SetVirtualGamepadState(cancelPad);
        DIALOG_CHECK(render() && !registry.GetActiveDialog());
        input.SetVirtualGamepadState({});
        DIALOG_CHECK(render()); ui::DialogExitTestAccess::Finish(controller);
        DIALOG_CHECK(render() && !controller.HasDialogVisual()); overlay.PrepareDialogs();
        DIALOG_CHECK(received.values.size() == 6 && received.values.back() == CRIMSON_DIALOG_NO);
        HostConfigStore::Instance().UpdateForceVirtualKeyboard(forceKeyboard);
        input.SetActiveDevice(InputDevice::KeyboardMouse);
    }

    // 知识弹窗：原生知识信息面板样式、图片像素复制与单一关闭键组。
    // Knowledge popup: native knowledge information panel style, image pixel copying and one dismissal keyguide.
    {
        const auto closeEnough = [](float a, float b) { return std::fabs(a - b) < 0.75f; };
        std::vector<std::uint8_t> rgba(64u * 48u * 4u);
        for (std::uint32_t y = 0; y < 48; ++y) for (std::uint32_t x = 0; x < 64; ++x) {
            auto* pixel = rgba.data() + (static_cast<std::size_t>(y) * 64u + x) * 4u;
            pixel[0] = static_cast<std::uint8_t>(x * 4u);
            pixel[1] = static_cast<std::uint8_t>(y * 5u);
            pixel[2] = 0x40;
            pixel[3] = 255u;
        }
        CrimsonKnowledgePopupImage image{};
        image.struct_size = sizeof(image);
        image.width = 64; image.height = 48; image.stride_bytes = 64u * 4u;
        image.pixels_rgba8 = rgba.data(); image.byte_count = rgba.size();
        struct KnowledgeResults { std::vector<CrimsonDialogResult> values; } knowledgeResults;
        CrimsonKnowledgePopup popup{};
        popup.struct_size = sizeof(popup);
        popup.category = "Category";
        popup.title = "Knowledge Title";
        popup.message = "Knowledge body text used to verify the native description plaque.";
        popup.close_text = "Dismiss";
        popup.image = &image;
        popup.user_data = &knowledgeResults;
        popup.on_result = [](CrimsonDialogHandle, CrimsonDialogResult value, void* user) {
            static_cast<KnowledgeResults*>(user)->values.push_back(value);
        };
        // 结构大小与必填文本先拒绝，再拒绝越界图片。
        // Struct size and required text are rejected first, followed by out-of-range images.
        auto broken = popup;
        broken.struct_size = sizeof(popup) - 8;
        DIALOG_CHECK(!mod.ShowKnowledgePopup(broken));
        broken = popup; broken.title = nullptr;
        DIALOG_CHECK(!mod.ShowKnowledgePopup(broken));
        broken = popup; broken.message = "";
        DIALOG_CHECK(!mod.ShowKnowledgePopup(broken));
        auto wide = image; wide.width = CRIMSON_KNOWLEDGE_IMAGE_MAX_EDGE + 1u;
        broken = popup; broken.image = &wide;
        DIALOG_CHECK(!mod.ShowKnowledgePopup(broken));
        auto shortPixels = image; shortPixels.byte_count = 16;
        broken = popup; broken.image = &shortPixels;
        DIALOG_CHECK(!mod.ShowKnowledgePopup(broken));
        auto narrowStride = image; narrowStride.stride_bytes = 64u * 4u - 4u;
        broken = popup; broken.image = &narrowStride;
        DIALOG_CHECK(!mod.ShowKnowledgePopup(broken));
        auto wrongImageSize = image; wrongImageSize.struct_size = sizeof(image) - 8;
        broken = popup; broken.image = &wrongImageSize;
        DIALOG_CHECK(!mod.ShowKnowledgePopup(broken));

        const auto knowledge = mod.ShowKnowledgePopup(popup);
        DIALOG_CHECK(knowledge);
        const auto request = registry.GetActiveDialog();
        DIALOG_CHECK(request && request->style == DialogStyle::Knowledge && request->category == "Category");
        DIALOG_CHECK(request->image_width == 64 && request->image_height == 48 && request->image_pixels);
        // 像素按预乘 BGRA 复制：红蓝交换，alpha 255 时数值不变。
        // Pixels are copied as premultiplied BGRA: red and blue swap and alpha 255 keeps the values.
        const auto* copied = request->image_pixels->data() + (static_cast<std::size_t>(1) * 64u + 2u) * 4u;
        DIALOG_CHECK(copied[0] == 0x40 && copied[1] == 5u && copied[2] == 8u && copied[3] == 255u);

        input.SetActiveDevice(InputDevice::KeyboardMouse);
        DIALOG_CHECK(render() && input.IsMenuOpen() && !client.IsMenuOpen());
        const auto& geometry = ui::DialogExitTestAccess::Knowledge(controller);
        DIALOG_CHECK(geometry.hasImage && modal.keyguides.size() == 1);
        DIALOG_CHECK(modal.keyguides[0].action == OverlayAction::BackOrClose && modal.keyguides[0].holdMs == 0);
        DIALOG_CHECK(modal.keyguides[0].label == L"Dismiss");
        // [GameCSS] knowledgepanel2.css:163,171,174,176：330px 图片框、480px 文字列、438px 标题宽、94%+10px 描述牌。
        // [GameCSS] knowledgepanel2.css:163,171,174,176: 330px image box, 480px text column, 438px title width, 94%+10px description plaque.
        // [GameCSS] knowledgepanel2.css:164 use-original-texture-size：64x48 的插图保持自身像素，不放大到 330px 方框。
        // [GameCSS] knowledgepanel2.css:164 use-original-texture-size: the 64x48 illustration keeps its own pixels instead of stretching to the 330px box.
        DIALOG_CHECK(closeEnough(geometry.image.right - geometry.image.left, 64.0f));
        DIALOG_CHECK(closeEnough(geometry.image.bottom - geometry.image.top, 48.0f));
        DIALOG_CHECK(closeEnough(geometry.title.right - geometry.title.left, 418.0f));
        DIALOG_CHECK(closeEnough(geometry.description.right - geometry.description.left, 461.2f));
        DIALOG_CHECK(closeEnough(geometry.panel.right - geometry.panel.left, 560.0f));
        DIALOG_CHECK(geometry.panel.top >= 20.0f && geometry.panel.bottom <= 1080.0f);
        DIALOG_CHECK(geometry.image.left > geometry.panel.left && geometry.image.right < geometry.panel.right);
        // [GameCSS] knowledgepanel2.css:163：水墨底仍是 330px 方框，只比图片左移 5px。
        // [GameCSS] knowledgepanel2.css:163: the ink plate keeps the 330px box and only shifts 5px left of the image.
        DIALOG_CHECK(closeEnough(geometry.imageBox.right - geometry.imageBox.left, 330.0f));
        DIALOG_CHECK(closeEnough(geometry.imageBox.bottom - geometry.imageBox.top, 330.0f));
        DIALOG_CHECK(closeEnough(geometry.image.left - geometry.imageBox.left, 5.0f));
        // [GameCSS] knowledgepanel2.css:163,164：插图与水墨底同顶绘制，没有 330px 时也不再居中。
        // [GameCSS] knowledgepanel2.css:163,164: the illustration shares the ink plate's top edge and no longer centers when it is smaller than 330px.
        DIALOG_CHECK(closeEnough(geometry.image.top - geometry.imageBox.top, 0.0f));
        DIALOG_CHECK(geometry.image.bottom <= geometry.imageBox.bottom);
        DIALOG_CHECK(geometry.category.bottom <= geometry.title.top);
        DIALOG_CHECK(geometry.title.bottom <= geometry.description.top);
        DIALOG_CHECK(geometry.description.bottom < geometry.panel.bottom);

        // 审计渲染：仅在校验开关开启时导出图片，避免测试依赖磁盘。
        // Audit render: images are exported only with the check switch enabled, so tests do not depend on disk writes.
        if (std::getenv("CMM_DUMP_FRAMES")) {
            const auto savePng = [&](const wchar_t* name) {
                const auto directory = std::filesystem::current_path() / L"build";
                std::filesystem::create_directories(directory);
                ComPtr<IWICStream> stream; ComPtr<IWICBitmapEncoder> encoder; ComPtr<IWICBitmapFrameEncode> frame;
                if (!wic || FAILED(wic->CreateStream(&stream))) return;
                if (FAILED(stream->InitializeFromFilename((directory / name).c_str(), GENERIC_WRITE))) return;
                if (FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))) return;
                if (FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) return;
                if (FAILED(encoder->CreateNewFrame(&frame, nullptr))) return;
                if (FAILED(frame->Initialize(nullptr))) return;
                if (FAILED(frame->WriteSource(bitmap.Get(), nullptr))) return;
                frame->Commit(); encoder->Commit();
            };
            ui::DialogExitTestAccess::Entered(controller);
            DIALOG_CHECK(render());
            savePng(L"knowledge-popup-image.png");
            const float imagePanelHeight = geometry.panel.bottom - geometry.panel.top;
            DIALOG_CHECK(registry.CompleteDialog(knowledge, CRIMSON_DIALOG_NO));
            ui::DialogExitTestAccess::Finish(controller);
            DIALOG_CHECK(render());
            // 无图片版本：分类、标题与正文照常绘制，面板高度按文字收缩。
            // Image-less variant: category, title and body still draw and the panel shrinks to the text.
            auto textOnly = popup;
            textOnly.image = nullptr;
            const auto textHandle = mod.ShowKnowledgePopup(textOnly);
            DIALOG_CHECK(textHandle);
            DIALOG_CHECK(render());
            const auto& textGeometry = ui::DialogExitTestAccess::Knowledge(controller);
            DIALOG_CHECK(!textGeometry.hasImage);
            DIALOG_CHECK(textGeometry.image.right == textGeometry.image.left);
            DIALOG_CHECK(textGeometry.panel.bottom - textGeometry.panel.top < imagePanelHeight);
            ui::DialogExitTestAccess::Entered(controller);
            DIALOG_CHECK(render());
            savePng(L"knowledge-popup-no-image.png");
            DIALOG_CHECK(registry.CompleteDialog(textHandle, CRIMSON_DIALOG_NO));
            ui::DialogExitTestAccess::Finish(controller);
            DIALOG_CHECK(render());
            // 真实插图审计帧：CMM_KNOWLEDGE_AUDIT_IMAGE 指向游戏原生知识插图时再出一帧，用真实画面核对观感。
            // Real illustration audit frame: emit one more frame when CMM_KNOWLEDGE_AUDIT_IMAGE names a native knowledge illustration, so the look is judged on real artwork.
            std::size_t auditResults = 2;
            std::vector<std::uint8_t> artworkPixels;
            std::uint32_t artworkWidth = 0, artworkHeight = 0;
            const char* artworkPath = std::getenv("CMM_KNOWLEDGE_AUDIT_IMAGE");
            if (artworkPath && LoadAuditImage(wic.Get(), std::filesystem::path(artworkPath),
                    &artworkPixels, &artworkWidth, &artworkHeight) &&
                artworkWidth <= CRIMSON_KNOWLEDGE_IMAGE_MAX_EDGE &&
                artworkHeight <= CRIMSON_KNOWLEDGE_IMAGE_MAX_EDGE) {
                CrimsonKnowledgePopupImage artwork{};
                artwork.struct_size = sizeof(artwork);
                artwork.width = artworkWidth;
                artwork.height = artworkHeight;
                artwork.stride_bytes = artworkWidth * 4u;
                artwork.pixels_rgba8 = artworkPixels.data();
                artwork.byte_count = artworkPixels.size();
                auto artworkPopup = popup;
                artworkPopup.image = &artwork;
                const auto artworkHandle = mod.ShowKnowledgePopup(artworkPopup);
                DIALOG_CHECK(artworkHandle);
                // 先渲染一帧让弹窗模型接收新请求，再推进入场动画，避免导出透明帧。
                // Render one frame so the dialog model accepts the new request, then finish the entrance animation so no transparent frame is exported.
                DIALOG_CHECK(render());
                ui::DialogExitTestAccess::Entered(controller);
                DIALOG_CHECK(render());
                savePng(L"knowledge-popup-image-native.png");
                DIALOG_CHECK(registry.CompleteDialog(artworkHandle, CRIMSON_DIALOG_NO));
                ui::DialogExitTestAccess::Finish(controller);
                DIALOG_CHECK(render());
                ++auditResults;
            }
            // 审计模式每个弹窗都由程序关闭，结果在准备阶段全部按关闭动作分发。
            // The audit path closes every popup programmatically, so the prepare step dispatches all results as dismissals.
            overlay.PrepareDialogs();
            DIALOG_CHECK(knowledgeResults.values.size() == auditResults);
            for (const auto value : knowledgeResults.values) DIALOG_CHECK(value == CRIMSON_DIALOG_NO);
        } else {
            // 用户关闭路径：Esc 只有关闭动作，结果报告 CRIMSON_DIALOG_NO。
            // User dismissal: Esc only dismisses and reports CRIMSON_DIALOG_NO.
            input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
            DIALOG_CHECK(render() && !registry.GetActiveDialog());
            // 结果在下一帧准备阶段分发，与消息弹窗一致。
            // Results are dispatched during the next frame's prepare step, matching message dialogs.
            DIALOG_CHECK(render());
            DIALOG_CHECK(knowledgeResults.values.size() == 1 && knowledgeResults.values[0] == CRIMSON_DIALOG_NO);
            input.HandleWin32Message(nullptr, WM_KEYUP, VK_ESCAPE, 0);
        }
        ui::DialogExitTestAccess::Finish(controller);
        DIALOG_CHECK(render() && !controller.HasDialogVisual());
        overlay.PrepareDialogs();
        DIALOG_CHECK(!input.IsMenuOpen());
    }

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
    // 透明页面保留导航与模态隔离，清空背景像素；旧入口仍恢复不透明页。
    // Transparent pages retain navigation and modal isolation while clearing backdrop pixels; the old entry restores ordinary pages.
    CrimsonCustomPageOptions pageOptions{};
    pageOptions.struct_size = sizeof(pageOptions);
    pageOptions.flags = CRIMSON_PAGE_TRANSPARENT;
    pageOptions.callbacks = callbacks;
    pageOptions.user_data = &pageInputs;
    auto badPage = pageOptions; badPage.flags = 4;
    DIALOG_CHECK(!mod.OpenPage("transparent", badPage));
    badPage = pageOptions; --badPage.struct_size;
    DIALOG_CHECK(!mod.OpenPage("transparent", badPage));
    DIALOG_CHECK(mod.OpenPage("transparent", pageOptions));
    controller.TestModel().fadeProgress = 1;
    DIALOG_CHECK(render() && registry.GetActiveCustomPage().flags == CRIMSON_PAGE_TRANSPARENT);
    std::uint8_t pixel[4]{};
    WICRect probe{1100,400,1,1};
    DIALOG_CHECK(SUCCEEDED(bitmap->CopyPixels(&probe,4,4,pixel)) && pixel[3] == 0);
    CrimsonInputDialogOptions overlayEntry{};
    overlayEntry.struct_size = sizeof(overlayEntry); overlayEntry.title = "Input over a page";
    DIALOG_CHECK(mod.ShowInputDialog(overlayEntry) && render());
    const auto priorInputs = pageInputs;
    input.HandleWin32Message(nullptr,WM_CHAR,L'A',0);
    DIALOG_CHECK(render() && input.IsTextEditing() && controller.TestDialogModel().Editor().text == "A" && pageInputs == priorInputs);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_ESCAPE,0);
    DIALOG_CHECK(render()); input.HandleWin32Message(nullptr,WM_KEYUP,VK_ESCAPE,0);
    DIALOG_CHECK(render()); ui::DialogExitTestAccess::Finish(controller); DIALOG_CHECK(render());
    overlay.PrepareDialogs();
    DIALOG_CHECK(!input.IsTextEditing() && registry.GetActiveCustomPage().active);
    DIALOG_CHECK(mod.OpenPage("ordinary", callbacks, &pageInputs) && render());
    DIALOG_CHECK(registry.GetActiveCustomPage().flags == CRIMSON_PAGE_DEFAULT);
    DIALOG_CHECK(SUCCEEDED(bitmap->CopyPixels(&probe,4,4,pixel)) && pixel[3] > 0);
    DIALOG_CHECK(mod.ClosePage());

    // 原生第三层使用注册的按钮、文本输入与菜单返回行为。
    // The native third level uses registered buttons, text inputs and the menu's Back action.
    crimson::Mod controls(client, "dialog_controls");
    CrimsonModRegistration controlsRegistration{};
    controlsRegistration.fallback_name = "Page controls";
    controlsRegistration.get_tabs = [](const char*, CrimsonModTabList* out, void*) -> int {
        static const CrimsonModTabDescriptor tabs[] = {{"native", "Native controls"}};
        *out = {tabs, 1};
        return 1;
    };
    controlsRegistration.get_tab_content = [](const char*, const char*, CrimsonModTabContent* out, void*) -> int {
        static const CrimsonModSettingItem items[] = {
            crimson::Button("apply", "Apply", "Apply"), crimson::Text("entry", "Entry", "Draft")};
        static const CrimsonModSection section = [] {
            CrimsonModSection value{};
            value.key = "content";
            value.title = "Contents";
            value.items = items;
            value.item_count = 2;
            return value;
        }();
        *out = {&section, 1};
        return 1;
    };
    DIALOG_CHECK(controls.Register(controlsRegistration));
    DIALOG_CHECK(controls.SetItemFunctionIcon("native", "apply", CRIMSON_FUNCTION_ICON_CONFIRM));
    CrimsonCustomPageOptions nativePage{};
    nativePage.struct_size = sizeof(nativePage);
    nativePage.flags = CRIMSON_PAGE_HOST_CONTROLS;
    DIALOG_CHECK(controls.OpenPage("native", nativePage) && render());
    const auto& nativeModel = controller.GetModelForTests();
    DIALOG_CHECK(nativeModel.hostControlsPage && nativeModel.activeModId == "dialog_controls");
    DIALOG_CHECK(std::any_of(nativeModel.rows.begin(), nativeModel.rows.end(), [](const auto& row) {
        return row.kind == ui::RowKind::Button && row.item.icon && row.item.icon->function == CRIMSON_FUNCTION_ICON_CONFIRM;
    }));
    DIALOG_CHECK(std::any_of(nativeModel.rows.begin(), nativeModel.rows.end(), [](const auto& row) {
        return row.kind == ui::RowKind::Text && row.item.key == "entry";
    }));
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
    DIALOG_CHECK(render() && !registry.GetActiveCustomPage().active);
    input.HandleWin32Message(nullptr, WM_KEYUP, VK_ESCAPE, 0);
    DIALOG_CHECK(render() && !controller.GetModelForTests().hostControlsPage && overlay.IsOpen());
    DIALOG_CHECK(controls.Unregister());
    // 返回键先结束文本编辑再退出页面，排空它留下的事件，避免影响后面的文本编辑器测试
    // Back leaves text editing before it leaves the page, so drain the event it queued before later editor tests run
    input.SetTextEditing(false);
    input.ConsumeTextEditEvents();

    // 直接核对真实渲染结果：背景百分比不改变控件，零值完全透明，半值降低覆盖率。
    // Verify actual rendered backgrounds: zero is transparent and half strength reduces coverage independently of controls.
    const auto savedConfig = HostConfigStore::Instance().GetSnapshot();
    auto backdrop = [&](MenuBackgroundMode mode, unsigned percent) {
        HostConfigStore::Instance().UpdateMenuBackground(mode);
        HostConfigStore::Instance().UpdateMenuBackgroundOpacity(percent);
        ui::RenderContext context{}; context.dc = &target; context.theme = &controller.GetTheme();
        target.BeginDraw(); target.Clear(cmm::gfx::MakeColor(0,0,0,0));
        ui::Widgets::RenderBackdrop(context,1920,1080);
        if (FAILED(target.EndDraw()) || FAILED(bitmap->CopyPixels(&probe,4,4,pixel))) return -1;
        return int(pixel[3]);
    };
    for (const auto mode : {MenuBackgroundMode::Menu, MenuBackgroundMode::Gameplay}) {
        const auto full = backdrop(mode,100), half = backdrop(mode,50), zero = backdrop(mode,0);
        DIALOG_CHECK(full > half && half > 0 && zero == 0);
    }
    HostConfigStore::Instance().UpdateMenuBackground(savedConfig.menu_background);
    HostConfigStore::Instance().UpdateMenuBackgroundOpacity(savedConfig.menu_background_opacity);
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
    target.Reset(); bitmap.Reset(); wic.Reset();
    CoUninitialize();
    std::printf("[PASS] TestModDialogs\n");
    return 0;
}
