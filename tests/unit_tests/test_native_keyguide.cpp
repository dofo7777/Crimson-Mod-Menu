#include "test_gfx_record.h"
#include "cmm_headless_render.h"
#include "overlay/ui/cmm_ui_controller.h"
#include "overlay/ui/cmm_ui_native_motion.h"
#include "overlay/ui/cmm_ui_native_opacity.h"
#include "overlay/cmm_ime_candidates.h"
#include "overlay/cmm_overlay_assets.h"
#include "overlay/cmm_font_loader.h"
#include "overlay/cmm_system_fonts.h"
#include "overlay/cmm_key_icons.h"
#include "overlay/ui/cmm_ui_widgets.h"
#include "crimson_mod_menu.hpp"

#include <wrl/client.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <filesystem>
#include <chrono>

namespace cmm::ui {
struct NativeInputTestAccess {
    static void Frame(UiController& c, ULONGLONG now) {
        auto actions = OverlayInput::Instance().ConsumePendingActions();
        MouseState mouse{};
        if (c.ProcessTabActions(actions, mouse, now)) actions.clear();
        c.ProcessHoldInputs(actions, mouse, now);
        c.ProcessInputs(ComputeViewportMetrics(1920,1080), actions, mouse, "eng");
    }
    static void Edit(UiController& c, const MouseState& mouse) { c.ProcessTextEditInput(ComputeViewportMetrics(320,200),{},mouse); }
    static void Key(UiController& c, VirtualKeyKind kind) { VirtualKeyCell key{}; key.kind=kind; c.ActivateVirtualKey(key,1024); }
    static UiModel& Model(UiController& c) { return c.m_model; }
    static const KeyguidePress& Press(const UiController& c) { return c.m_guidePress; }
    static void Mouse(UiController& c, const MouseState& m) { c.ProcessInputs(ComputeViewportMetrics(1920,1080),{},m,"eng"); }
    static void Process(UiController& c, std::vector<OverlayAction>& a, MouseState& m, ULONGLONG t) { c.ProcessHoldInputs(a,m,t); }
    static void Search(UiController& c) { c.OpenSearchModal(); }
    static void Layout(UiController& c, InputDevice dev) { c.ComputeLayout(ComputeViewportMetrics(1920,1080),dev,"eng"); }
    static void SyncPage(UiController& c, const ActiveCustomPage& page) { c.SyncHostControlsPage(page,"eng"); }
    static void Theme(UiController& c, gfx::Surface* dc) { c.m_theme.EnsureResources(dc,GetModuleHandleW(nullptr),"eng"); }
    static void SearchInput(UiController& c, std::vector<OverlayAction> a={}, MouseState m={}) { c.ProcessTextEditInput(ComputeViewportMetrics(1920,1080),a,m); }
    static const UiModel* Exit(UiController& c, unsigned id) { return c.m_modalExits[id].model.get(); }
    static void Close(UiController& c, unsigned id) {
        if (id==1) c.ExecuteSavePromptChoice(2);
        if (id==2) c.ExecuteConfirmModalChoice(1);
        if (id==3 || id==4) c.CancelTextEdit();
        if (id==5) c.CloseFileBrowser();
    }
    static void Expire(UiController& c) { for (auto& exit : c.m_modalExits) exit.started=GetTickCount64()-151; }
    static void SetClock(UiController& c, ULONGLONG (*clock)()) { c.m_clockForTests = clock; }
    static bool SelectTab(UiController& c, const std::string& modId, const std::string& tabKey) {
        return c.SelectPageTab(modId, tabKey, "eng");
    }
    static void ReturnToList(UiController& c) { c.ReturnToModListDirect(); }
    static bool TabHeaderAnimActive(const UiController& c) { return c.m_tabHeaderAnimActive; }
};
}

// [GameHTML] settingsview.html:217-224：真实手柄输入经过长按与设置回调，验证 A 应用不改变侧向选项。
// [GameHTML] settingsview.html:217-224: exercise real gamepad input through holds and setting callbacks to verify A applies without changing side selections.
int TestGamepadApply() {
    using namespace cmm;
    using namespace cmm::ui;
#define APPLY_CHECK(x) do { if (!(x)) { std::fprintf(stderr,"Gamepad apply failed at %d: %s\n",__LINE__,#x); return 1; } } while (false)
    auto& input = OverlayInput::Instance();
    auto& registry = ModRegistry::Instance();
    auto& config = HostConfigStore::Instance();
    struct Probe { int changes = 0, saves = 0, actions = 0; std::vector<double> saved; } probe;
    struct Restore {
        bool autoSave;
        ~Restore() {
            OverlayInput::Instance().Reset();
            ModRegistry::Instance().Clear();
            HostConfigStore::Instance().UpdateAutoSave(autoSave);
        }
    } restore{config.GetSnapshot().auto_save};
    config.UpdateAutoSave(false);
    input.Reset(); input.SetMenuOpen(true); registry.Clear();
    CrimsonModRegistration reg{};
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.struct_size = sizeof(reg);
    reg.mod_id = "gamepad_apply"; reg.fallback_name = "Gamepad Apply"; reg.user_data = &probe;
    reg.get_tabs = [](const char*, CrimsonModTabList* out, void*) -> int {
        static CrimsonModTabDescriptor tabs[] = {{"settings", "Settings"}};
        out->tabs = tabs; out->tab_count = 1; return 1;
    };
    reg.get_tab_content = [](const char*, const char*, CrimsonModTabContent* out, void*) -> int {
        static const char* options[] = {"Low", "Medium", "High"};
        static CrimsonModSettingItem items[] = {
            crimson::Dropdown("dropdown", "Dropdown", 1, options),
            crimson::EnumButton("enum", "Enum", 1, options),
            crimson::Toggle("toggle", "Toggle", false),
            crimson::Slider("slider", "Slider", 5, 0, 10, 1),
            crimson::Number("number", "Number", 5, 0, 10, 1)
        };
        static CrimsonModSection section{"values", "Values", items, 5};
        out->sections = &section; out->section_count = 1; return 1;
    };
    reg.on_setting_changed = [](const char*, const char*, const CrimsonSettingValue*, void* data) {
        ++static_cast<Probe*>(data)->changes;
    };
    reg.on_save_config = [](const CrimsonModConfigEntry* entries, uint32_t count, void* data) {
        auto& p = *static_cast<Probe*>(data); ++p.saves; p.saved.clear();
        for (uint32_t i = 0; i < count; ++i) {
            const auto& v = entries[i].value;
            p.saved.push_back(v.type == CRIMSON_VALUE_BOOL ? v.bool_val : v.type == CRIMSON_VALUE_INT ? v.int_val : v.float_val);
        }
    };
    reg.on_button_clicked = [](const char*, const char*, void* data) { ++static_cast<Probe*>(data)->actions; };
    APPLY_CHECK(registry.RegisterMod(&reg));
    UiController controller;
    auto& model = NativeInputTestAccess::Model(controller);
    model.inDetail = true; model.activeModId = reg.mod_id;
    const auto layout = [&] {
        model.Rebuild("eng");
        NativeInputTestAccess::Layout(controller, InputDevice::Gamepad);
    };
    const auto pad = [&](WORD buttons) { XINPUT_GAMEPAD state{}; state.wButtons = buttons; input.SetVirtualGamepadState(state); };
    const auto frame = [&](ULONGLONG now) { NativeInputTestAccess::Frame(controller, now); layout(); };
    layout(); frame(100);
    const char* keys[] = {"dropdown", "enum", "toggle", "slider", "number"};
    const double expected[] = {2, 2, 1, 6, 6};
    for (std::size_t i = 0; i < std::size(keys); ++i) {
        const auto row = std::find_if(model.rows.begin(), model.rows.end(), [&](const auto& r) { return r.item.key == keys[i]; });
        APPLY_CHECK(row != model.rows.end());
        model.selectedRowIndex = static_cast<std::size_t>(row - model.rows.begin());
        layout();
        const auto save = std::find_if(model.keyguides.begin(), model.keyguides.end(), [](const auto& k) { return k.action == OverlayAction::SaveSettings; });
        const auto icon = PadIconRectForBit(12);
        APPLY_CHECK(save != model.keyguides.end() && save->iconSrc.left == icon.x && save->iconSrc.top == icon.y);
        const ULONGLONG now = 1000 + i * 3000;
        const int changed = probe.changes, saved = probe.saves;
        pad(XINPUT_GAMEPAD_DPAD_RIGHT); frame(now);
        APPLY_CHECK(probe.changes == changed + 1 && registry.HasUnsavedChanges(model.activeModIndex));
        pad(0); frame(now + 1);
        // 强制键盘提示仍须接受真实手柄保存；A 短按取消，长按仅保存一次。
        // Forced keyboard prompts still accept physical gamepad saves; a short A press cancels and a long hold saves once.
        NativeInputTestAccess::Layout(controller, InputDevice::KeyboardMouse);
        pad(XINPUT_GAMEPAD_A); frame(now + 10);
        APPLY_CHECK(input.HeldActionSources(OverlayAction::SaveSettings) == 2 && input.HeldActionSources(OverlayAction::Activate) == 0);
        APPLY_CHECK(model.saveHold.running && probe.changes == changed + 1 && probe.saves == saved);
        pad(0); frame(now + 200); frame(now + 800);
        APPLY_CHECK(probe.saves == saved && !model.saveHold.running);
        pad(XINPUT_GAMEPAD_A); frame(now + 900); frame(now + 900 + kSaveHoldMs);
        APPLY_CHECK(probe.saves == saved + 1 && probe.changes == changed + 1 && probe.actions == 0);
        APPLY_CHECK(probe.saved.size() == 5 && probe.saved[i] == expected[i] && !registry.HasUnsavedChanges(model.activeModIndex));
        pad(XINPUT_GAMEPAD_A); frame(now + 1900);
        APPLY_CHECK(probe.saves == saved + 1);
        pad(0); frame(now + 1901);
    }
    // 空格和 Start 继续走相同保存流程，X 与左右方向仍能操作枚举。
    // Space and Start keep the same save flow, while X and the directions still operate the enum.
    const auto dropdown = std::find_if(model.rows.begin(), model.rows.end(), [](const auto& r) { return r.item.key == "dropdown"; });
    model.selectedRowIndex = static_cast<std::size_t>(dropdown - model.rows.begin());
    int changed = probe.changes, saved = probe.saves;
    pad(XINPUT_GAMEPAD_DPAD_LEFT); frame(20000); pad(0); frame(20001);
    pad(XINPUT_GAMEPAD_X); frame(20100);
    APPLY_CHECK(probe.changes == changed + 2 && probe.saves == saved && !model.saveHold.running);
    pad(0); frame(20101);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_SPACE, 0); frame(20200); frame(20200 + kSaveHoldMs);
    APPLY_CHECK(probe.saves == saved + 1 && probe.changes == changed + 2);
    input.HandleWin32Message(nullptr, WM_KEYUP, VK_SPACE, 0); frame(20800);
    pad(XINPUT_GAMEPAD_START); frame(21000); frame(21000 + kSaveHoldMs);
    APPLY_CHECK(probe.saves == saved + 2);
    pad(0); frame(21600);

    // 绑定 A 的自定义保存独占输入，同时保留 X 的行选择功能。
    // A custom save bound to A owns its input while X remains available for row selection.
    CrimsonTabAction custom{"apply", "Apply", 0, XINPUT_GAMEPAD_A, 1};
    APPLY_CHECK(registry.SetTabActions(reg.mod_id, "settings", &custom, 1));
    layout(); changed = probe.changes; saved = probe.saves;
    APPLY_CHECK(std::none_of(model.keyguides.begin(), model.keyguides.end(), [](const auto& k) { return k.action == OverlayAction::SaveSettings || k.action == OverlayAction::ResetDefault; }));
    pad(XINPUT_GAMEPAD_A); frame(22000); frame(23000);
    APPLY_CHECK(probe.actions == 1 && probe.changes == changed && probe.saves == saved);
    pad(0); frame(23001); pad(XINPUT_GAMEPAD_X); frame(23100);
    APPLY_CHECK(probe.changes == changed + 1 && probe.actions == 1);
    pad(0); frame(23101);

    // 普通确认框仍接受 A；保存提示中的 A 只保存，即使焦点在放弃按钮。
    // Ordinary confirmation still accepts A; in the save prompt A only saves even when Discard is focused.
    for (bool savePrompt : {false, true}) {
        model.confirmModal.active = !savePrompt; model.savePrompt.active = savePrompt;
        auto& bar = savePrompt ? static_cast<ModalActionBar&>(model.savePrompt) : static_cast<ModalActionBar&>(model.confirmModal);
        layout(); bar.selectedButton = savePrompt ? 1 : 0;
        std::vector<OverlayAction> actions;
        MouseState mouse{};
        NativeInputTestAccess::Process(controller, actions, mouse, 24000);
        pad(XINPUT_GAMEPAD_A); actions = input.ConsumePendingActions();
        NativeInputTestAccess::Process(controller, actions, mouse, 24010);
        actions.clear();
        NativeInputTestAccess::Process(controller, actions, mouse, 24010 + (savePrompt ? kSaveHoldMs : kResetHoldMs));
        APPLY_CHECK(bar.pendingChoice == 0);
        pad(0); model.confirmModal = {}; model.savePrompt = {};
    }
    // [GameHTML] subsettingsview.html:128-140 #OptionPresetKeyguideCloseSet：验证自绘页、宿主控件页与自定义返回提示均在最右侧。
    // [GameHTML] subsettingsview.html:128-140 #OptionPresetKeyguideCloseSet: verify rightmost Back placement on both page types and for a custom Back action.
    const CrimsonTabAction footerActions[] = {custom, {"return", "Custom Back", VK_ESCAPE, XINPUT_GAMEPAD_B, 1}};
    APPLY_CHECK(registry.SetTabActions(reg.mod_id, "settings", footerActions, 2));
    layout();
    APPLY_CHECK(!model.keyguides.empty() && model.keyguides.back().tab_action == "return");
    const CrimsonKeyHint hints[] = {
        {"one", "First", 'K', XINPUT_GAMEPAD_X}, {"two", "Second", 'J', XINPUT_GAMEPAD_Y},
        {"duplicate", "Duplicate Back", VK_ESCAPE, XINPUT_GAMEPAD_B}
    };
    APPLY_CHECK(registry.SetModKeyHints(reg.mod_id, hints, 3));
    const CrimsonModCustomPageCallbacks pageCallbacks{};
    APPLY_CHECK(registry.OpenCustomPage(reg.mod_id, "canvas", &pageCallbacks, nullptr));
    for (const auto device : {InputDevice::KeyboardMouse, InputDevice::Gamepad}) {
        NativeInputTestAccess::Layout(controller, device);
        APPLY_CHECK(model.keyguides.size() == 3 && model.keyguides[0].label == L"First" && model.keyguides[1].label == L"Second");
        APPLY_CHECK(model.keyguides.back().action == OverlayAction::BackOrClose);
        APPLY_CHECK(model.keyguides.back().bounds.right > model.keyguides[1].bounds.right);
    }
    APPLY_CHECK(registry.OpenCustomPage(reg.mod_id, "settings", &pageCallbacks, nullptr, CRIMSON_PAGE_HOST_CONTROLS));
    NativeInputTestAccess::SyncPage(controller, registry.GetActiveCustomPage());
    layout();
    APPLY_CHECK(model.hostControlsPage && model.keyguides.size() > 1);
    APPLY_CHECK(model.keyguides.back().action == OverlayAction::BackOrClose);
    APPLY_CHECK(registry.CloseCustomPage(reg.mod_id));
    input.Reset(); input.SetMenuOpen(true); input.SetTextEditing(true);
    pad(XINPUT_GAMEPAD_A);
    APPLY_CHECK(input.ConsumePendingActions() == std::vector<OverlayAction>{OverlayAction::Activate});
    APPLY_CHECK(input.HeldActionSources(OverlayAction::Activate) == 2 && input.HeldActionSources(OverlayAction::SaveSettings) == 0 && input.HeldTextConfirmSources() == 0);
    pad(0); pad(XINPUT_GAMEPAD_X);
    APPLY_CHECK(input.ConsumePendingActions() == std::vector<OverlayAction>{OverlayAction::VirtualBackspace});
    APPLY_CHECK(input.HeldActionSources(OverlayAction::Activate) == 0);
    pad(0); pad(XINPUT_GAMEPAD_START);
    APPLY_CHECK(input.ConsumePendingActions() == std::vector<OverlayAction>{OverlayAction::SaveSettings});
    APPLY_CHECK(input.HeldTextConfirmSources() == 2);
    std::printf("[PASS] TestGamepadApply\n");
