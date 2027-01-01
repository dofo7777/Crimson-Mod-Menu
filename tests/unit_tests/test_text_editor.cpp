#include "test_api_access.h"
#include "overlay/cmm_overlay.h"
#include "overlay/cmm_overlay_renderer.h"
#include "overlay/cmm_overlay_input.h"
#include "overlay/cmm_font_loader.h"
#include "overlay/ui/cmm_external_text_editor.h"
#include "mod_discovery/cmm_registry.h"
#include "core/cmm_config.h"
#include "test_gfx_record.h"

#include <cstdio>
#include <cmath>
#include <cstring>
#include <thread>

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
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    // 绘制目标把编辑器绘制折算成实例，区域比较改在记录的实例列表上进行。
    // The drawing target folds editor drawing into instances, so region comparisons run on the record.
    cmm::test::GfxRecord record;
    record.Attach(1920, 1080);
    auto& surface = record.surface;
    using Instance = cmm::rendering::GpuDrawBatch::Instance;
    const auto sameRecords = [](const std::vector<Instance>& left, const std::vector<Instance>& right) {
        return left.size() == right.size() &&
            (left.empty() || std::memcmp(left.data(), right.data(), left.size() * sizeof(Instance)) == 0);
    };
    // 区域实例：只保留与该矩形相交的记录，等价于旧的逐像素窗口比较。
    // Region instances: keep only the records intersecting the rectangle, matching the former pixel window.
    const auto regionInstances = [](const std::vector<Instance>& list, const cmm::rendering::Rect& area) {
        std::vector<Instance> out;
        for (const auto& instance : list)
            if (instance.bounds[2] > area.left && instance.bounds[0] < area.right &&
                instance.bounds[3] > area.top && instance.bounds[1] < area.bottom) out.push_back(instance);
        return out;
    };
    auto& renderer = cmm::OverlayRenderer::Instance();
    auto& input = cmm::OverlayInput::Instance();
    auto& registry = cmm::ModRegistry::Instance();
    registry.Clear(); input.Reset(); input.SetMenuOpen(true); input.SetActiveDevice(cmm::InputDevice::KeyboardMouse);
    EDIT_EXPECT(renderer.Initialize(GetModuleHandleW(nullptr)));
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
    mod.struct_size = sizeof(mod);
    mod.mod_id = "editor_standalone";
    mod.fallback_name = "Independent editor page";
    EDIT_EXPECT(registry.RegisterMod(&mod));
    CrimsonModCustomPageCallbacks callbacks{};
    callbacks.on_enter = [](const char*, void* data) {
        auto& p = *static_cast<Page*>(data);
        ++p.enters;
        p.handle = TestApi().create_text_editor("", 4096, 1);
        TestApi().focus_text_editor(p.handle);
    };
    callbacks.on_render = [](const char*, const CrimsonCustomRenderContext* ctx, void* data) {
        auto& p = *static_cast<Page*>(data);
        if (!p.show) return;
        CrimsonTextEditorStyle style{};
        TestApi().default_text_editor_style(&style);
        if (p.customFont) { style.font_family = L"Segoe UI"; style.font_size = 30; }
        p.flags = TestApi().draw_editor(p.handle, ctx->left, ctx->top,
                                               760, std::min(300.0f, ctx->bottom - ctx->top), &style);
    };
    callbacks.on_exit = [](const char*, void* data) { ++static_cast<Page*>(data)->exits; };
    EDIT_EXPECT(TestApi().open_custom_page(mod.mod_id, "editor", &callbacks, &page));
    // 生产环境中 mod 打开页面会请求打开菜单（RequestOpen）；这里在页面打开后补上同一效果，
    // 页面在菜单关闭时打开、随后菜单打开——与生产顺序一致。
    // Production raises RequestOpen when a mod opens a page; replicate it after the page open so the
    // page was raised while the menu was closed and the menu is open afterwards, matching production order.
    cmm::Overlay::Instance().Open();
    EDIT_EXPECT(page.enters == 0);
    auto render = [&] {
        record.Begin(); surface.Clear({0,0,0,0});
        const bool keep = renderer.RenderFrame(&surface, cmm::ui::ComputeViewportMetrics(1920, 1080), "zho-cn");
        return record.batch.AcceptedAll() && keep;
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
    EDIT_EXPECT(TestApi().set_text_editor_text(page.handle, lines.c_str()));
    cmm::HostConfigStore::Instance().UpdateForceVirtualKeyboard(true);
    EDIT_EXPECT(TestApi().focus_text_editor(page.handle));
    EDIT_EXPECT(render());
    EDIT_EXPECT(input.GetActiveDevice() == cmm::InputDevice::KeyboardMouse);
    EDIT_EXPECT(renderer.Controller().TestModel().virtualKeyboard.active);
    cmm::HostConfigStore::Instance().UpdateForceVirtualKeyboard(false);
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
    EDIT_EXPECT(model.virtualKeyboard.rowCount == 4);
    cmm::HostConfigStore::Instance().UpdateVirtualGamepadOverlay(true);
    EDIT_EXPECT(render());
    const auto savedStyle = cmm::HostConfigStore::Instance().GetSnapshot().gamepad_icon_style;
    cmm::HostConfigStore::Instance().UpdateGamepadIconStyle(cmm::GamepadIconStyle::Xbox);
    EDIT_EXPECT(render() && model.virtualGamepad.buttons.size() == 24);
    cmm::HostConfigStore::Instance().UpdateGamepadIconStyle(cmm::GamepadIconStyle::PlayStation);
    EDIT_EXPECT(render() && model.virtualGamepad.buttons.size() == 25);
    EDIT_EXPECT(model.virtualGamepad.panelBounds.bottom < model.virtualKeyboard.panelBounds.top);
    for (std::size_t i = 0; i < model.virtualGamepad.buttons.size(); ++i) {
        const auto& a = model.virtualGamepad.buttons[i];
        EDIT_EXPECT(a.bounds.left >= model.virtualGamepad.panelBounds.left && a.bounds.right <= model.virtualGamepad.panelBounds.right);
        EDIT_EXPECT(a.bounds.top >= model.virtualGamepad.panelBounds.top && a.bounds.bottom <= model.virtualGamepad.panelBounds.bottom);
        for (std::size_t j = 0; j < i; ++j) {
            const auto& b = model.virtualGamepad.buttons[j];
            EDIT_EXPECT(a.id != b.id);
            EDIT_EXPECT(a.bounds.right <= b.bounds.left || a.bounds.left >= b.bounds.right || a.bounds.bottom <= b.bounds.top || a.bounds.top >= b.bounds.bottom);
        }
    }
    auto clickPad = [&](cmm::ui::VirtualPadButtonId id) {
        for (const auto& button : model.virtualGamepad.buttons) if (button.id == id) {
            const auto position = MAKELPARAM(static_cast<int>((button.bounds.left + button.bounds.right) / 2), static_cast<int>((button.bounds.top + button.bounds.bottom) / 2));
            input.HandleWin32Message(nullptr, WM_LBUTTONDOWN, MK_LBUTTON, position);
            if (!render()) return false;
            input.HandleWin32Message(nullptr, WM_LBUTTONUP, 0, position);
            return render();
        }
        return false;
    };
    EDIT_EXPECT(clickPad(cmm::ui::VirtualPadButtonId::Touchpad));
    cmm::HostConfigStore::Instance().UpdateGamepadIconStyle(savedStyle);
    EDIT_EXPECT(render());
    EDIT_EXPECT(clickPad(cmm::ui::VirtualPadButtonId::RB));
    EDIT_EXPECT(model.virtualKeyboard.symbolsOn && input.GetActiveDevice() == cmm::InputDevice::Gamepad);
    EDIT_EXPECT(clickPad(cmm::ui::VirtualPadButtonId::LB));
    EDIT_EXPECT(!model.virtualKeyboard.symbolsOn);
    model.virtualKeyboard.selectedRow = 0; model.virtualKeyboard.selectedCol = 1;
    EDIT_EXPECT(clickPad(cmm::ui::VirtualPadButtonId::LeftStickRight));
    EDIT_EXPECT(model.virtualKeyboard.selectedCol == 2);
    const auto oldText = field->editor.text;
    EDIT_EXPECT(clickPad(cmm::ui::VirtualPadButtonId::RS));
    EDIT_EXPECT(field->editor.text == oldText + "2");
    EDIT_EXPECT(clickPad(cmm::ui::VirtualPadButtonId::X));
    EDIT_EXPECT(field->editor.text == oldText);
    cmm::HostConfigStore::Instance().UpdateVirtualGamepadOverlay(false);
    EDIT_EXPECT(render());
    for (const auto& key : model.virtualKeyboard.keys) {
        EDIT_EXPECT(key.kind != cmm::ui::VirtualKeyKind::SelectAll && key.kind != cmm::ui::VirtualKeyKind::Copy);
    }
    auto clickKey = [&](cmm::ui::VirtualKeyKind kind, const std::string& text = std::string()) {
        for (const auto& key : model.virtualKeyboard.keys) if (key.kind == kind && (text.empty() || key.insertText == text)) {
            const auto position = MAKELPARAM(static_cast<int>((key.bounds.left + key.bounds.right) / 2), static_cast<int>((key.bounds.top + key.bounds.bottom) / 2));
            input.HandleWin32Message(nullptr, WM_LBUTTONDOWN, MK_LBUTTON, position);
            if (!render()) return false;
            input.HandleWin32Message(nullptr, WM_LBUTTONUP, 0, position);
            return render();
        }
        return false;
    };
    EDIT_EXPECT(clickKey(cmm::ui::VirtualKeyKind::Control));
    EDIT_EXPECT(model.virtualKeyboard.controlOn);
    EDIT_EXPECT(clickKey(cmm::ui::VirtualKeyKind::Char, "a"));
    EDIT_EXPECT(field->editor.SelectedText() == field->editor.text && !model.virtualKeyboard.controlOn);
    EDIT_EXPECT(clickKey(cmm::ui::VirtualKeyKind::Char, "q"));
    EDIT_EXPECT(field->editor.text == "q");
    EDIT_EXPECT(clickKey(cmm::ui::VirtualKeyKind::Control));
    EDIT_EXPECT(clickKey(cmm::ui::VirtualKeyKind::Char, "z"));
    EDIT_EXPECT(field->editor.text == lines);
    cmm::ImeCandidateSnapshot candidates{};
    candidates.visible = true; candidates.pageStart = 9; candidates.selectedInPage = 1;
    candidates.totalCount = 27; candidates.pageIndex = 1; candidates.pageCount = 3;
    candidates.candidates = {"你好", "拟好", "你号", "你", "呢", "年", "内", "泥", "倪"};
    cmm::TsfImeManager::Instance().SetImmFallbackSnapshot(candidates);
    EDIT_EXPECT(render());
    EDIT_EXPECT(model.virtualKeyboard.candidatesVisible && model.virtualKeyboard.rowCount == 5);
    unsigned candidateKeys = 0;
    for (const auto& key : model.virtualKeyboard.keys) {
        if (key.kind == cmm::ui::VirtualKeyKind::Candidate) {
            ++candidateKeys;
            EDIT_EXPECT(key.candidateIndex >= 9 && key.candidateIndex < 18);
        }
        if (key.kind == cmm::ui::VirtualKeyKind::Space) EDIT_EXPECT(key.label != L"拟好");
        if (key.kind == cmm::ui::VirtualKeyKind::PreviousCandidatePage || key.kind == cmm::ui::VirtualKeyKind::NextCandidatePage) EDIT_EXPECT(key.label.empty());
    }
    EDIT_EXPECT(candidateKeys == 9);
    cmm::rendering::Rect pageKeyBounds{};
    for (const auto& key : model.virtualKeyboard.keys)
        if (key.kind == cmm::ui::VirtualKeyKind::PreviousCandidatePage) pageKeyBounds = key.bounds;
    const auto keyboardPaging = regionInstances(record.Instances(), pageKeyBounds);
    input.SetActiveDevice(cmm::InputDevice::Gamepad);
    EDIT_EXPECT(render());
    EDIT_EXPECT(!sameRecords(keyboardPaging, regionInstances(record.Instances(), pageKeyBounds)));
    // 首项长词可以独占候选容器，但仍为两侧翻页键及间距保留完整空间。
    // A long first candidate can occupy the candidate container while reserving both paging buttons and gaps in full.
    candidates.candidates={std::string(400,'W'),"short","i"};candidates.selectedInPage=0;
    cmm::TsfImeManager::Instance().SetImmFallbackSnapshot(candidates);
    EDIT_EXPECT(render());
    candidateKeys=0;
    cmm::rendering::Rect longCandidate{}, previousPage{}, nextPage{};
    for (const auto& key : model.virtualKeyboard.keys) {
        if (key.kind==cmm::ui::VirtualKeyKind::Candidate) { ++candidateKeys;longCandidate=key.bounds; }
        if (key.kind==cmm::ui::VirtualKeyKind::PreviousCandidatePage) previousPage=key.bounds;
        if (key.kind==cmm::ui::VirtualKeyKind::NextCandidatePage) nextPage=key.bounds;
    }
    EDIT_EXPECT(candidateKeys==1 && longCandidate.right-longCandidate.left>1000);
    EDIT_EXPECT(longCandidate.left==previousPage.right+8 && longCandidate.right==nextPage.left-8);
    float keyboardLeft=1920, keyboardRight=0;
    for (const auto& key : model.virtualKeyboard.keys) if (key.row==0) {
        keyboardLeft=std::min(keyboardLeft,key.bounds.left);keyboardRight=std::max(keyboardRight,key.bounds.right);
    }
    EDIT_EXPECT(previousPage.left==keyboardLeft && std::fabs(nextPage.right-keyboardRight)<1);
    candidates.candidates={"i","a much longer candidate","short"};
    cmm::TsfImeManager::Instance().SetImmFallbackSnapshot(candidates);
    EDIT_EXPECT(render());
    std::vector<float> widths;
    for (const auto& key : model.virtualKeyboard.keys)
        if (key.kind==cmm::ui::VirtualKeyKind::Candidate) widths.push_back(key.bounds.right-key.bounds.left);
    EDIT_EXPECT(widths.size()==3 && widths[0]<widths[1] && widths[2]<widths[1]);
    // 短词保留不同字宽，并共享全部剩余空间，最后一项必须贴齐右侧翻页键前的边界。
    // Short words retain different text widths while sharing all spare space; the final item must reach the boundary before the next-page key.
    float filledWidth = 16.0f;
    for (const float width : widths) filledWidth += width;
    EDIT_EXPECT(std::fabs(filledWidth - (nextPage.left - previousPage.right - 16.0f)) < .01f);
    // 短原生页的后续候选应填满可用空间，下一页从最后可见项之后开始，不能跳过被裁掉的词。
    // Continuation candidates from short native pages fill available space, and paging resumes after the last visible entry without skipping clipped words.
    candidates.expanded = true; candidates.pageStart = 23; candidates.totalCount = 120;
    candidates.candidates.assign(64, "候选");
    cmm::TsfImeManager::Instance().SetImmFallbackSnapshot(candidates);
    EDIT_EXPECT(render());
    candidateKeys = 0;
    std::uint32_t lastCandidate = 0, nextCandidate = 0;
    for (const auto& key : model.virtualKeyboard.keys) {
        if (key.kind == cmm::ui::VirtualKeyKind::Candidate) {
            EDIT_EXPECT(key.candidateIndex == candidates.pageStart + candidateKeys++);
            lastCandidate = key.candidateIndex;
        }
        if (key.kind == cmm::ui::VirtualKeyKind::NextCandidatePage) nextCandidate = key.candidateIndex;
    }
    EDIT_EXPECT(candidateKeys > 9 && candidateKeys < 64 && nextCandidate == lastCandidate + 1);
    cmm::TsfImeManager::Instance().ClearSnapshot();
    model.virtualKeyboard.active = false;
    page.show = false;
    EDIT_EXPECT(render()); EDIT_EXPECT(!input.IsTextEditing());
    page.show = true;
    TestApi().destroy_text_editor(page.handle);
    page.handle = TestApi().create_text_editor(std::string(400, 'W').c_str(), 4096, 0);
    field = cmm::ui::FindTextEditor(page.handle);
    EDIT_EXPECT(TestApi().focus_text_editor(page.handle));
    EDIT_EXPECT(render()); EDIT_EXPECT(field->scroll.maxX > 0 && field->scroll.x > 0);
    input.HandleWin32Message(nullptr, WM_MOUSEMOVE, 0, MAKELPARAM(300, 220));
    input.HandleWin32Message(nullptr, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
    EDIT_EXPECT(render());
    const float horizontalScroll = field->scroll.x;
    EDIT_EXPECT(horizontalScroll < field->scroll.maxX);
    EDIT_EXPECT(render()); EDIT_EXPECT(field->scroll.x == horizontalScroll);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_HOME, 0);
    EDIT_EXPECT(render()); EDIT_EXPECT(field->scroll.x == 0);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_TAB, 0);
    EDIT_EXPECT(render()); EDIT_EXPECT(!input.IsTextEditing());
    // 页面在菜单关闭时由 mod 打开：Esc 直接请求关闭整个菜单回游戏；页面延迟到淡出结束才关闭，
    // 淡出期间继续渲染页面自身，不闪烁模组列表。
    // Page raised by the mod while the menu was closed: Esc requests closing the whole menu straight to
    // the game; the page closes only when the fade-out completes and renders itself meanwhile.
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
    EDIT_EXPECT(!render());
    EDIT_EXPECT(registry.GetActiveCustomPage().active && page.exits == 0);
    cmm::Overlay::Instance().Close();
    renderer.Controller().TestModel().fadeProgress = 0.0f;
    EDIT_EXPECT(!render());
    EDIT_EXPECT(!registry.GetActiveCustomPage().active && page.exits == 1);
    cmm::Overlay::Instance().Open();
    TestApi().destroy_text_editor(page.handle);
    std::thread openPage([&] { TestApi().open_custom_page(mod.mod_id, "worker-page", &callbacks, &page); });
    openPage.join();
    EDIT_EXPECT(page.enters == 1);
    EDIT_EXPECT(render()); EDIT_EXPECT(page.enters == 2);
    std::thread closePage([&] { TestApi().close_custom_page(mod.mod_id); });
    closePage.join();
    EDIT_EXPECT(page.exits == 1);
    EDIT_EXPECT(render()); EDIT_EXPECT(page.exits == 2);
    // 叠加确认窗不能重启底层弹窗动画或重复加深全屏遮罩。
    // A stacked confirmation must neither restart the lower modal nor compound full-screen dimming.
    // 固定已经完成的菜单淡入，避免两次采样受实际渲染耗时影响。
    // Finish the menu fade before comparing two samples taken at different wall times.
    model.fadeProgress = 1.0f;
    model.search.active = true;
    EDIT_EXPECT(render());
    model.animModalStartTicks[3] = GetTickCount64() - 1000;
    EDIT_EXPECT(render());
    // 遮罩处的实例列表必须逐字节一致：叠加上层确认窗不能加深下层遮罩。
    // The instance list at the dimming point must stay byte-identical: a stacked confirmation must not deepen it.
    const auto recordsAt = [](const std::vector<Instance>& list, float x, float y) {
        std::vector<Instance> out;
        for (const auto& instance : list)
            if (instance.bounds[0] <= x && instance.bounds[2] >= x &&
                instance.bounds[1] <= y && instance.bounds[3] >= y) out.push_back(instance);
        return out;
    };
    const auto dimRecords = recordsAt(record.Instances(), 10.0f, 10.0f);
    EDIT_EXPECT(!dimRecords.empty());
    const auto lowerStart = model.animModalStartTicks[3];
    model.confirmModal.active = true;
    EDIT_EXPECT(render());
    EDIT_EXPECT(model.animModalStartTicks[3] == lowerStart);
    const auto stackedRecords = recordsAt(record.Instances(), 10.0f, 10.0f);
    if (!sameRecords(stackedRecords, dimRecords)) {
        // 打印首个不一致的遮罩实例，区分“叠加确认窗加深下层遮罩”的产品变化与记录格式变化。
        // Print the first differing dim instance to separate a product change that deepens the lower dim from a
        // recording format change, without a rebuild.
        std::printf("[EDITOR] dim records before=%zu after=%zu\n", dimRecords.size(), stackedRecords.size());
        const size_t n = (std::min)(dimRecords.size(), stackedRecords.size());
        for (size_t i = 0; i < n; ++i) {
            const auto& a = dimRecords[i];
            const auto& b = stackedRecords[i];
            if (std::memcmp(&a, &b, sizeof(Instance)) == 0) continue;
            std::printf("[EDITOR] first diff index=%zu before bounds=%g,%g,%g,%g color=%g,%g,%g,%g\n",
                        i, a.bounds[0], a.bounds[1], a.bounds[2], a.bounds[3],
                        a.color[0], a.color[1], a.color[2], a.color[3]);
            std::printf("[EDITOR] first diff index=%zu after  bounds=%g,%g,%g,%g color=%g,%g,%g,%g\n",
                        i, b.bounds[0], b.bounds[1], b.bounds[2], b.bounds[3],
                        b.color[0], b.color[1], b.color[2], b.color[3]);
            break;
        }
    }
    EDIT_EXPECT(sameRecords(stackedRecords, dimRecords));
    model.confirmModal.active = false;
    EDIT_EXPECT(render());
    EDIT_EXPECT(model.animModalStartTicks[3] == lowerStart);
    model.search.active = false;
    TestApi().destroy_text_editor(page.handle);
    EDIT_EXPECT(TestApi().get_text_editor_text(page.handle, nullptr, 0) == 0);
    field.reset();
    renderer.Release(); registry.Clear(); input.SetMenuOpen(false);
    CoUninitialize();
    std::printf("[PASS] TestExternalTextEditorRendering\n");
    return 0;
}
