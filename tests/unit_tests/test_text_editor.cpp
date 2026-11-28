#include "crimson_mod_menu_api.h"
#include "overlay/cmm_overlay_renderer.h"
#include "overlay/cmm_overlay_input.h"
#include "overlay/cmm_font_loader.h"
#include "overlay/ui/cmm_external_text_editor.h"
#include "mod_discovery/cmm_registry.h"
#include <wrl/client.h>
#include <cstdio>
#include <fstream>

#define EDIT_EXPECT(condition) do { if (!(condition)) { std::printf("[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #condition); return 1; } } while (false)

int TestUnifiedTextEditor() {
    using cmm::ui::TextEditor;
    TextEditor e;
    EDIT_EXPECT(e.Insert("hello 世界", 64, false));
    e.BeginSelection(2, 2, false);
    EDIT_EXPECT(e.SelectedText() == "hello");
    EDIT_EXPECT(!e.Insert("😀", 3, false));
    EDIT_EXPECT(e.text == "hello 世界" && e.SelectedText() == "hello");
    EDIT_EXPECT(e.Insert("ABCD", 10, false));
    EDIT_EXPECT(e.text == "ABC 世界");
    e.Undo(); EDIT_EXPECT(e.text == "hello 世界" && e.SelectedText() == "hello");
    e.Redo(); EDIT_EXPECT(e.text == "ABC 世界");
    e.MoveTo(e.text.size());
    e.Erase(true); EDIT_EXPECT(e.text == "ABC 世");
    e = {};
    e.Insert("e\xcc\x81👩‍💻🇨🇳", 64, false);
    e.Erase(true); EDIT_EXPECT(e.text == "e\xcc\x81👩‍💻");
    e.Erase(true); EDIT_EXPECT(e.text == "e\xcc\x81");
    e.Erase(true); EDIT_EXPECT(e.text.empty());
    e.Insert("one\r\ntwo\rthree\tfour", 128, true);
    EDIT_EXPECT(e.text == "one\ntwo\nthree four");
    e.BeginSelection(5, 3, false); EDIT_EXPECT(e.SelectedText() == "two\n");
    e.DragSelection(1); EDIT_EXPECT(e.SelectedText() == "one\ntwo\n");
    e.MoveHorizontal(false, false, false); EDIT_EXPECT(!e.HasSelection() && e.caret == 8);
    e.MoveHorizontal(false, true, true); EDIT_EXPECT(e.SelectedText() == "three ");
    e.MoveTo(0); e.BeginSelection(1, 1, true); EDIT_EXPECT(e.SelectedText() == "o");
    e.SelectAll(); e.Insert("A\r\nB\rC\tD", 128, false); EDIT_EXPECT(e.text == "A B C D");

    auto& input = cmm::OverlayInput::Instance();
    input.Reset(); input.SetTextEditing(true);
    input.HandleWin32Message(nullptr, WM_CHAR, L'A', 0);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_BACK, 0);
    input.HandleWin32Message(nullptr, WM_CHAR, 0xd83d, 0);
    input.HandleWin32Message(nullptr, WM_CHAR, 0xde00, 0);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_RETURN, 0);
    const auto events = input.ConsumeTextEditEvents();
    EDIT_EXPECT(events.keyEvents.size() == 4);
    EDIT_EXPECT(events.keyEvents[0].text == "A");
    EDIT_EXPECT(events.keyEvents[1].action == cmm::TextKeyAction::Backspace);
    EDIT_EXPECT(events.keyEvents[2].text == "😀");
    EDIT_EXPECT(events.keyEvents[3].action == cmm::TextKeyAction::Confirm);
    input.SetTextEditing(false);
    input.Reset();
    for (unsigned count = 1; count <= 3; ++count) {
        input.HandleWin32Message(nullptr, count == 2 ? WM_LBUTTONDBLCLK : WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(40, 40));
        EDIT_EXPECT(input.GetMouseStateAndClearEvents().clickCount == count);
        input.HandleWin32Message(nullptr, WM_LBUTTONUP, 0, MAKELPARAM(40, 40));
    }
    cmm::ui::TextScroll scroll;
    scroll.viewport = {0,0,200,100}; scroll.vertical = true; scroll.maxY = 400;
    scroll.UpdateBar(); scroll.dragOffset = 0; scroll.Drag(100);
    EDIT_EXPECT(scroll.y == 400 && scroll.thumb.bottom == 100);
    scroll.Drag(-20); EDIT_EXPECT(scroll.y == 0);
    std::printf("[PASS] TestUnifiedTextEditor\n");
    return 0;
}