#undef APPLY_CHECK
    return 0;
}

// 真实鼠标拖动滑块：静止不回调，每个变化步长回调一次，自动保存只在松开或关闭时发生一次。
// Real mouse slider drags: holding still fires nothing, each changed step fires once, and auto-save runs once on release or close.
int TestSliderDragAutoSave() {
    using namespace cmm;
    using namespace cmm::ui;
#define DRAG_CHECK(x) do { if (!(x)) { std::fprintf(stderr,"Slider drag failed at %d: %s\n",__LINE__,#x); return 1; } } while (false)
    auto& input = OverlayInput::Instance();
    auto& registry = ModRegistry::Instance();
    auto& config = HostConfigStore::Instance();
    struct Probe { int changes = 0, saves = 0; } probe;
    struct Restore {
        bool autoSave;
        ~Restore() {
            OverlayInput::Instance().Reset();
            ModRegistry::Instance().Clear();
            HostConfigStore::Instance().UpdateAutoSave(autoSave);
        }
    } restore{config.GetSnapshot().auto_save};
    config.UpdateAutoSave(true);
    input.Reset(); input.SetMenuOpen(true); registry.Clear();
    CrimsonModRegistration reg{};
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.struct_size = sizeof(reg);
    reg.mod_id = "slider_drag"; reg.fallback_name = "Slider Drag"; reg.user_data = &probe;
    reg.get_tabs = [](const char*, CrimsonModTabList* out, void*) -> int {
        static CrimsonModTabDescriptor tabs[] = {{"settings", "Settings"}};
        out->tabs = tabs; out->tab_count = 1; return 1;
    };
    reg.get_tab_content = [](const char*, const char*, CrimsonModTabContent* out, void*) -> int {
        static CrimsonModSettingItem items[2];
        items[0] = crimson::Slider("slider", "Slider", 5, 0, 10, 1);
        items[1] = crimson::Slider("range", "Range", 0, 0, 10, 1);
        items[1].control_type = CRIMSON_CONTROL_RANGE_SLIDER;
        items[1].current_value = items[1].default_value = crimson::Value("2,8");
        static CrimsonModSection section{"values", "Values", items, 2};
        out->sections = &section; out->section_count = 1; return 1;
    };
    reg.on_setting_changed = [](const char*, const char*, const CrimsonSettingValue*, void* data) {
        ++static_cast<Probe*>(data)->changes;
    };
    reg.on_save_config = [](const CrimsonModConfigEntry*, uint32_t, void* data) { ++static_cast<Probe*>(data)->saves; };
    DRAG_CHECK(registry.RegisterMod(&reg));
    UiController controller;
    auto& model = NativeInputTestAccess::Model(controller);
    model.inDetail = true; model.activeModId = reg.mod_id;
    const auto layout = [&] {
        model.Rebuild("eng");
        NativeInputTestAccess::Layout(controller, InputDevice::KeyboardMouse);
    };
    layout();
    const auto rowOf = [&](const char* key) -> const DisplayRow* {
        const auto it = std::find_if(model.rows.begin(), model.rows.end(), [&](const auto& r) { return r.item.key == key; });
        return it == model.rows.end() ? nullptr : &*it;
    };
    const auto item = [&](std::size_t i) { return registry.GetModsSnapshot()[0].tabs[0].sections[0].items[i].current_value; };
    const auto number = [&](std::size_t i) { const auto v = item(i); return v.type == CRIMSON_VALUE_INT ? static_cast<float>(v.int_val) : v.float_val; };
    // 输入一帧后像真实帧循环一样重建并重新布局
    // Feed one frame, then rebuild and lay out again like the real frame loop
    const auto frame = [&](const char* key, float value, bool down, bool click) {
        const auto* row = rowOf(key);
        if (!row) return false;
        const auto& t = row->sliderTrackBounds;
        MouseState m{};
        m.valid = true; m.moved = true;
        m.x = t.left + (t.right - t.left) * value / 10.0f;
        m.y = (t.top + t.bottom) * .5f;
        m.leftDown = down; m.leftClicked = click; m.leftReleased = !down;
        NativeInputTestAccess::Mouse(controller, m);
        layout();
        return true;
    };
    DRAG_CHECK(rowOf("slider") && rowOf("slider")->sliderTrackBounds.right - rowOf("slider")->sliderTrackBounds.left > 10);

    // 在当前值上按下并静止：不回调、不保存
    // Pressing on the current value and holding still: no callback, no save
    DRAG_CHECK(frame("slider", 5, true, true));
    DRAG_CHECK(model.isDraggingSlider);
    for (int i = 0; i < 20; ++i) DRAG_CHECK(frame("slider", 5, true, false));
    DRAG_CHECK(probe.changes == 0 && probe.saves == 0);
    DRAG_CHECK(frame("slider", 5, false, false));
    DRAG_CHECK(!model.isDraggingSlider && probe.changes == 0 && probe.saves == 0);

    // 拖过三个步长并在每一步停留：每个变化步长回调一次，松开时只保存一次
    // Drag across three steps, pausing on each: one callback per changed step and a single save on release
    DRAG_CHECK(frame("slider", 5, true, true));
    for (const float v : {6.0f, 6.0f, 6.0f, 7.0f, 7.0f, 8.0f, 8.0f, 8.0f}) DRAG_CHECK(frame("slider", v, true, false));
    DRAG_CHECK(probe.changes == 3 && probe.saves == 0 && registry.HasUnsavedChanges(model.activeModIndex));
    DRAG_CHECK(frame("slider", 8, false, false));
    DRAG_CHECK(!model.isDraggingSlider && probe.changes == 3 && probe.saves == 1);
    DRAG_CHECK(number(0) == 8 && !registry.HasUnsavedChanges(model.activeModIndex));
    DRAG_CHECK(frame("slider", 8, false, false));
    DRAG_CHECK(probe.saves == 1);

    // 区间滑块：拖动低端滑块，每个变化步长回调一次，松开保存一次
    // Range slider: drag the low thumb, one callback per changed step, one save on release
    DRAG_CHECK(frame("range", 2, true, true));
    for (const float v : {2.0f, 3.0f, 3.0f, 4.0f}) DRAG_CHECK(frame("range", v, true, false));
    DRAG_CHECK(probe.changes == 5 && probe.saves == 1);
    DRAG_CHECK(frame("range", 4, false, false));
    DRAG_CHECK(probe.changes == 5 && probe.saves == 2 && item(1).str_val == crimson::FormatRangeValue(4, 8, true));

    // 拖动途中关闭菜单（未收到松开）：仍保存一次最终值
    // Closing the menu mid-drag without a release still saves the final value once
    DRAG_CHECK(frame("slider", 8, true, true));
    DRAG_CHECK(frame("slider", 2, true, false));
    DRAG_CHECK(probe.changes == 6 && probe.saves == 2 && model.isDraggingSlider);
    controller.NotifyClosing();
    DRAG_CHECK(!model.isDraggingSlider && probe.saves == 3 && number(0) == 2);
    DRAG_CHECK(!registry.HasUnsavedChanges(model.activeModIndex));
    std::printf("[PASS] TestSliderDragAutoSave\n");
#undef DRAG_CHECK
    return 0;
}

// [GameCSS] cdcommon.css:148-188,262-296：验证整套原生映射、运行时提示与弹窗统一切换，输入绑定保持原值。
// [GameCSS] cdcommon.css:148-188,262-296: verify complete native mappings and live guide/modal switching while keeping input bindings unchanged.
int TestGamepadIconStyles() {
    using namespace cmm;
    using namespace cmm::ui;
#define STYLE_CHECK(x) do { if (!(x)) { std::fprintf(stderr, "Gamepad style failed at %d: %s\n", __LINE__, #x); return 1; } } while (false)
    auto& store = HostConfigStore::Instance();
    const auto saved = store.GetSnapshot();
    struct Restore { GamepadIconStyle style; ~Restore() { HostConfigStore::Instance().UpdateGamepadIconStyle(style); } } restore{saved.gamepad_icon_style};
    struct Expected { unsigned bit; float x, y; };
    // [GameXML] cd_icon_keyguide_00.xml:50-75 GetRect：独立基准覆盖方向键、双摇杆按下、肩键、面键、扳机。
    // [GameXML] cd_icon_keyguide_00.xml:50-75 GetRect: independent baselines cover directions, stick presses, shoulders, face buttons and triggers.
    // [GameCSS] cdcommon.css:250-251 与 cd_icon_keyguide_00.dds 中的创建键和触摸板是两个不同的裁片。
    // [GameCSS] cdcommon.css:250-251 and cd_icon_keyguide_00.dds distinguish Create and touchpad crops.
    const Expected ps[] = {{0,821,83},{1,247,83},{2,411,83},{3,657,83},{4,247,165},{5,247,575},
        {6,165,493},{7,657,165},{8,165,247},{9,411,165},{12,83,657},{13,83,821},{14,247,657},
        {15,247,821},{16,165,821},{17,247,411}};
    for (const auto& item : ps) {
        const auto icon = PadIconRectForBit(item.bit, GamepadIconStyle::PlayStation);
        STYLE_CHECK(icon.valid && icon.x == item.x && icon.y == item.y && icon.w == 80 && icon.h == 80);
        const auto xbox = PadIconRectForBit(item.bit, GamepadIconStyle::Xbox);
        STYLE_CHECK(xbox.valid && (xbox.x != icon.x || xbox.y != icon.y));
    }
    STYLE_CHECK(!PadIconRectForBit(10, GamepadIconStyle::PlayStation).valid);
    for (const auto style : {GamepadIconStyle::PlayStation, GamepadIconStyle::Xbox}) {
        const auto touch = PadIconRectForBit(18, style);
        STYLE_CHECK(touch.valid && touch.x == 329 && touch.y == 165 && touch.w == 80 && touch.h == 80);
        store.UpdateGamepadIconStyle(style);
        STYLE_CHECK(FormatKeybindDisplay("Touchpad,L1", true) ==
            (style == GamepadIconStyle::PlayStation ? "Touchpad + L1" : "Touchpad + LB"));
        // [GameCSS] cdcommon.css:251、templatecommon.css:484,519 右侧组合需保留肩键位置和触摸板特效。
        // [GameCSS] cdcommon.css:251 and templatecommon.css:484,519 reserve shoulder space and the touchpad effect for right aligned chords.
        KeyguideButton chord;
        chord.iconOnRight = true;
        chord.bounds = {0, 0, 200, 40};
        STYLE_CHECK(Widgets::SetKeyguideIcons(chord, true, CRIMSON_GAMEPAD_TOUCHPAD | XINPUT_GAMEPAD_LEFT_SHOULDER));
        STYLE_CHECK(chord.iconSrc.left == touch.x && chord.iconSrc.top == touch.y && chord.extraIcons.size() == 1);
        STYLE_CHECK(chord.extraIcons[0].src.left == PadIconRectForBit(8, style).x);
        KeyguidePress press;
        Widgets::CaptureKeyguidePress(press, chord, 1);
        STYLE_CHECK(press.sprite == SpriteId::KeyguidePress_Center && press.icon.left == 110 && press.icon.right == 150);
        STYLE_CHECK(!Widgets::SetKeyguideIcons(chord, true, 1u << 10) && chord.extraIcons.empty());
        STYLE_CHECK(Widgets::SetKeyguideIcons(chord, true, CRIMSON_GAMEPAD_BINDING_MASK) && chord.extraIcons.size() == 3);
    }
    STYLE_CHECK(!PadIconRectForBit(32, GamepadIconStyle::Xbox).valid);
    const auto keyboardBefore = KeyIconRectForVK(VK_RETURN);
    UiController controller;
    auto& model = NativeInputTestAccess::Model(controller);
    UiTheme theme;
    for (const auto style : {GamepadIconStyle::Xbox, GamepadIconStyle::PlayStation, GamepadIconStyle::Xbox}) {
        store.UpdateGamepadIconStyle(style);
        NativeInputTestAccess::Layout(controller, InputDevice::Gamepad);
        STYLE_CHECK(model.keyguides.size() >= 3);
        const auto select = PadIconRectForBit(14, style);
        const auto confirm = PadIconRectForBit(12, style);
        const auto back = PadIconRectForBit(13, style);
        STYLE_CHECK(model.keyguides.front().iconSrc.left == select.x && model.keyguides.front().iconSrc.top == select.y);
        STYLE_CHECK(model.keyguides.back().iconSrc.left == back.x && model.keyguides.back().iconSrc.top == back.y);
        const auto sprite = GetSpriteInfo(SpriteId::Pad_A);
        STYLE_CHECK(sprite.rect.left == confirm.x && sprite.rect.top == confirm.y);
        const bool playstation = style == GamepadIconStyle::PlayStation;
        STYLE_CHECK(GetSpriteInfo(SpriteId::Pad_Dpad_LeftRight).rect.left == (playstation ? 493 : 329));
        STYLE_CHECK(GetSpriteInfo(SpriteId::Pad_LeftStick).rect.left == (playstation ? 165 : 657));
        STYLE_CHECK(GetSpriteInfo(SpriteId::Pad_RightStick).rect.left == (playstation ? 575 : 411));
        ModalActionBar bar;
        cmm::gfx::Rect bounds{};
        Widgets::LayoutMessageModal(theme, ComputeViewportMetrics(1920,1080), InputDevice::Gamepad,
            bar, bounds, "Preview", {"Confirm", "Cancel"}, false);
        STYLE_CHECK(bar.keyguides.size() == 2 && bar.keyguides[0].iconSrc.left == confirm.x && bar.keyguides[1].iconSrc.left == back.x);
        NativeInputTestAccess::Layout(controller, InputDevice::KeyboardMouse);
        STYLE_CHECK(model.keyguides.front().iconAtlas == AtlasId::Keyguide01);
    }
    const auto keyboardAfter = KeyIconRectForVK(VK_RETURN);
    STYLE_CHECK(keyboardAfter.x == keyboardBefore.x && keyboardAfter.y == keyboardBefore.y);
    const auto after = store.GetSnapshot();
    STYLE_CHECK(after.toggle_key == saved.toggle_key && after.gamepad_toggle == saved.gamepad_toggle && after.force_gamepad_ui == saved.force_gamepad_ui);
    store.UpdateGamepadIconStyle(GamepadIconStyle::Auto);
    store.SetNativePlayStationInput(true);
    STYLE_CHECK(store.GetGamepadIconStyle() == GamepadIconStyle::PlayStation);
    store.SetNativePlayStationInput(false);
    STYLE_CHECK(store.GetGamepadIconStyle() == GamepadIconStyle::Xbox);
    store.UpdateGamepadIconStyle(static_cast<GamepadIconStyle>(99));
    STYLE_CHECK(store.GetSnapshot().gamepad_icon_style == GamepadIconStyle::Auto);
    STYLE_CHECK(store.GetGamepadIconStyle() == GamepadIconStyle::Xbox);
    std::printf("[PASS] TestGamepadIconStyles\n");
#undef STYLE_CHECK
    return 0;
}