int TestExternalTextEditorRendering() {
    using Microsoft::WRL::ComPtr;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<ID2D1Factory> d2d;
    ComPtr<IDWriteFactory> dwrite;
    ComPtr<ID2D1DCRenderTarget> target;
    EDIT_EXPECT(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, reinterpret_cast<void**>(d2d.GetAddressOf()))));
    EDIT_EXPECT(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))));
    HDC dc = CreateCompatibleDC(nullptr);
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), 1920, -1080, 1, 32, BI_RGB};
    void* pixels = nullptr;
    HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    auto oldBitmap = SelectObject(dc, bitmap);
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    EDIT_EXPECT(SUCCEEDED(d2d->CreateDCRenderTarget(&props, &target)));
    RECT rect{0,0,1920,1080};
    EDIT_EXPECT(SUCCEEDED(target->BindDC(dc, &rect)));
    auto& renderer = cmm::OverlayRenderer::Instance();
    auto& input = cmm::OverlayInput::Instance();
    auto& registry = cmm::ModRegistry::Instance();
    registry.Clear(); input.Reset(); input.SetMenuOpen(true); input.SetActiveDevice(cmm::InputDevice::KeyboardMouse);
    EDIT_EXPECT(renderer.Initialize(target.Get(), dwrite.Get(), GetModuleHandleW(nullptr)));
    renderer.NotifyOpened();
    struct Page {
        CrimsonTextEditorHandle handle = 0;
        uint32_t flags = 0;
        int enters = 0, exits = 0;
        bool show = true;
        bool customFont = false;
    } page;
    CrimsonModRegistration mod{};
    mod.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    mod.mod_id = "editor_standalone";
    mod.fallback_name = "Independent editor page";
    EDIT_EXPECT(registry.RegisterMod(&mod));
    CrimsonModCustomPageCallbacks callbacks{};
    callbacks.on_enter = [](const char*, void* data) {
        auto& p = *static_cast<Page*>(data);
        ++p.enters;
        p.handle = CrimsonModMenu_CreateTextEditor("", 4096, 1);
        CrimsonModMenu_FocusTextEditor(p.handle);
    };
    callbacks.on_render = [](const char*, const CrimsonCustomRenderContext* ctx, void* data) {
        auto& p = *static_cast<Page*>(data);
        if (!p.show) return;
        CrimsonTextEditorStyle style{};
        CrimsonModMenu_DefaultTextEditorStyle(&style);
        if (p.customFont) { style.font_family = L"Segoe UI"; style.font_size = 30; }
        p.flags = CrimsonModMenu_DrawTextEditor(p.handle, ctx->d2d1_render_target, ctx->left, ctx->top,
                                               760, std::min(300.0f, ctx->bottom - ctx->top), &style);
    };
    callbacks.on_exit = [](const char*, void* data) { ++static_cast<Page*>(data)->exits; };
    EDIT_EXPECT(CrimsonModMenu_OpenCustomPage(mod.mod_id, "editor", &callbacks, &page));
    EDIT_EXPECT(page.enters == 0);
    auto render = [&] {
        target->BeginDraw(); target->Clear(D2D1::ColorF(0,0,0,0));
        const bool keep = renderer.RenderFrame(target.Get(), 1920, 1080, "zho-cn");
        return SUCCEEDED(target->EndDraw()) && keep;
    };
    EDIT_EXPECT(render());
    EDIT_EXPECT(page.enters == 1 && (page.flags & CRIMSON_EDITOR_FOCUSED));
    auto field = cmm::ui::FindTextEditor(page.handle);
    EDIT_EXPECT(field && field->format && !field->resolvedFamily.empty());
    input.HandleWin32Message(nullptr, WM_CHAR, L'A', 0);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_BACK, 0);
    input.HandleWin32Message(nullptr, WM_CHAR, L'中', 0);
    input.HandleWin32Message(nullptr, WM_CHAR, 0xd83d, 0);
    input.HandleWin32Message(nullptr, WM_CHAR, 0xde00, 0);
    EDIT_EXPECT(render());
    EDIT_EXPECT(field->editor.text == "中😀" && (page.flags & CRIMSON_EDITOR_CHANGED));
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_TAB, 0);
    EDIT_EXPECT(render());
    EDIT_EXPECT(page.flags & CRIMSON_EDITOR_COMMITTED);
    EDIT_EXPECT(!input.IsTextEditing());
    page.customFont = true;
    std::string lines;
    for (int i = 0; i < 40; ++i) lines += "文本编辑器 scrolling line\n";
    EDIT_EXPECT(CrimsonModMenu_SetTextEditorText(page.handle, lines.c_str()));
    EDIT_EXPECT(CrimsonModMenu_FocusTextEditor(page.handle));
    EDIT_EXPECT(render());
    EDIT_EXPECT(field->resolvedFamily == L"Segoe UI" && field->format->GetFontSize() == 30);
    EDIT_EXPECT(field->scroll.maxY > 0 && field->scroll.y > 0);
    input.HandleWin32Message(nullptr, WM_MOUSEMOVE, 0, MAKELPARAM(300, 220));
    input.HandleWin32Message(nullptr, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
    EDIT_EXPECT(render());
    const float userScroll = field->scroll.y;
    EDIT_EXPECT(userScroll < field->scroll.maxY);
    EDIT_EXPECT(render()); EDIT_EXPECT(field->scroll.y == userScroll);
    const auto track = field->scroll.track;
    input.HandleWin32Message(nullptr, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(static_cast<int>(track.left + 5), static_cast<int>(track.top + 1)));
    EDIT_EXPECT(render());
    input.HandleWin32Message(nullptr, WM_LBUTTONUP, 0, MAKELPARAM(300, 220));
    EDIT_EXPECT(render()); EDIT_EXPECT(field->scroll.y == 0);
    // [GameCSS] gamecommon.css:9 .fit-all：全宽贴底键盘与可用内容区域之间不应重叠。
    // [GameCSS] gamecommon.css:9 .fit-all: the full-width dock must not overlap the available content area.
    auto& model = renderer.Controller().TestModel();
    model.virtualKeyboard.active = true;
    model.fadeProgress = 1;
    EDIT_EXPECT(render());
    EDIT_EXPECT(model.virtualKeyboard.panelBounds.left == 0 && model.virtualKeyboard.panelBounds.right == 1920);
    EDIT_EXPECT(model.virtualKeyboard.panelBounds.bottom == 1080);
    EDIT_EXPECT(field->bounds.bottom < model.virtualKeyboard.panelBounds.top);
    for (const auto& key : model.virtualKeyboard.keys) {
        EDIT_EXPECT(key.bounds.left >= model.virtualKeyboard.panelBounds.left && key.bounds.right <= model.virtualKeyboard.panelBounds.right);
        EDIT_EXPECT(key.bounds.top >= model.virtualKeyboard.panelBounds.top && key.bounds.bottom <= model.virtualKeyboard.panelBounds.bottom);
    }
    {
        BITMAPFILEHEADER file{};
        file.bfType = 0x4d42; file.bfOffBits = sizeof(file) + sizeof(BITMAPINFOHEADER);
        file.bfSize = file.bfOffBits + 1920 * 1080 * 4;
        std::ofstream image("build/text-editor-keyboard.bmp", std::ios::binary);
        image.write(reinterpret_cast<const char*>(&file), sizeof(file));
        image.write(reinterpret_cast<const char*>(&info.bmiHeader), sizeof(BITMAPINFOHEADER));
        image.write(static_cast<const char*>(pixels), 1920 * 1080 * 4);
    }
    model.virtualKeyboard.active = false;
    page.show = false;
    EDIT_EXPECT(render()); EDIT_EXPECT(!input.IsTextEditing());
    page.show = true;
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
    EDIT_EXPECT(render()); EDIT_EXPECT(!registry.GetActiveCustomPage().active && page.exits == 1);
    // 叠加确认窗不能重启底层弹窗动画或重复加深全屏遮罩。
    // A stacked confirmation must neither restart the lower modal nor compound full-screen dimming.
    model.search.active = true;
    EDIT_EXPECT(render());
    model.animModalStartTicks[3] = GetTickCount64() - 1000;
    EDIT_EXPECT(render());
    const auto dimPixel = static_cast<const uint32_t*>(pixels)[10 * 1920 + 10];
    const auto lowerStart = model.animModalStartTicks[3];
    model.confirmModal.active = true;
    EDIT_EXPECT(render());
    EDIT_EXPECT(model.animModalStartTicks[3] == lowerStart);
    EDIT_EXPECT(static_cast<const uint32_t*>(pixels)[10 * 1920 + 10] == dimPixel);
    model.confirmModal.active = false;
    EDIT_EXPECT(render());
    EDIT_EXPECT(model.animModalStartTicks[3] == lowerStart);
    model.search.active = false;
    CrimsonModMenu_DestroyTextEditor(page.handle);
    EDIT_EXPECT(CrimsonModMenu_GetTextEditorText(page.handle, nullptr, 0) == 0);
    field.reset();
    renderer.Release(); registry.Clear(); input.SetMenuOpen(false);
    target.Reset(); dwrite.Reset(); d2d.Reset();
    SelectObject(dc, oldBitmap); DeleteObject(bitmap); DeleteDC(dc);
    CoUninitialize();
    std::printf("[PASS] TestExternalTextEditorRendering\n");
    return 0;
}