// 验证长按动作的取消、单次提交、设备分离及原生图集的顺时针覆盖。
// Verify hold cancellation, exactly-once submission, device separation and clockwise coverage of native atlas sprites.
int TestNativeKeyguideAndTabs() {
    using namespace cmm;
    using namespace cmm::ui;
    using Microsoft::WRL::ComPtr;
    const auto check = [](bool ok, int line) { if (!ok) std::fprintf(stderr,"Native keyguide check failed at %d\n",line); return ok; };
#define NATIVE_CHECK(x) do { if (!check((x),__LINE__)) return 1; } while (false)
    HoldGesture hold;
    NATIVE_CHECK(!hold.Update(1,true,100,kSaveHoldMs));
    NATIVE_CHECK(!hold.Update(1,false,599,kSaveHoldMs));
    NATIVE_CHECK(hold.Update(1,false,600,kSaveHoldMs));
    NATIVE_CHECK(!hold.Update(1,true,900,kSaveHoldMs));
    NATIVE_CHECK(!hold.Update(0,false,901,kSaveHoldMs));
    NATIVE_CHECK(!hold.Update(2,true,1000,kResetHoldMs));
    NATIVE_CHECK(!hold.Update(1,false,2000,kResetHoldMs));
    NATIVE_CHECK(hold.progress == 0);
    NATIVE_CHECK(std::abs(NativeTabLift(300.0f/540)+5) < .001f);
    NATIVE_CHECK(std::abs(NativeTabLift(1)+3) < .001f);
    NATIVE_CHECK(std::abs(NativeTabLight(.42f)-.3f) < .001f);
    NATIVE_CHECK(std::abs(NativeTabLight(.16f)-.2f) < .001f);
    NATIVE_CHECK(std::abs(shader::NativeTextureOpacity(.1f,.5f)-.1745951f) < .00001f);
    NATIVE_CHECK(std::abs(shader::NativeTextureOpacity(.2f,.2f)-.0969058f) < .00001f);
    NATIVE_CHECK(shader::NativeTextureOpacity(0,.8f)==0);
    NATIVE_CHECK(ModalOpacity(100,100,false)==0 && ModalOpacity(300,100,false)==1);
    NATIVE_CHECK(ModalOpacity(100,100,true)==1 && ModalOpacity(175,100,true)==.5f && ModalOpacity(250,100,true)==0);
    NATIVE_CHECK(std::abs(ModalOpacity(175,100,true,.4f)-.2f)<.00001f);

    auto& input = OverlayInput::Instance();
    input.Reset();
    {
        UiController menu;
        auto& list = NativeInputTestAccess::Model(menu);
        constexpr float stride = Layout::kRowHeight + Layout::kRowGap;
        list.rows.resize(8);
        for (auto& row : list.rows) row.kind = RowKind::ModHeader;
        list.rows.front().kind = RowKind::Section;
        list.rows.back().kind = RowKind::CustomRow;
        list.rows.back().item.read_only = true;
        list.visibleListHeight = 3 * stride;
        list.totalContentHeight = 8 * stride;
        list.EnsureValidFocus();
        NATIVE_CHECK(list.selectedRowIndex == 1);

        input.SetMenuOpen(true);
        input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_UP, 0);
        NativeInputTestAccess::Frame(menu, 100);
        NATIVE_CHECK(list.selectedRowIndex == 6);
        NATIVE_CHECK(list.scrollOffset == 5 * stride && list.targetScrollOffset == list.scrollOffset);
        input.HandleWin32Message(nullptr, WM_KEYUP, VK_UP, 0);
        XINPUT_GAMEPAD pad{};
        pad.wButtons = XINPUT_GAMEPAD_DPAD_DOWN;
        input.SetVirtualGamepadState(pad);
        NativeInputTestAccess::Frame(menu, 200);
        NATIVE_CHECK(list.selectedRowIndex == 1);
        NATIVE_CHECK(list.scrollOffset == 0 && list.targetScrollOffset == 0);
        input.Reset();

        for (int i = 0; i < 5; ++i) list.MoveFocus(1);
        NATIVE_CHECK(list.selectedRowIndex == 6);
        list.MoveFocus(1);
        NATIVE_CHECK(list.selectedRowIndex == 1);

        // 先滚过末尾的只读内容，再循环到开头。
        // Scroll through trailing read-only content before wrapping to the start.
        list.rows.back().row_height += 3 * stride;
        list.totalContentHeight += 3 * stride;
        list.selectedRowIndex = 6;
        list.targetScrollOffset = 5 * stride;
        list.MoveFocus(1);
        NATIVE_CHECK(list.selectedRowIndex == 6 && list.targetScrollOffset == 6 * stride);
        list.targetScrollOffset = 8 * stride;
        list.MoveFocus(1);
        NATIVE_CHECK(list.selectedRowIndex == 1 && list.targetScrollOffset == 0);

        // 头部直接是高 LongText 时，先滚到顶部再循环到末尾，再向下循环回头部。
        // When the head starts with a tall LongText, scroll to the top before wrapping to the tail, then wrap back to the head.
        list.rows.front().kind = RowKind::LongText;
        list.rows.front().row_height = 4 * stride;
        list.rows.back().kind = RowKind::ModHeader;
        list.rows.back().row_height = Layout::kRowHeight;
        list.totalContentHeight = 11 * stride;
        list.selectedRowIndex = 0;
        list.targetScrollOffset = stride;
        list.MoveFocus(-1);
        NATIVE_CHECK(list.selectedRowIndex == 0 && list.targetScrollOffset == 0);
        list.MoveFocus(-1);
        NATIVE_CHECK(list.selectedRowIndex == 7 && list.scrollOffset == 8 * stride);
        list.MoveFocus(1);
        NATIVE_CHECK(list.selectedRowIndex == 0 && list.scrollOffset == 0);

        list.rows.front().kind = RowKind::ModHeader;
        list.rows.front().row_height = Layout::kRowHeight;
        list.totalContentHeight = 8 * stride;
        list.MoveFocus(-1);
        NATIVE_CHECK(list.selectedRowIndex == 7 && list.scrollOffset == 5 * stride);
        list.MoveFocus(1);
        NATIVE_CHECK(list.selectedRowIndex == 0 && list.scrollOffset == 0);

        list.rows.front().kind = RowKind::Section;
        list.EnsureValidFocus();
        list.rows.resize(2);
        list.totalContentHeight = 2 * stride;
        list.MoveFocus(-1);
        NATIVE_CHECK(list.selectedRowIndex == 1);
        list.rows.pop_back();
        list.EnsureValidFocus();
        list.MoveFocus(1);
        NATIVE_CHECK(list.selectedRowIndex == SIZE_MAX);
    }
    UiController controller;
    auto& model = NativeInputTestAccess::Model(controller);
    model.inDetail = true; model.activeModId = "hold-test"; model.holdScope = "hold-test:0";
    KeyguideButton guide;
    guide.action = OverlayAction::SaveSettings; guide.holdMs = kSaveHoldMs; guide.bounds = {10,10,100,50};
    model.keyguides.push_back(guide);
    MouseState mouse{};
    std::vector<OverlayAction> actions{OverlayAction::SaveSettings};
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_SPACE,0);
    NATIVE_CHECK(input.HeldActionSources(OverlayAction::SaveSettings)==1);
    NativeInputTestAccess::Process(controller,actions,mouse,100);
    NATIVE_CHECK(actions.empty());
    NativeInputTestAccess::Process(controller,actions,mouse,600);
    NATIVE_CHECK(actions.size()==1 && actions[0]==OverlayAction::SaveSettings);
    actions.clear();
    NativeInputTestAccess::Process(controller,actions,mouse,1600);
    NATIVE_CHECK(actions.empty());
    input.HandleWin32Message(nullptr,WM_KEYUP,VK_SPACE,0);
    NativeInputTestAccess::Process(controller,actions,mouse,1601);
    NATIVE_CHECK(!model.saveHold.running);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_SPACE,0);
    actions={OverlayAction::SaveSettings};
    NativeInputTestAccess::Process(controller,actions,mouse,1700);
    actions={OverlayAction::NextTab};
    NativeInputTestAccess::Process(controller,actions,mouse,1800);
    actions.clear();
    NativeInputTestAccess::Process(controller,actions,mouse,2400);
    NATIVE_CHECK(actions.empty() && model.saveHold.progress==0);
    input.HandleWin32Message(nullptr,WM_KILLFOCUS,0,0);
    NATIVE_CHECK(input.HeldActionSources(OverlayAction::SaveSettings)==0);
    mouse.valid=true; mouse.x=30; mouse.y=30; mouse.leftDown=true; mouse.leftClicked=true;
    NativeInputTestAccess::Process(controller,actions,mouse,2500);
    NATIVE_CHECK(!mouse.leftClicked && actions.empty());
    mouse.x=200;
    NativeInputTestAccess::Process(controller,actions,mouse,2700);
    mouse.x=30;
    NativeInputTestAccess::Process(controller,actions,mouse,3200);
    NATIVE_CHECK(actions.empty() && !model.saveHold.running);
    input.Reset();

    // 新弹窗不继承已按住的键；鼠标首次点另一项即可起计时，移出/取消立即清零。
    // New modals never inherit held keys; a first click on another action starts its timer, and leaving/canceling clears it.
    model.savePrompt.active=true;
    auto& modal=model.savePrompt;
    for (int i=0;i<3;++i) {
        KeyguideButton key;
        key.action=i==0 ? OverlayAction::SaveSettings : i==1 ? OverlayAction::ResetDefault : OverlayAction::BackOrClose;
        key.holdMs=i==0 ? kSaveHoldMs : i==1 ? kResetHoldMs : 0;
        key.bounds={10.0f+i*100,10,100.0f+i*100,50};
        modal.keyguides.push_back(key);modal.buttonBounds[i]=key.bounds;
    }
    mouse={};actions.clear();
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_SPACE,0);
    NativeInputTestAccess::Process(controller,actions,mouse,4000);
    NATIVE_CHECK(!modal.holds[0].running && modal.pendingChoice<0);
    input.Reset();
    mouse.valid=true;mouse.x=120;mouse.y=20;mouse.leftClicked=mouse.leftDown=true;
    NativeInputTestAccess::Process(controller,actions,mouse,4100);
    NATIVE_CHECK(modal.selectedButton==1 && modal.keyguides[1].holding && modal.pendingChoice<0);
    mouse.leftClicked=false;
    NativeInputTestAccess::Process(controller,actions,mouse,4600);
    NATIVE_CHECK(modal.keyguides[1].holdProgress==.5f && modal.pendingChoice<0);
    mouse.x=400;
    NativeInputTestAccess::Process(controller,actions,mouse,4700);
    mouse.x=120;
    NativeInputTestAccess::Process(controller,actions,mouse,5200);
    NATIVE_CHECK(!modal.holds[1].running && modal.pendingChoice<0);
    mouse.leftClicked=true;
    NativeInputTestAccess::Process(controller,actions,mouse,5300);
    mouse.leftClicked=false;
    NativeInputTestAccess::Process(controller,actions,mouse,6300);
    NATIVE_CHECK(modal.pendingChoice==1);
    NativeInputTestAccess::Process(controller,actions,mouse,7300);
    NATIVE_CHECK(modal.pendingChoice<0);
    mouse.leftDown=false;
    NativeInputTestAccess::Process(controller,actions,mouse,7301);
    mouse.leftClicked=mouse.leftDown=true;
    NativeInputTestAccess::Process(controller,actions,mouse,7400);
    mouse.leftClicked=false;actions={OverlayAction::BackOrClose};
    NativeInputTestAccess::Process(controller,actions,mouse,8400);
    NATIVE_CHECK(modal.pendingChoice==2 && !modal.holds[1].running);
    NATIVE_CHECK(!modal.keyguides[1].holding && Widgets::ModalKeyguideHighlightIndex(modal,mouse)==2);

    // [GameHTML] keyguide.thtml:40-50：手指快速点按 R 或从空格切到 R 时，仅放弃按钮可显示悬停与长按进度。
    // [GameHTML] keyguide.thtml:40-50: a quick R tap or a switch from Space to R targets only Discard for hover and progress.
    input.Reset();
    input.SetMenuOpen(true);
    mouse={};mouse.valid=true;mouse.x=30;mouse.y=20;mouse.moved=true;
    auto keyboardFrame = [&](ULONGLONG tick) {
        actions=input.ConsumePendingActions();
        NativeInputTestAccess::Process(controller,actions,mouse,tick);
    };
    keyboardFrame(8500);
    NATIVE_CHECK(Widgets::ModalKeyguideHighlightIndex(modal,mouse)==0);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,'R',0);
    input.HandleWin32Message(nullptr,WM_KEYUP,'R',0);
    keyboardFrame(8510);
    NATIVE_CHECK(Widgets::ModalKeyguideHighlightIndex(modal,mouse)==1 && !modal.holds[1].running && modal.pendingChoice<0);
    mouse.moved=false;
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_SPACE,0);
    keyboardFrame(8600);
    NATIVE_CHECK(modal.keyguides[0].holding && Widgets::ModalKeyguideHighlightIndex(modal,mouse)==0);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,'R',0);
    keyboardFrame(8800);
    keyboardFrame(9150);
    NATIVE_CHECK(!modal.holds[0].running && !modal.keyguides[0].holding && modal.keyguides[0].holdProgress==0);
    NATIVE_CHECK(modal.keyguides[1].holding && Widgets::ModalKeyguideHighlightIndex(modal,mouse)==1 && modal.pendingChoice<0);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_ESCAPE,0);
    keyboardFrame(9200);
    NATIVE_CHECK(!modal.keyguides[1].holding && modal.pendingChoice==2 && Widgets::ModalKeyguideHighlightIndex(modal,mouse)==2);
    input.HandleWin32Message(nullptr,WM_KEYUP,VK_ESCAPE,0);
    input.HandleWin32Message(nullptr,WM_KEYUP,'R',0);
    input.HandleWin32Message(nullptr,WM_KEYUP,VK_SPACE,0);
    model.savePrompt={};input.Reset();

    CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    test::GfxRecord record;
    record.Attach(320,200);
    auto* target = &record.surface;
    test::HeadlessTarget frame;
    frame.Resize(320,200);
    auto capture = [&](std::vector<BYTE>& pixels) {
        frame.Clear(0,0,0,0);
        if (!frame.Draw(record.batch)) return false;
        pixels = frame.Pixels();
        return true;
    };
    auto& assets=OverlayAssets::Instance();
    NATIVE_CHECK(assets.LoadResources(target,GetModuleHandleW(nullptr)));
    using Surface=OverlayAssets::NativeGlow;
    // [GameCSS] keyguide.css:319、tabbar.css:75：小数缩放不得采到复用缓存外的旧纹理，辉光与细线都须保持一致。
    // [GameCSS] keyguide.css:319, tabbar.css:75: fractional scaling must not sample stale pixels outside reused glow/line surfaces.
    for (const auto surface : {Surface::Keyguide, Surface::TabFocusLine}) {
        std::vector<BYTE> before(320*200*4), after(before.size());
        const auto draw = [&](std::vector<BYTE>& pixels) {
            record.Begin(); target->Clear(cmm::gfx::MakeColor(0,0,0,0));
            target->SetTransform(cmm::rendering::Matrix::Scale(1.25f,1.25f));
            assets.DrawNativeGlow(target,surface,{20.3f,20.3f,180.8f,surface==Surface::Keyguide ? 60.3f : 21.3f},1);
            target->SetTransform(cmm::rendering::Matrix{});
            return capture(pixels);
        };
        NATIVE_CHECK(draw(before));
        const auto beforeInstances = record.Instances();
        record.Begin();
        for (int i=0;i<32;++i) assets.DrawNativeGlow(target,Surface::TabFocusLine,{0,0,260.0f+i,80},1);
        NATIVE_CHECK(record.batch.AcceptedAll());
        NATIVE_CHECK(draw(after));
        const auto afterInstances = record.Instances();
        if (std::getenv("CMM_DUMP_FRAMES")) {
            for (int i=0;i<2;++i) {
                const auto filename=std::filesystem::path("build")/(std::string(surface==Surface::Keyguide ? "keyguide" : "tabline")+(i ? "-reused.bgra" : "-fresh.bgra"));
                if (auto* file=std::fopen(filename.string().c_str(),"wb")) {
                    const auto& pixels=i ? after : before;
                    std::fwrite(pixels.data(),1,pixels.size(),file);std::fclose(file);
                }
            }
        }
        // 判定（属性声明）：图集架构下缓存压力允许 surface 在图集内重定位（repack 延迟到帧边界，见
        // LogUiAtlasFull），但不得改变渲染内容；整帧字节一致是 D2D 独占位图时代的属性，此处不适用。
        // Decision (stated property): under the atlas architecture cache pressure MAY relocate a surface inside
        // the atlas (repack deferred to a frame boundary, see LogUiAtlasFull) but must NOT change rendered
        // content; whole-frame byte identity was a D2D-era dedicated-bitmap property and does not apply here.
        // 三层断言 / three assertion layers:
        // (1) 记录实例逐字段相同，唯一允许变化的是 texture——它存的是图集 UV 绝对角点 u0,v0,u1,v1
        //     （见 cmm_headless_render.cpp:339 的 Lerp 用法），重定位时四个分量一起变；要求不变的是
        //     计算出的内容范围 extent=(u1-u0, v1-v0)。其余几何/颜色/裁剪/渐变均须相同。
        //     recorded instances field-identical except texture, which holds ABSOLUTE atlas UV corners
        //     u0,v0,u1,v1 (see the Lerp usage at cmm_headless_render.cpp:339) — all four components move
        //     together on relocation; what must stay equal is the computed content extent
        //     (u1-u0, v1-v0). Every other geometry/colour/clip/gradient field must match.
        // (2) 辉光目标矩形内部（侵蚀 2 设备像素，超出双线性 ±0.5 纹素的触及范围）逐字节一致——内部采样
        //     必落在 surface 自身子矩形内，内容完好⇒采样必然相同，内部任何差异都是陈旧/错误纹素；
        //     interior of the glow destination rect (eroded 2 device px, beyond the bilinear ±0.5-texel reach)
        //     byte-identical — interior taps always land inside the surface's own sub-rect, so intact content
        //     implies identical samples and any interior diff means a stale/wrong texel;
        // (3) 整帧每通道最大差 ≤ 1 LSB——重定位不得造成可见变化（1 个量化单位是最小可表示变化）。
        //     whole-frame max per-channel delta ≤ 1 LSB — relocation must not visibly change the frame (one
        //     quantization unit is the smallest representable change).
        // 若 (3) 被突破，打印的统计会显示差异是否只出现在边缘环：常驻 UI 位图按“图集边缘”钳制采样
        // （cmm_headless_render.cpp:339-340，与 kind 3 的块内钳制 :367-371 不同），环上触点可读到重定位
        // 后的邻居纹素——那属于产品契约问题（是否需要 gutter 或块内钳制），应回报渲染 owner，而不是静默放宽。
        // If (3) is ever exceeded, the printed statistics show whether the diffs are confined to the boundary
        // ring: resident UI bitmaps are sampled clamped to the ATLAS edges (cmm_headless_render.cpp:339-340,
        // unlike kind 3's in-block clamp at :367-371), so ring taps can read post-relocation neighbour texels —
        // that is a product-contract question (gutter or in-block clamp) for the rendering owner, and must be
        // reported rather than silently widened.
        bool instancesMatch = beforeInstances.size() == afterInstances.size();
        for (size_t i = 0; instancesMatch && i < beforeInstances.size(); ++i) {
            const auto& a = beforeInstances[i];
            const auto& b = afterInstances[i];
            // texture 是绝对角点而非“偏移+尺寸”：重定位时 u0,v0,u1,v1 一起变，不变的是 extent。
            // texture holds absolute corners, not offset+size: relocation moves u0,v0,u1,v1 together and
            // only the extent stays. Tolerance 1e-5 normalized ≈ 0.02 texels at 2048 — it absorbs float
            // subtraction noise only; atlas allocation is in whole texels (≥2.4e-4 normalized), so any
            // real extent change exceeds the tolerance by more than 20x.
            const float extentDU = (a.texture[2] - a.texture[0]) - (b.texture[2] - b.texture[0]);
            const float extentDV = (a.texture[3] - a.texture[1]) - (b.texture[3] - b.texture[1]);
            const bool sameExtent = std::fabs(extentDU) <= 1e-5f && std::fabs(extentDV) <= 1e-5f;
            const bool sameApartFromTex =
                std::memcmp(a.bounds, b.bounds, sizeof(a.bounds)) == 0 &&
                std::memcmp(a.color, b.color, sizeof(a.color)) == 0 &&
                std::memcmp(a.params, b.params, sizeof(a.params)) == 0 &&
                sameExtent &&
                std::memcmp(a.clip, b.clip, sizeof(a.clip)) == 0 &&
                std::memcmp(a.uvBasis, b.uvBasis, sizeof(a.uvBasis)) == 0 &&
                std::memcmp(a.color1, b.color1, sizeof(a.color1)) == 0 &&
                std::memcmp(a.color2, b.color2, sizeof(a.color2)) == 0 &&
                std::memcmp(a.meshUv0, b.meshUv0, sizeof(a.meshUv0)) == 0 &&
                std::memcmp(a.meshUv1, b.meshUv1, sizeof(a.meshUv1)) == 0 &&
                std::memcmp(a.meshUv2, b.meshUv2, sizeof(a.meshUv2)) == 0 &&
                std::memcmp(a.gradientBounds, b.gradientBounds, sizeof(a.gradientBounds)) == 0 &&
                a.gradientAxis == b.gradientAxis && a.gradientTiling == b.gradientTiling &&
                a.gradientScale == b.gradientScale && a.gradientOffset == b.gradientOffset &&
                a.gradientEnabled == b.gradientEnabled &&
                a.clipDescriptorCount == b.clipDescriptorCount &&
                std::memcmp(a.clipDescriptorIndices, b.clipDescriptorIndices, sizeof(a.clipDescriptorIndices)) == 0;
            if (!sameApartFromTex) {
                instancesMatch = false;
                std::printf("[KEYGUIDE] surface=%d instance=%zu differs beyond tex before bounds=%g,%g,%g,%g tex=%g,%g,%g,%g color=%g,%g,%g,%g params=%g,%g,%g,%g\n",
                            static_cast<int>(surface), i, a.bounds[0], a.bounds[1], a.bounds[2], a.bounds[3],
                            a.texture[0], a.texture[1], a.texture[2], a.texture[3],
                            a.color[0], a.color[1], a.color[2], a.color[3],
                            a.params[0], a.params[1], a.params[2], a.params[3]);
                std::printf("[KEYGUIDE] surface=%d instance=%zu differs beyond tex after  bounds=%g,%g,%g,%g tex=%g,%g,%g,%g color=%g,%g,%g,%g params=%g,%g,%g,%g\n",
                            static_cast<int>(surface), i, b.bounds[0], b.bounds[1], b.bounds[2], b.bounds[3],
                            b.texture[0], b.texture[1], b.texture[2], b.texture[3],
                            b.color[0], b.color[1], b.color[2], b.color[3],
                            b.params[0], b.params[1], b.params[2], b.params[3]);
                std::printf("[KEYGUIDE] surface=%d instance=%zu extent before=%g,%g after=%g,%g (must match within 1e-5)\n",
                            static_cast<int>(surface), i,
                            a.texture[2] - a.texture[0], a.texture[3] - a.texture[1],
                            b.texture[2] - b.texture[0], b.texture[3] - b.texture[1]);
                break;
            }
            if (std::memcmp(a.texture, b.texture, sizeof(a.texture)) != 0)
                // 允许的重定位：四个角点一起移动，内容范围 extent 保持相同，其余字段完全相同。
                // Allowed relocation: all four corners move together, the content extent stays equal and
                // every other field is identical.
                std::printf("[KEYGUIDE] surface=%d instance=%zu relocated tex=%g,%g,%g,%g -> %g,%g,%g,%g extent=%g,%g (all other fields identical)\n",
                            static_cast<int>(surface), i,
                            a.texture[0], a.texture[1], a.texture[2], a.texture[3],
                            b.texture[0], b.texture[1], b.texture[2], b.texture[3],
                            a.texture[2] - a.texture[0], a.texture[3] - a.texture[1]);
        }
        if (beforeInstances.size() != afterInstances.size())
            std::printf("[KEYGUIDE] surface=%d instance count before=%zu after=%zu\n",
                        static_cast<int>(surface), beforeInstances.size(), afterInstances.size());
        NATIVE_CHECK(instancesMatch);
        // 像素层：(2) 内部字节一致、(3) 整帧最大差 ≤ 1；同时打印差异统计（数量/最大差位置/墨迹总量），
        // 失败无需重建即可定位。
        // Pixel layer: (2) interior byte-identity, (3) whole-frame max delta ≤ 1; diff statistics (count /
        // max-delta location / ink mass) are printed so a failure is diagnosable without a rebuild.
        const cmm::gfx::Rect glowDev = beforeInstances.empty()
            ? cmm::gfx::MakeRect(25.375f, 25.375f, 226.0f, surface == Surface::Keyguide ? 75.375f : 26.625f)
            : cmm::gfx::MakeRect(beforeInstances[0].bounds[0], beforeInstances[0].bounds[1],
                                 beforeInstances[0].bounds[2], beforeInstances[0].bounds[3]);
        size_t diffPixels = 0, interiorDiffPixels = 0, maxDeltaPixel = 0;
        int maxDelta = 0, maxDeltaChannel = 0;
        std::uint64_t massBefore = 0, massAfter = 0;
        for (size_t p = 0; p + 3 < before.size() && p + 3 < after.size(); p += 4) {
            massBefore += before[p + 3];
            massAfter += after[p + 3];
            const size_t pixel = p / 4;
            const float cx = float(pixel % 320) + 0.5f;
            const float cy = float(pixel / 320) + 0.5f;
            const bool interior = cx > glowDev.left + 2.0f && cx < glowDev.right - 2.0f &&
                                  cy > glowDev.top + 2.0f && cy < glowDev.bottom - 2.0f;
            bool differs = false;
            for (int ch = 0; ch < 4; ++ch) {
                const int delta = int(before[p + ch]) - int(after[p + ch]);
                if (!delta) continue;
                differs = true;
                const int magnitude = delta < 0 ? -delta : delta;
                if (magnitude > maxDelta) { maxDelta = magnitude; maxDeltaPixel = pixel; maxDeltaChannel = ch; }
            }
            if (differs) {
                ++diffPixels;
                if (interior) ++interiorDiffPixels;
            }
        }
        if (diffPixels)
            std::printf("[KEYGUIDE] surface=%d pixels diff=%zu interiorDiff=%zu maxDelta=%d at pixel=%zu ch=%d mass=%llu->%llu\n",
                        static_cast<int>(surface), diffPixels, interiorDiffPixels, maxDelta, maxDeltaPixel,
                        maxDeltaChannel, static_cast<unsigned long long>(massBefore),
                        static_cast<unsigned long long>(massAfter));
        NATIVE_CHECK(interiorDiffPixels == 0);
        NATIVE_CHECK(maxDelta <= 1);
    }
    // 回归：小填充在裁剪内不得溢出。3px 高的位图画刷填充（128px 瓦片）只允许在填充矩形与活动裁剪的
    // 交集内上色，同时填充矩形内必须确实被绘制（修复不得把填充画没）。对应 FillRectangleBitmap 曾把
    // 完整瓦片矩形发射出去且丢弃裁剪的缺陷。
    // Regression: a small fill inside a clip must not spill. A 3px-tall bitmap-brush fill (128px tiles) may
    // only paint inside the intersection of the fill rect and the active clip, and the fill rect itself must
    // still be painted (the fix must not erase the fill). Covers the former FillRectangleBitmap defect that
    // emitted full tile rects and discarded the clip.
    {
        std::vector<BYTE> tilePixels(128 * 128 * 4, 255);
        cmm::gfx::Bitmap* tileBitmap = nullptr;
        NATIVE_CHECK(target->CreateBitmapFromPixels(tilePixels.data(), 128, 128, 128 * 4, &tileBitmap) && tileBitmap);
        cmm::gfx::Brush* tileBrush = nullptr;
        NATIVE_CHECK(target->CreateBitmapBrush(tileBitmap, &tileBrush) && tileBrush);
        tileBrush->SetColor(cmm::gfx::MakeColor(0.0f, 0.0f, 0.0f, 1.0f));
        const cmm::gfx::Rect fillRect{20.0f, 50.0f, 120.0f, 53.0f};
        record.Begin();
        target->Clear(cmm::gfx::MakeColor(0, 0, 0, 0));
        target->PushAxisAlignedClip(cmm::gfx::Rect{10.0f, 10.0f, 310.0f, 190.0f});
        target->FillRectangle(fillRect, tileBrush);
        target->PopAxisAlignedClip();
        for (const auto& inst : record.batch.Instances())
            NATIVE_CHECK(inst.bounds[0] >= fillRect.left - 0.01f && inst.bounds[1] >= fillRect.top - 0.01f &&
                         inst.bounds[2] <= fillRect.right + 0.01f && inst.bounds[3] <= fillRect.bottom + 0.01f);
        std::vector<BYTE> filled(320 * 200 * 4);
        NATIVE_CHECK(capture(filled));
        size_t paintedInside = 0, paintedOutside = 0;
        for (int y = 0; y < 200; ++y)
            for (int x = 0; x < 320; ++x) {
                if (!filled[(size_t(y) * 320 + x) * 4 + 3]) continue;
                if (x >= 20 && x < 120 && y >= 50 && y < 53) ++paintedInside; else ++paintedOutside;
            }
        NATIVE_CHECK(paintedInside > 0 && paintedOutside == 0);
        tileBrush->Release();
        tileBitmap->Release();
    }
    const Surface kinds[]{Surface::TabFocus,Surface::TabLight,Surface::TabLine,Surface::TabHoverLine,Surface::TabFocusLine,
        Surface::ModalBackground,Surface::ModalLine,Surface::ModalLine,Surface::ModalDotsTop,Surface::ModalDotsBottom};
    const cmm::gfx::Rect rects[]{{0,0,160,40},{0,0,240,160},{0,0,160,1},{0,0,160,1},{0,0,160,1},
        {0,0,1100,170},{0,0,1100,1},{0,0,1050,1},{0,0,700,2},{0,0,450,2}};
    // 稳定组件第二次绘制不应重建材质，缓存命中前后的真实像素必须一致。
    // Stable components must not recompose on the second draw, and cache hits must preserve actual pixels.
    std::vector<BYTE> coldPixels(320*200*4),warmPixels(coldPixels.size());
    std::uint64_t warmBuilds=0;
    for (int pass=0;pass<2;++pass) {
        record.Begin();target->Clear(cmm::gfx::MakeColor(0,0,0,0));
        for (int i=0;i<10;++i) assets.DrawNativeGlow(target,kinds[i],rects[i],.5f);
        NATIVE_CHECK(record.batch.AcceptedAll());
        auto& pixels=pass ? warmPixels : coldPixels;
        NATIVE_CHECK(capture(pixels));
        if (!pass) warmBuilds=assets.NativeSurfaceBuildCount();
        else NATIVE_CHECK(assets.NativeSurfaceBuildCount()==warmBuilds && warmPixels==coldPixels);
    }
    if (std::getenv("CMM_BENCH_NATIVE_SURFACES")) {
        // 测量页签、弹窗、动态按键并存时的 CPU 合成；不把离线软件目标用时当作游戏帧率。
        // Measure CPU composition with tabs, a modal and animated keyguide together; offline software timings are not game frame rates.
        assets.ReleaseResources();
        NATIVE_CHECK(assets.LoadResources(target,GetModuleHandleW(nullptr)));
        const auto before=assets.NativeSurfaceBuildCount();
        double cpuMs=0;
        for (int frame=0;frame<120;++frame) {
            record.Begin();
            const auto start=std::chrono::steady_clock::now();
            for (int i=0;i<10;++i) assets.DrawNativeGlow(target,kinds[i],rects[i],.5f);
            assets.DrawNativeGlow(target,Surface::Keyguide,{0,0,50.0f+frame,40},.8f,frame*.5f);
            cpuMs+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
            NATIVE_CHECK(record.batch.AcceptedAll());
        }
        std::printf("[BENCH] native surfaces: 120 frames, %llu compositions, %.3f ms CPU submission, %.3f ms/frame\n",
            static_cast<unsigned long long>(assets.NativeSurfaceBuildCount()-before),cpuMs,cpuMs/120);
        NATIVE_CHECK(assets.NativeSurfaceBuildCount()-before==130);
    }
    std::vector<BYTE> empty(320*200*4), partial(empty.size()), full(empty.size());
    // 先收集两个 pad 的统计、每帧实例数与 changed/outside 像素包围盒，再统一打印、断言：失败时一次运行
    // 即可看到两种输入设备的实际值，包围盒定位楔形实际落在哪个象限，实例数显示内容是否被图集跳过。
    // Statistics, per-frame instance counts and the changed/outside bounding boxes are collected for both
    // pads, then printed and asserted together: one run shows both input devices' actuals, the boxes locate
    // which quadrant the wedge actually landed in, and the instance counts show whether content was skipped.
    unsigned changedArr[2]{}, outsideArr[2]{}, fullChangedArr[2]{};
    size_t instancesArr[2][3]{};
    float bgTexArr[2][3][4]{}, bgBoundsArr[2][3][4]{};
    int bboxArr[2][2][4]{};
    for (bool pad : {false,true}) {
        const int pi = pad ? 1 : 0;
        for (int frame=0; frame<3; ++frame) {
            record.Begin(); target->Clear(cmm::gfx::MakeColor(0,0,0,0));
            assets.DrawKeyProgress(target,{40,40,120,120},pad,frame==0 ? 0.0f : frame==1 ? .25f : 1.0f);
            NATIVE_CHECK(record.batch.AcceptedAll());
            auto& pixels=frame==0 ? empty : frame==1 ? partial : full;
            NATIVE_CHECK(capture(pixels));
            const auto inst = record.Instances();
            instancesArr[pi][frame]=inst.size();
            if (!inst.empty()) {
                // 首个实例是背景精灵：记录其图集角点与目标矩形，用于比较 empty 与 partial 两帧是否一致。
                // The first instance is the background sprite: record its atlas corners and destination
                // rect to compare the empty and partial frames.
                std::memcpy(bgTexArr[pi][frame], inst[0].texture, sizeof(inst[0].texture));
                std::memcpy(bgBoundsArr[pi][frame], inst[0].bounds, sizeof(inst[0].bounds));
            }
        }
        unsigned changed=0, outside=0, fullChanged=0;
        int cb[4]{160,160,-1,-1}, ob[4]{160,160,-1,-1};
        for (int y=0;y<160;++y) for (int x=0;x<160;++x) {
            const auto p=(y*320+x)*4;
            if (partial[p]!=empty[p] || partial[p+3]!=empty[p+3]) {
                ++changed;
                if (x<cb[0]) cb[0]=x; if (y<cb[1]) cb[1]=y; if (x>cb[2]) cb[2]=x; if (y>cb[3]) cb[3]=y;
                if (x<79 || y>80) {
                    ++outside;
                    if (x<ob[0]) ob[0]=x; if (y<ob[1]) ob[1]=y; if (x>ob[2]) ob[2]=x; if (y>ob[3]) ob[3]=y;
                }
            }
            if (full[p]!=empty[p] || full[p+3]!=empty[p+3]) ++fullChanged;
        }
        changedArr[pi]=changed; outsideArr[pi]=outside; fullChangedArr[pi]=fullChanged;
        std::memcpy(bboxArr[pi][0],cb,sizeof(cb)); std::memcpy(bboxArr[pi][1],ob,sizeof(ob));
    }
    for (int pi=0; pi<2; ++pi) {
        std::printf("[KEYGUIDE] progress pad=%d changed=%u outside=%u fullChanged=%u instances=%zu,%zu,%zu changedBox=%d,%d,%d,%d outsideBox=%d,%d,%d,%d\n",
                    pi, changedArr[pi], outsideArr[pi], fullChangedArr[pi],
                    instancesArr[pi][0], instancesArr[pi][1], instancesArr[pi][2],
                    bboxArr[pi][0][0], bboxArr[pi][0][1], bboxArr[pi][0][2], bboxArr[pi][0][3],
                    bboxArr[pi][1][0], bboxArr[pi][1][1], bboxArr[pi][1][2], bboxArr[pi][1][3]);
        std::printf("[KEYGUIDE] progress pad=%d bg tex empty=%g,%g,%g,%g partial=%g,%g,%g,%g bounds empty=%g,%g,%g,%g partial=%g,%g,%g,%g\n",
                    pi,
                    bgTexArr[pi][0][0], bgTexArr[pi][0][1], bgTexArr[pi][0][2], bgTexArr[pi][0][3],
                    bgTexArr[pi][1][0], bgTexArr[pi][1][1], bgTexArr[pi][1][2], bgTexArr[pi][1][3],
                    bgBoundsArr[pi][0][0], bgBoundsArr[pi][0][1], bgBoundsArr[pi][0][2], bgBoundsArr[pi][0][3],
                    bgBoundsArr[pi][1][0], bgBoundsArr[pi][1][1], bgBoundsArr[pi][1][2], bgBoundsArr[pi][1][3]);
    }
    // 属性：progress 0→0.25 之间只允许楔形所在的右上象限变化；背景精灵以相同精灵、相同矩形、相同
    // 不透明度、同一缓存裁剪绘制，两帧必须逐字节一致——任何其他变化像素都是产品侧不稳定，而非几何。
    // Property: between progress 0 and 0.25 only the wedge's top-right quadrant may change; the background
    // sprite is drawn with the same sprite, rect, opacity and cached crop in both frames and must render
    // byte-identically — any other changed pixel is a product-side instability, not geometry.
    for (bool pad : {false,true}) {
        const int pi = pad ? 1 : 0;
        NATIVE_CHECK(changedArr[pi]>50 && outsideArr[pi]<10 && fullChangedArr[pi]>changedArr[pi]*3);
    }
    record.Begin(); target->Clear(cmm::gfx::MakeColor(0,0,0,0));
    assets.DrawNativeGlow(target,OverlayAssets::NativeGlow::Keyguide,{20,20,280,60},.8f);
    assets.DrawNativeGlow(target,OverlayAssets::NativeGlow::TabFocus,{30,80,230,130},.05f);
    assets.DrawNativeGlow(target,OverlayAssets::NativeGlow::TabLight,{30,40,270,190},.04f);
    NATIVE_CHECK(record.batch.AcceptedAll());
    NATIVE_CHECK(capture(partial));
    unsigned bright=0;
    for (int y=20;y<60;++y) for(int x=20;x<280;++x) {
        const auto p=(y*320+x)*4;
        if(partial[p+3]>50) {++bright; NATIVE_CHECK(std::abs(int(partial[p])-partial[p+2])<3);}
    }
    NATIVE_CHECK(bright>20);
    {
        // [GameHTML] keyguide.thtml:40-46：验证真实按钮在空闲、悬停、松开时均不留计时底圈，按下零进度即显示。
        // [GameHTML] keyguide.thtml:40-46: verify the actual button has no idle, hover or released timer ring, and shows it immediately at zero progress on press.
        UiTheme theme;
        theme.EnsureResources(target,GetModuleHandleW(nullptr),"eng");
        RenderContext ctx;
        ctx.dc=target;ctx.theme=&theme;
        // [GameCSS] cdcommon.css:286,301,303,306 和 gamecommon.css:119 方键以 40×40 为起点，超宽屏也只缩放一次。
        // [GameCSS] cdcommon.css:286,301,303,306 and gamecommon.css:119 start at 40×40 with one transform even on ultrawide screens.
        for (unsigned vk : {'V', 'F', 'T', 'X'}) {
            const auto key = KeyIconRectForVK(vk);
            KeyguideButton button;
            button.iconSrc = {key.x, key.y, key.x + key.w, key.y + key.h};
            button.bounds = {60, 60, 180, 100};
            KeyguidePress press;
            Widgets::CaptureKeyguidePress(press, button, 1000);
            NATIVE_CHECK(press.sprite == SpriteId::KeyguidePress_Key && press.icon.left == 60 && press.icon.right == 100);
            for (const auto vp : {ComputeViewportMetrics(1920,1080), ComputeViewportMetrics(2520,1080),
                                  ComputeViewportMetrics(3440,1440), ComputeViewportMetrics(5120,1440)}) {
                ctx.viewport = vp;
                ctx.frameTick = 1125;
                record.Begin();
                target->SetTransform(gfx::Matrix::Scale(vp.scale, vp.scale));
                Widgets::RenderKeyguidePress(ctx, press);
                NATIVE_CHECK(record.Instances().size() == 1);
                const auto& bounds = record.Instances().front().bounds;
                NATIVE_CHECK(std::fabs(bounds[2] - bounds[0] - 40 * 1.65f * 1.076172f * vp.scale) < 0.05f);
                NATIVE_CHECK(std::fabs(bounds[3] - bounds[1] - 40 * 1.65f * 1.076172f * vp.scale) < 0.05f);
            }
            target->SetTransform(gfx::Matrix{});
            ctx.frameTick = 1080;
            record.Begin();
            target->Clear(gfx::MakeColor(0,0,0,0));
            Widgets::RenderKeyguidePress(ctx, press);
            NATIVE_CHECK(capture(partial));
            unsigned white = 0;
            for (std::size_t i = 0; i < partial.size(); i += 4)
                if (partial[i] > 20 && partial[i+1] > 20 && partial[i+2] > 20 && partial[i+3] > 20) ++white;
            NATIVE_CHECK(white > 20);
            ctx.frameTick = 1250;
            record.Begin();
            Widgets::RenderKeyguidePress(ctx, press);
            NATIVE_CHECK(record.Instances().empty());
        }
        for (bool pad : {false,true}) {
            const auto icon=GetSpriteInfo(pad ? SpriteId::Pad_Y : SpriteId::Key_R);
            KeyguideButton button;
            button.iconAtlas=icon.atlas;button.iconSrc=icon.rect;button.bounds={40,40,200,80};
            const auto render=[&](std::vector<BYTE>& pixels) {
                record.Begin();target->Clear(cmm::gfx::MakeColor(0,0,0,0));
                Widgets::RenderKeyguideButton(ctx,button);
                return capture(pixels);
            };
            ctx.mouseValid=false;
            NATIVE_CHECK(render(empty));
            button.holdMs=kResetHoldMs;
            NATIVE_CHECK(render(partial) && partial==empty);
            button.holding=true;
            NATIVE_CHECK(render(partial) && partial!=empty);
            button.holding=false;button.holdProgress=.8f;
            NATIVE_CHECK(render(partial) && partial==empty);
            ctx.mouseValid=true;ctx.mouseX=50;ctx.mouseY=50;
            NATIVE_CHECK(render(partial));
            button.holdMs=0;
            NATIVE_CHECK(render(full) && partial==full);
            // [GameHTML] keyguide.thtml:40-50：长按起始保持既有下划线，遮挡时恢复空闲画面，外边距不响应悬停。
            // [GameHTML] keyguide.thtml:40-50: starting a hold preserves the underline; occlusion restores idle pixels and margins never hover.
            button.holdMs=kSaveHoldMs;button.holding=true;button.holdProgress=0;
            NATIVE_CHECK(render(partial));
            for (int y=70;y<76;++y) for (int x=100;x<190;++x) for (int c=0;c<4;++c)
                NATIVE_CHECK(partial[(y*320+x)*4+c]==full[(y*320+x)*4+c]);
            ctx.keyguidesInteractive=false;
            NATIVE_CHECK(render(partial) && partial==empty);
            ctx.keyguidesInteractive=true;button.holding=false;
            ctx.mouseX=button.bounds.right-2;
            NATIVE_CHECK(render(partial) && partial==empty);
            MouseState marginMouse{};marginMouse.valid=true;marginMouse.leftClicked=true;marginMouse.leftDown=true;
            marginMouse.x=ctx.mouseX;marginMouse.y=ctx.mouseY;
            const auto marginInput=Widgets::ReadKeyguideInput(model,button,{},marginMouse);
            NATIVE_CHECK(!marginInput.hovered && !marginInput.pressed && marginInput.down==0);
        }
        // [GameCSS] keyguide.css:319、templatecommon.css:2975：40px、44px、60px 操作槽应生成相同完整下划线。
        // [GameCSS] keyguide.css:319, templatecommon.css:2975: 40px, 44px and 60px action slots must produce the same complete underline.
        for (const float height : {40.0f,44.0f,60.0f}) {
            record.Begin();target->Clear(cmm::gfx::MakeColor(0,0,0,0));
            Widgets::DrawKeyguideHighlight(ctx,{40,60-height*.5f,200,60+height*.5f},1);
            NATIVE_CHECK(record.batch.AcceptedAll());
            NATIVE_CHECK(capture(partial));
            if (height==40) full=partial;
            else NATIVE_CHECK(partial==full);
        }
        unsigned underlinePixels=0;
        for (int y=73;y<76;++y) for (int x=70;x<170;++x) if (full[(y*320+x)*4+3]>50) ++underlinePixels;
        NATIVE_CHECK(underlinePixels>20);
        {
            UiController layoutController;
            NativeInputTestAccess::Theme(layoutController,target);
            auto& layoutModel=NativeInputTestAccess::Model(layoutController);
            for (bool file : {false,true}) for (auto dev : {InputDevice::KeyboardMouse,InputDevice::Gamepad}) {
                layoutModel.multilineModal.active=!file;layoutModel.fileBrowser.active=file;
                NativeInputTestAccess::Layout(layoutController,dev);
                const auto& confirm=file ? layoutModel.fileBrowser.confirmation.button : layoutModel.multilineModal.confirmation.button;
                const auto& cancel=file ? layoutModel.fileBrowser.cancelButton : layoutModel.multilineModal.cancelButton;
                const auto hit=file ? layoutModel.fileBrowser.confirmBtnBounds : layoutModel.multilineModal.confirmBtnBounds;
                NATIVE_CHECK(confirm.bounds.bottom-confirm.bounds.top==40 && cancel.bounds.bottom-cancel.bounds.top==40);
                NATIVE_CHECK(std::abs(cancel.bounds.left-confirm.bounds.right-25)<.01f);
                NATIVE_CHECK(hit.left==confirm.bounds.left && hit.right==confirm.bounds.right-Layout::kKeyguideGroupRightMargin);
                NATIVE_CHECK(Widgets::HitTestKeyguide(confirm,(hit.left+hit.right)*.5f,(hit.top+hit.bottom)*.5f));
            }
        }
        {
            // [GameCSS] keyguide.css:317,327-329：移入、移出、重入及键鼠切换沿用同一目标与 150ms 动画。
            // [GameCSS] keyguide.css:317,327-329: entry, exit, reentry and navigation switching share one target and the 150ms animation.
            ModalActionBar bar;
            KeyguideButton first,second;first.bounds={10,10,110,50};second.bounds={135,10,235,50};
            bar.keyguides={first,second};
            MouseState pointer{};pointer.valid=true;pointer.moved=true;pointer.x=150;pointer.y=30;
            Widgets::UpdateModalKeyguideFocus(bar,{},pointer);
            NATIVE_CHECK(Widgets::ModalKeyguideHighlightIndex(bar,pointer)==1);
            int previous=-1;ULONGLONG started=0;
            NATIVE_CHECK(Widgets::UpdateKeyguideHighlight(1,100,previous,started)==0);
            NATIVE_CHECK(Widgets::UpdateKeyguideHighlight(1,175,previous,started)==.5f);
            NATIVE_CHECK(Widgets::UpdateKeyguideHighlight(1,250,previous,started)==1);
            pointer.x=250;
            NATIVE_CHECK(Widgets::ModalKeyguideHighlightIndex(bar,pointer)==-1);
            NATIVE_CHECK(Widgets::UpdateKeyguideHighlight(-1,260,previous,started)==0);
            NATIVE_CHECK(Widgets::UpdateKeyguideHighlight(1,270,previous,started)==0);
            pointer.moved=false;pointer.x=150;
            Widgets::UpdateModalKeyguideFocus(bar,{OverlayAction::NavLeft},pointer);
            NATIVE_CHECK(Widgets::ModalKeyguideHighlightIndex(bar,pointer)==0);
            pointer.valid=false;
            NATIVE_CHECK(Widgets::ModalKeyguideHighlightIndex(bar,pointer)==0);
        }
        // 保存通知合并模组名与正文后扩展文字区，使用实际字体检查示例保持一行。
        // Save notices expand their text area after joining the mod name and message; verify the example stays on one line with the actual font.
        {
            const std::string message = "Crimson FastLoad 设置已保存，部分更改将在重启游戏后生效。";
            ModalActionBar notice;
            cmm::gfx::Rect bounds{};
            Widgets::LayoutMessageModal(theme, ComputeViewportMetrics(1920,1080), InputDevice::KeyboardMouse,
                notice, bounds, message, {"Close"}, false, true);
            gfx::TextLayoutHolder layout(theme.AcquireTextLayout(Utf8ToWide(message), theme.FormatModalBody(),
                                                                 notice.messageWidth, 300));
            NATIVE_CHECK(layout && layout->GetMetrics().lineCount == 1);
            // A one-line layout alone can pass with missing glyphs.
            if (!OpenInstalledFont(L"Segoe UI") && OpenInstalledFont(L"SimSun")) {
                const auto* fonts = theme.FormatModalBody()->Fonts();
                NATIVE_CHECK(fonts);
                for (const auto ch : Utf8ToWide(message)) {
                    unsigned face = 0;
                    std::uint32_t glyph = 0;
                    NATIVE_CHECK(fonts->Resolve(ch, face, glyph) && glyph != 0);
                }
                std::printf("[PASS] Mixed-script notice glyph coverage without Segoe UI\n");
            }
        }
        // 紧凑候选条首项贴合背景，并将鼠标命中交给窗口线程；点击不提交或关闭底层编辑器。
        // The compact strip starts flush with its first item and routes clicks to the window thread without committing or closing the editor.
        ctx.model=&model;ctx.viewport=ComputeViewportMetrics(320,200);
        model.isEditingText=true;model.Editor().text="unchanged";
        model.imeCandidates.visible=true;model.imeCandidates.candidates={"i","another"};
        model.imeCandidates.totalCount=2;
        model.imeCaretDesignX=50;model.imeCaretDesignY=25;model.imeCaretDesignH=20;
        record.Begin();target->Clear(cmm::gfx::MakeColor(0,0,0,0));
        Widgets::RenderImeCandidatePopup(ctx);
        NATIVE_CHECK(record.batch.AcceptedAll());
        NATIVE_CHECK(model.imeCandidateHits.size()==2);
        const auto hit=model.imeCandidateHits[0].first;
        NATIVE_CHECK(hit.bottom-hit.top==30);
        const auto secondHit=model.imeCandidateHits[1].first;
        const float popupGap=cmm::ime::KeyboardCandidateGap();
        const auto popupItems=Widgets::LayoutImeCandidates(
            theme,model.imeCandidates,ComputeViewportMetrics(320,200).viewW-48,true,popupGap);
        NATIVE_CHECK(popupItems.size()==2);
        NATIVE_CHECK(std::fabs(hit.right-hit.left-popupItems[0].width)<.01f);
        NATIVE_CHECK(std::fabs(secondHit.left-hit.left-popupItems[0].width-popupGap)<.01f);
        NATIVE_CHECK(std::fabs(secondHit.right-secondHit.left-popupItems[1].width)<.01f);
        NATIVE_CHECK(popupItems[0].width<popupItems[1].width);
        NATIVE_CHECK(capture(partial));
        const int hx=int(hit.left),hy=int(hit.top);
        // 词框本身可选中，文字与选中背景的 8px 留白不影响命中范围。
        // The full word box is selectable; its 8px text inset does not reduce the hit area.
        NATIVE_CHECK(partial[(hy*320+hx+8)*4+3]>0 && partial[(hy*320+hx-1)*4+3]==0 &&
            partial[((hy-1)*320+hx+8)*4+3]==0);
        // 页数变化不能再影响候选宽度或像素；长词优先，后续候选只在完整放得下时显示。
        // Page counts must no longer affect candidate widths or pixels; long entries take priority and later candidates appear only when they fit completely.
        model.imeCandidates.pageCount=33;
        record.Begin();target->Clear(cmm::gfx::MakeColor(0,0,0,0));
        Widgets::RenderImeCandidatePopup(ctx);
        NATIVE_CHECK(record.batch.AcceptedAll());
        NATIVE_CHECK(capture(full) && full==partial);
        ImeCandidateSnapshot lengths{};lengths.visible=true;lengths.pageStart=9;
        lengths.candidates={std::string(65,'W'),"i","short"};
        auto sized=Widgets::LayoutImeCandidates(theme,lengths,1800,true);
        NATIVE_CHECK(sized.size()==3 && sized[0].width>760 && sized[0].width>sized[1].width);
        // 每个候选容器由实际标签宽度与两侧内边距组成，长词不被后续候选压缩。
        // Each container combines its measured label with both insets, without shrinking a long word for later candidates.
        for (const auto& item : sized)
            NATIVE_CHECK(item.textWidth>0 && item.inset>=4.0f &&
                         std::fabs(item.width-item.textWidth-item.inset*2.0f)<.01f);
        const float firstWidth=sized[0].width;
        sized=Widgets::LayoutImeCandidates(theme,lengths,firstWidth+1,true);
        NATIVE_CHECK(sized.size()==1 && sized[0].width==firstWidth && sized[0].index==9);
        lengths.candidates[0]=std::string(400,'W');
        sized=Widgets::LayoutImeCandidates(theme,lengths,1200,true);
        NATIVE_CHECK(sized.size()==1 && sized[0].width==1200 && sized[0].index==9);
        lengths.selectedInPage=1;
        sized=Widgets::LayoutImeCandidates(theme,lengths,1200,true);
        NATIVE_CHECK(sized.size()==2 && sized[0].index==10 && sized[0].width<1200);
        lengths.candidates={"i"};lengths.selectedInPage=0;
        sized=Widgets::LayoutImeCandidates(theme,lengths,1200,true);
        NATIVE_CHECK(sized.size()==1 && sized[0].width<100 && sized[0].textWidth>0 &&
            std::fabs(sized[0].width-sized[0].textWidth-sized[0].inset*2.0f)<.01f);
        const HWND candidateWindow=CreateWindowExW(0,L"STATIC",L"candidate routing test",0,0,0,1,1,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);
        NATIVE_CHECK(candidateWindow!=nullptr);
        input.AttachToWindow(candidateWindow);input.SetTextEditing(true);
        TsfImeManager::Instance().SetImmFallbackSnapshot(model.imeCandidates);
        mouse={};mouse.valid=true;mouse.leftClicked=true;mouse.x=hit.left+2;mouse.y=hit.top+2;
        NativeInputTestAccess::Edit(controller,mouse);
        MSG candidateMessage{};
        NATIVE_CHECK(PeekMessageW(&candidateMessage,candidateWindow,WM_APP+0x436,WM_APP+0x436,PM_REMOVE) && candidateMessage.wParam==0);
        NATIVE_CHECK(model.isEditingText && model.Editor().text=="unchanged");
        // 有候选时底部箭头翻页，没有候选时仍移动编辑光标。
        // Bottom arrows page candidates while visible and otherwise move the editor caret.
        for (const auto kind : {VirtualKeyKind::MoveLeft,VirtualKeyKind::MoveRight}) {
            NativeInputTestAccess::Key(controller,kind);
            NATIVE_CHECK(PeekMessageW(&candidateMessage,candidateWindow,WM_APP+0x435,WM_APP+0x435,PM_REMOVE));
            NATIVE_CHECK((candidateMessage.wParam&0xff)==(kind==VirtualKeyKind::MoveLeft ? VK_PRIOR : VK_NEXT));
        }
        model.imeCandidates={};model.imeActive=false;model.Editor().caret=model.Editor().anchor=3;
        NativeInputTestAccess::Key(controller,VirtualKeyKind::MoveLeft);
        NATIVE_CHECK(model.Editor().caret==2);
        NativeInputTestAccess::Key(controller,VirtualKeyKind::MoveRight);
        NATIVE_CHECK(model.Editor().caret==3);
        input.SetTextEditing(false);input.DetachFromWindow();DestroyWindow(candidateWindow);input.Reset();
        model.isEditingText=false;model.imeCandidates={};
        {
            // 清空及退出走真实删除事件、手柄和鼠标路由；退出快照必须保留关闭前文本。
            // Clear and close use real deletion events, gamepad and mouse routes; exit snapshots must retain the previous text.
            TsfImeManager::Instance().SetImmFallbackSnapshot({});
            UiController searchController;
            searchController.Initialize(target,GetModuleHandleW(nullptr));
            NativeInputTestAccess::Theme(searchController,target);
            auto& searchModel=searchController.TestModel();
            NativeInputTestAccess::Search(searchController);
            NativeInputTestAccess::Layout(searchController,InputDevice::KeyboardMouse);
            NATIVE_CHECK(searchModel.search.actions.keyguides.size()==2 && searchModel.keyguides.empty());
            const auto setQuery=[&] {
                searchModel.Editor().text=searchModel.search.query="query";
                searchModel.Editor().caret=searchModel.Editor().anchor=5;
            };
            setQuery();
            // WM_CLEAR 与 Delete 共用编辑事件，测试不读取操作者此刻按住的 Shift 等物理按键。
            // WM_CLEAR shares Delete's edit event without reading the operator's currently held physical modifiers such as Shift.
            input.HandleWin32Message(nullptr,WM_CLEAR,0,0);
            NativeInputTestAccess::SearchInput(searchController);
            NATIVE_CHECK(searchModel.search.active && searchModel.search.query.empty() && searchModel.Editor().text.empty());
            setQuery();
            NativeInputTestAccess::SearchInput(searchController,{OverlayAction::ResetDefault});
            NATIVE_CHECK(searchModel.Editor().text.empty());
            setQuery();
            const auto click=[&](int index) {
                const auto bounds=searchModel.search.actions.keyguides[index].bounds;
                MouseState m{};m.valid=m.leftClicked=true;
                m.x=(bounds.left+bounds.right)*.5f;m.y=(bounds.top+bounds.bottom)*.5f;
                NativeInputTestAccess::SearchInput(searchController,{},m);
            };
            click(0);
            NATIVE_CHECK(searchModel.Editor().text.empty());
            setQuery();click(1);
            const auto* exit=NativeInputTestAccess::Exit(searchController,3);
            NATIVE_CHECK(!searchModel.search.active && exit && exit->search.active && exit->Editor().text=="query");
            NativeInputTestAccess::Search(searchController);
            NATIVE_CHECK(!NativeInputTestAccess::Exit(searchController,3));
            searchController.NotifyOpened();
            NATIVE_CHECK(!NativeInputTestAccess::Exit(searchController,3) && !searchModel.search.active);
            searchModel.savePrompt.active=true;
            NativeInputTestAccess::Close(searchController,1);
            searchModel.confirmModal.active=true;searchModel.confirmModal.message_utf8="Keep this message";
            NativeInputTestAccess::Close(searchController,2);
            searchModel.isEditingText=searchModel.multilineModal.active=true;
            searchModel.Editor().text="unsaved\ntext";
            NativeInputTestAccess::Close(searchController,4);
            searchModel.fileBrowser.active=true;searchModel.fileBrowser.currentDir="C:\\";
            NativeInputTestAccess::Close(searchController,5);
            NATIVE_CHECK(NativeInputTestAccess::Exit(searchController,1)->savePrompt.active);
            NATIVE_CHECK(NativeInputTestAccess::Exit(searchController,2)->confirmModal.message_utf8=="Keep this message");
            NATIVE_CHECK(NativeInputTestAccess::Exit(searchController,4)->Editor().text=="unsaved\ntext");
            NATIVE_CHECK(NativeInputTestAccess::Exit(searchController,5)->fileBrowser.currentDir=="C:\\");
            NativeInputTestAccess::Expire(searchController);
            record.Begin();
            NATIVE_CHECK(searchController.RenderFrame(target, cmm::ui::ComputeViewportMetrics(1920, 1080),"eng"));
            NATIVE_CHECK(record.batch.AcceptedAll());
            for (unsigned id=1;id<=5;++id) NATIVE_CHECK(!NativeInputTestAccess::Exit(searchController,id));
            input.Reset();input.SetTextEditing(false);
        }
        theme.Release();
    }
    if (std::getenv("CMM_DUMP_FRAMES")) {
        // 导出实际共用组件的离线预览；不将该图当作游戏实机截图。
        // Export an offline preview of the actual shared components, not a live game capture.
        test::GfxRecord previewRecord;
        previewRecord.Attach(1280,760);
        auto* target = &previewRecord.surface;
        FontLoader::Instance().Initialize(nullptr,L"C:/Program Files (x86)/Steam/steamapps/common/Crimson Desert");
        UiTheme theme;
        theme.EnsureResources(target,GetModuleHandleW(nullptr),"zho-cn");
        RenderContext ctx;
        UiModel preview;
        preview.activeTabIndex=0;
        ctx.dc=target;ctx.theme=&theme;ctx.model=&preview;
        ctx.tabInProgress=1;ctx.tabLightPulse=.2f;ctx.tabHoverAlpha=1;
        previewRecord.Begin(); target->Clear(cmm::gfx::MakeColor(.10f,.11f,.12f,1));
        TabItem tab;tab.display_title="常规";tab.bounds={85,97,245,118};
        Widgets::RenderTabHeader(ctx,tab,0);
        tab.display_title="画面";tab.bounds={245,97,405,118};
        ctx.mouseValid=true;ctx.mouseX=300;ctx.mouseY=105;
        Widgets::RenderTabHeader(ctx,tab,1);
        tab.display_title="控制";tab.bounds={405,97,565,118};
        Widgets::RenderTabHeader(ctx,tab,2);
        for (int device=0;device<2;++device) for (int frame=0;frame<4;++frame) {
            const float x=70.0f+frame*210, y=190.0f+device*85;
            const auto id=device ? SpriteId::Pad_Y : SpriteId::Key_R;
            const auto icon=GetSpriteInfo(id);
            KeyguideButton button;
            button.iconAtlas=icon.atlas;button.iconSrc=icon.rect;button.bounds={x,y,x+165,y+40};
            button.label=L"恢复默认";button.holdMs=kResetHoldMs;
            button.holding=frame!=0;button.holdProgress=frame/3.0f;
            ctx.mouseValid=false;
            Widgets::RenderKeyguideButton(ctx,button);
        }
        preview.confirmModal.active=true;
        preview.confirmModal.title_utf8="未保存的更改";
        preview.confirmModal.message_utf8="当前存在尚未保存的配置修改，是否在离开前保存？";
        preview.confirmModal.panelBounds={90,400,1190,570};
        for (int i=0;i<3;++i) {
            KeyguideButton key;
            const auto icon=KeyIconRectForVK(i==0 ? VK_SPACE : i==1 ? 'R' : VK_ESCAPE);
            key.iconAtlas=AtlasId::Keyguide01;key.iconSrc={icon.x,icon.y,icon.x+icon.w,icon.y+icon.h};
            key.label=i==0 ? L"保存" : i==1 ? L"不保存" : L"取消";
            key.holdMs=i==0 ? kSaveHoldMs : i==1 ? kResetHoldMs : 0;
            preview.confirmModal.keyguides.push_back(key);
        }
        preview.confirmModal.holds[0].running=true;preview.confirmModal.holds[0].progress=.6f;
        Widgets::LayoutModalKeyguides(theme,preview.confirmModal,preview.confirmModal.panelBounds);
        ctx.modalBtnAlpha=1;
        Widgets::RenderConfirmModal(ctx);
        preview.isEditingText=true;preview.imeCandidates.visible=true;
        preview.imeCandidates.candidates={"你好","拟好","你号","你"};
        preview.imeCandidates.totalCount=4;
        preview.imeCaretDesignX=100;preview.imeCaretDesignY=620;preview.imeCaretDesignH=20;
        ctx.viewport=ComputeViewportMetrics(1280,760);ctx.viewport.viewW=1280;ctx.viewport.viewH=760;
        Widgets::RenderImeCandidatePopup(ctx);
        NATIVE_CHECK(previewRecord.batch.AcceptedAll());
        const auto directory=std::filesystem::current_path()/L"build";
        std::filesystem::create_directories(directory);
        const auto filename=directory/L"native-modal-ime-preview.png";
        test::HeadlessTarget previewFrame;
        previewFrame.Resize(1280,760);
        NATIVE_CHECK(previewFrame.Draw(previewRecord.batch));
        NATIVE_CHECK(test::WritePng(filename.string().c_str(), previewFrame.Pixels().data(), 1280, 760));
        theme.Release(); FontLoader::Instance().Shutdown();
    }
    {
        // 验证从模组菜单进入模组页面（即使 activeTabIndex 同为 0）及返回模组菜单时都会重启页签切换动画，
        // 且不会错误播放上一页签栏的退出动画；同一模组内切换页签则保留退出页签下标。
        // Verify that entering a mod page from the mod menu (even when activeTabIndex stays 0) and returning
        // to the mod menu both restart the tab transition without replaying an exiting tab from the old bar,
        // while switching tabs within the same mod preserves tabExitingIndex.
        static ULONGLONG s_tabAnimFakeTick = 500;
        auto& registry = ModRegistry::Instance();
        registry.Clear();
        CrimsonModRegistration modReg{};
        modReg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
        modReg.struct_size = sizeof(modReg);
        modReg.mod_id = "tab_anim_mod";
        modReg.fallback_name = "Tab Anim Mod";
        modReg.get_tabs = [](const char*, CrimsonModTabList* out, void*) -> int {
            static CrimsonModTabDescriptor tabs[] = {
                {"general", "General"},
                {"advanced", "Advanced"}
            };
            out->tabs = tabs;
            out->tab_count = 2;
            return 1;
        };
        modReg.get_tab_content = [](const char*, const char*, CrimsonModTabContent* out, void*) -> int {
            out->sections = nullptr;
            out->section_count = 0;
            return 1;
        };
        NATIVE_CHECK(registry.RegisterMod(&modReg));

        test::GfxRecord animRecord;
        animRecord.Attach(1920, 1080);
        UiController animCtrl;
        animCtrl.Initialize(&animRecord.surface, GetModuleHandleW(nullptr));
        NativeInputTestAccess::SetClock(animCtrl, []() -> ULONGLONG { return s_tabAnimFakeTick; });
        auto& animModel = NativeInputTestAccess::Model(animCtrl);

        // 第 1 帧停留在模组菜单（activeTabIndex == 0）
        // Frame 1 on the mod menu (activeTabIndex == 0)
        s_tabAnimFakeTick = 500;
        animRecord.Begin();
        NATIVE_CHECK(animCtrl.RenderFrame(&animRecord.surface, cmm::ui::ComputeViewportMetrics(1920, 1080), "eng"));
        NATIVE_CHECK(!animModel.inDetail);
        NATIVE_CHECK(animModel.activeTabIndex == 0);
        NATIVE_CHECK(animModel.tabAnimStartTick == 500);
        NATIVE_CHECK(!NativeInputTestAccess::TabHeaderAnimActive(animCtrl));

        // 进入模组页面第 0 个页签：activeTabIndex 仍为 0，列表过渡动画重启，但默认已选中的页签标题不播放选中动画
        // Enter mod page tab 0: activeTabIndex stays 0, list transition restarts, and the default-selected tab header skips the checked animation
        s_tabAnimFakeTick = 1000;
        NATIVE_CHECK(NativeInputTestAccess::SelectTab(animCtrl, "tab_anim_mod", "general"));
        animRecord.Begin();
        NATIVE_CHECK(animCtrl.RenderFrame(&animRecord.surface, cmm::ui::ComputeViewportMetrics(1920, 1080), "eng"));
        NATIVE_CHECK(animModel.inDetail);
        NATIVE_CHECK(animModel.activeTabIndex == 0);
        NATIVE_CHECK(animModel.tabAnimStartTick == 1000);
        NATIVE_CHECK(animModel.tabExitingIndex == SIZE_MAX);
        NATIVE_CHECK(!NativeInputTestAccess::TabHeaderAnimActive(animCtrl));

        // 同一模组内切换到第 1 个页签：重启页签动画并记录退出页签为 0，同时播放页签标题选中动画
        // Switch to tab 1 within the same mod: restarts the tab animation, records tab 0 as exiting, and plays the tab-header checked animation
        s_tabAnimFakeTick = 1500;
        NATIVE_CHECK(NativeInputTestAccess::SelectTab(animCtrl, "tab_anim_mod", "advanced"));
        animRecord.Begin();
        NATIVE_CHECK(animCtrl.RenderFrame(&animRecord.surface, cmm::ui::ComputeViewportMetrics(1920, 1080), "eng"));
        NATIVE_CHECK(animModel.activeTabIndex == 1);
        NATIVE_CHECK(animModel.tabAnimStartTick == 1500);
        NATIVE_CHECK(animModel.tabExitingIndex == 0);
        NATIVE_CHECK(NativeInputTestAccess::TabHeaderAnimActive(animCtrl));

        // 从模组页面返回模组菜单：重启列表过渡动画且无退出页签，默认页签标题不播放选中动画
        // Return from the mod page to the mod menu: restarts list transition with no exiting tab and no default tab-header checked animation
        s_tabAnimFakeTick = 2000;
        NativeInputTestAccess::ReturnToList(animCtrl);
        animRecord.Begin();
        NATIVE_CHECK(animCtrl.RenderFrame(&animRecord.surface, cmm::ui::ComputeViewportMetrics(1920, 1080), "eng"));
        NATIVE_CHECK(!animModel.inDetail);
        NATIVE_CHECK(animModel.activeTabIndex == 0);
        NATIVE_CHECK(animModel.tabAnimStartTick == 2000);
        NATIVE_CHECK(animModel.tabExitingIndex == SIZE_MAX);
        NATIVE_CHECK(!NativeInputTestAccess::TabHeaderAnimActive(animCtrl));

        // [GameHTML] keyguide.thtml:56-57 进入新页后保留原图标的按压反馈，点击相同提示只执行操作。
        // [GameHTML] keyguide.thtml:56-57 retain the pressed icon across page transitions. Clicking the same guide only acts.
        input.Reset();
        input.SetMenuOpen(true);
        input.SetActiveDevice(InputDevice::KeyboardMouse);
        const auto nextFrame = [&] {
            s_tabAnimFakeTick += 300;
            animRecord.Begin();
            return animCtrl.RenderFrame(&animRecord.surface, ComputeViewportMetrics(1920,1080), "eng");
        };
        NATIVE_CHECK(nextFrame());
        const auto findSearch = [&] {
            return std::find_if(animModel.keyguides.begin(), animModel.keyguides.end(),
                [](const auto& button) { return button.action == OverlayAction::Search; });
        };
        auto search = findSearch();
        NATIVE_CHECK(search != animModel.keyguides.end());
        const auto bounds = search->bounds;
        input.HandleWin32Message(nullptr, WM_LBUTTONDOWN, 0, MAKELPARAM(int(bounds.left + 10), int(bounds.top + 10)));
        NATIVE_CHECK(nextFrame() && animModel.search.active);
        NATIVE_CHECK(!NativeInputTestAccess::Press(animCtrl).tick);
        input.HandleWin32Message(nullptr, WM_LBUTTONUP, 0, MAKELPARAM(int(bounds.left + 10), int(bounds.top + 10)));
        NativeInputTestAccess::Close(animCtrl, 3);
        NATIVE_CHECK(nextFrame());
        search = findSearch();
        NATIVE_CHECK(search != animModel.keyguides.end());
        const float iconLeft = search->bounds.left;
        input.HandleWin32Message(nullptr, WM_KEYDOWN, 'V', 0);
        NATIVE_CHECK(nextFrame() && animModel.search.active && animModel.keyguides.empty());
        NATIVE_CHECK(NativeInputTestAccess::Press(animCtrl).tick == s_tabAnimFakeTick);
        NATIVE_CHECK(NativeInputTestAccess::Press(animCtrl).icon.left == iconLeft);
        input.HandleWin32Message(nullptr, WM_KEYUP, 'V', 0);
        NativeInputTestAccess::Close(animCtrl, 3);
        NATIVE_CHECK(nextFrame());
        input.HandleWin32Message(nullptr, WM_KEYDOWN, 'F', 0);
        NATIVE_CHECK(nextFrame() && NativeInputTestAccess::Press(animCtrl).tick == s_tabAnimFakeTick);
        input.HandleWin32Message(nullptr, WM_KEYUP, 'F', 0);
        input.Reset();
        animCtrl.Release();
        registry.Clear();
    }
    assets.ReleaseResources();
    CoUninitialize();
    std::printf("[PASS] TestNativeKeyguideAndTabs\n");
#undef NATIVE_CHECK
    return 0;
}
