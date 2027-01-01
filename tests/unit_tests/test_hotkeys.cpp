// 使用真实注册表和输入快照验证触发、改键、设备隔离与注销同步。
// Exercise the real registry with input snapshots for triggering, rebinding, device isolation and synchronized removal.
#include "crimson_mod_menu.hpp"
#include "mod_discovery/cmm_registry.h"
#include "overlay/cmm_overlay.h"
#include "overlay/cmm_overlay_input.h"
#include "overlay/cmm_overlay_renderer.h"
#include "test_keyboard_state.h"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <thread>

namespace {
static_assert(sizeof(CrimsonHotkeyListener) == 64 && offsetof(CrimsonHotkeyListener, on_triggered) == 40);
static_assert(sizeof(CrimsonHotkeyEvent) == 56 && offsetof(CrimsonHotkeyEvent, gamepad_index) == 48);
struct Events {
    int count = 0;
    std::string binding, item;
    uint32_t device = 0;
    bool remove_self = false;
};
void Record(const CrimsonHotkeyEvent* event, void* data) {
    auto& events = *static_cast<Events*>(data);
    ++events.count;
    events.binding = event->binding;
    events.item = event->item_key;
    events.device = event->gamepad_index;
    if (events.remove_self) cmm::ModRegistry::Instance().SetHotkeyListener(event->mod_id, event->listener_id, nullptr);
}
std::string keyValue = "F6", padValue = "A";
int LoadTabs(const char*, CrimsonModTabList* out, void*) {
    static CrimsonModTabDescriptor tab{"settings", "Settings"};
    out->tabs = &tab; out->tab_count = 1; return 1;
}
int LoadContent(const char*, const char*, CrimsonModTabContent* out, void*) {
    static CrimsonModSettingItem items[2];
    items[0] = crimson::Keybind("key", "Key", keyValue.c_str());
    items[1] = crimson::GamepadBind("pad", "Pad", padValue.c_str());
    static CrimsonModSection section{"keys", "Keys", items, 2};
    out->sections = &section; out->section_count = 1; return 1;
}
}

int TestHotkeyListeners() {
#define HOTKEY_CHECK(x) do { if (!(x)) { std::fprintf(stderr, "Hotkey check failed at %d: %s\n", __LINE__, #x); return 1; } } while (false)
    auto& registry = cmm::ModRegistry::Instance();
    registry.Clear();
    // 前置测试可能请求自定义页面；完成该请求并关闭，确保输入隔离状态属于本测试。
    // Earlier tests may request custom pages; fulfill and close that request so this test owns its input isolation state.
    cmm::Overlay::Instance().Open();
    cmm::Overlay::Instance().Close();
    cmm::Overlay::Instance().FinishClose();
    cmm::OverlayInput::Instance().Reset();
    CrimsonModMenuApiV1 api{};
    HOTKEY_CHECK(crimson::LoadApi(api));
    HOTKEY_CHECK(CRIMSON_API_HAS(api,set_hotkey_listener) && CRIMSON_API_HAS(api,set_hotkey_enabled));
    crimson::Client client;
    HOTKEY_CHECK(client.Connect() && client.HasHotkeys());
    crimson::Mod mod(client, "hotkey_test");
    CrimsonModRegistration registration{};
    registration.get_tabs = &LoadTabs;
    registration.get_tab_content = &LoadContent;
    HOTKEY_CHECK(mod.Register(registration));
    Events events;
    const char* bindings[] = {"Ctrl+F6", "Gamepad:LeftShoulder,A", "keyboard:ctrl+f6"};
    HOTKEY_CHECK(mod.ListenHotkeys("action", bindings, 3, &Record, &events));
    static std::array<unsigned, XUSER_MAX_COUNT> padReads{};
    padReads.fill(0);
    cmm::OverlayInput::SetXInputReaderForTests([](DWORD user, XINPUT_STATE* pad) -> DWORD {
        ++padReads.at(user);
        *pad = {};
        return user == 1 ? ERROR_SUCCESS : ERROR_DEVICE_NOT_CONNECTED;
    });
    cmm::OverlayInput::Instance().UpdateFrame();
    cmm::OverlayInput::SetXInputReaderForTests(nullptr);
    for (auto count : padReads) HOTKEY_CHECK(count == 1);
    cmm::HotkeyInputSnapshot input;
    input.foreground = true;
    input.connected.fill(true);
    static std::array<unsigned, 256> reads{};
    reads.fill(0);
    auto sampled = input;
    sampled.read_key = [](unsigned key) { ++reads[key]; return false; };
    sampled.foreground = false;
    registry.DispatchHotkeys(sampled);
    HOTKEY_CHECK(reads[VK_F6] == 0);
    sampled.foreground = true;
    registry.DispatchHotkeys(sampled);
    HOTKEY_CHECK(reads[VK_F6] == 1 && reads[VK_CONTROL] == 0 && reads[VK_ESCAPE] == 0);
    sampled.foreground = false;
    registry.DispatchHotkeys(sampled);
    auto sample = [&] { registry.DispatchHotkeys(input); };
    auto release = [&] { input.keys.fill(false); input.pads.fill(0); sample(); };
    // 在打开预览时持续按住同一按键，松开再按才触发第二次。普通监听保持隔离。
    // Holding the opening key across preview entry cannot fire again until release. Ordinary listeners stay blocked.
    {
        Events preview, regular;
        const char* key[] = {"Keyboard:F12"};
        CrimsonHotkeyListener listener{sizeof(listener), key, 1, nullptr, nullptr, &Record, &preview,
                                       CRIMSON_HOTKEY_OWN_PREVIEW, 1};
        HOTKEY_CHECK(mod.SetHotkeyListener("preview", &listener));
        HOTKEY_CHECK(mod.ListenHotkey("ordinary", "F12", &Record, &regular));
        release();
        input.keys[VK_F12] = true;
        sample();
        HOTKEY_CHECK(preview.count == 1 && regular.count == 1);
        CrimsonModCustomPageCallbacks callbacks{};
        HOTKEY_CHECK(registry.OpenCustomPage("hotkey_test", "preview", &callbacks, nullptr, CRIMSON_PAGE_PREVIEW));
        auto& overlay = cmm::Overlay::Instance();
        overlay.Open();
        input.menu_open = true;
        sample();
        HOTKEY_CHECK(preview.count == 1);
        release();
        input.keys[VK_F12] = true;
        sample();
        sample();
        HOTKEY_CHECK(preview.count == 2 && regular.count == 1);
        input.editing = true;
        release();
        input.keys[VK_F12] = true;
        sample();
        input.editing = false;
        sample();
        HOTKEY_CHECK(preview.count == 2);
        HOTKEY_CHECK(registry.CloseCustomPage("hotkey_test"));
        overlay.Close();
        overlay.FinishClose();
        input.menu_open = false;
        sample();
        HOTKEY_CHECK(preview.count == 2);
        HOTKEY_CHECK(mod.SetHotkeyListener("preview", nullptr));
        HOTKEY_CHECK(mod.SetHotkeyListener("ordinary", nullptr));
        input.keys.fill(false);
        input.foreground = false;
        sample();
        input.foreground = true;
    }
    // 初始已按住不触发；释放后重新按下仅触发一次，重复绑定去重。
    // Initially held inputs do not fire; a fresh press fires once and duplicate bindings are deduplicated.
    input.keys[VK_LCONTROL] = input.keys[VK_F6] = true;
    sample(); sample(); HOTKEY_CHECK(events.count == 0);
    release(); input.keys[VK_LCONTROL] = input.keys[VK_F6] = true;
    sample(); sample(); HOTKEY_CHECK(events.count == 1 && events.binding == "Keyboard:Ctrl+F6");
    HOTKEY_CHECK(events.device == CRIMSON_HOTKEY_KEYBOARD_INDEX);
    release(); input.keys[VK_CONTROL] = input.keys[VK_SHIFT] = input.keys[VK_F6] = true;
    sample(); HOTKEY_CHECK(events.count == 1);
    release(); input.pads[0] = XINPUT_GAMEPAD_A; input.pads[1] = XINPUT_GAMEPAD_LEFT_SHOULDER;
    sample(); HOTKEY_CHECK(events.count == 1);
    input.pads[1] |= XINPUT_GAMEPAD_A; sample(); sample();
    HOTKEY_CHECK(events.count == 2 && events.device == 1 && events.binding == "Gamepad:LeftShoulder,A");
    input.pads[3] = input.pads[1]; sample(); HOTKEY_CHECK(events.count == 3 && events.device == 3);

    CrimsonHotkeyListener invalid{sizeof(invalid), bindings, 3, nullptr, nullptr, &Record, &events, 0, 1};
    invalid.struct_size = 0; HOTKEY_CHECK(!mod.SetHotkeyListener("action", &invalid));
    invalid.struct_size = sizeof(invalid); invalid.flags = CRIMSON_HOTKEY_EXACT_GAMEPAD | 4u; HOTKEY_CHECK(!mod.SetHotkeyListener("action", &invalid));
    invalid.flags = 4; HOTKEY_CHECK(!mod.SetHotkeyListener("action", &invalid));
    invalid.flags = 0; invalid.binding_count = 33; HOTKEY_CHECK(!mod.SetHotkeyListener("action", &invalid));
    invalid.binding_count = 1; invalid.bindings = nullptr; HOTKEY_CHECK(!mod.SetHotkeyListener("action", &invalid));
    HOTKEY_CHECK(!mod.ListenHotkey("action", "Gamepad:Ctrl+A", &Record, &events));
    HOTKEY_CHECK(!mod.ListenHotkey("action", "F6+F7", &Record, &events));
    HOTKEY_CHECK(!mod.ListenHotkey("action", "", &Record, &events));
    HOTKEY_CHECK(!mod.ListenHotkey("action", "F6", nullptr));
    HOTKEY_CHECK(!api.set_hotkey_listener("missing", "action", &invalid));
    HOTKEY_CHECK(!api.set_hotkey_listener(nullptr, "action", nullptr));
    HOTKEY_CHECK(api.set_hotkey_enabled("hotkey_test", "action", 2));
    HOTKEY_CHECK(!mod.SetHotkeyEnabled("absent", true));
    invalid.bindings = bindings; invalid.tab_key = "settings"; invalid.item_key = "key";
    HOTKEY_CHECK(!mod.SetHotkeyListener("action", &invalid));
    release(); input.keys[VK_CONTROL] = input.keys[VK_F6] = true; sample();
    HOTKEY_CHECK(events.count == 4);

    HOTKEY_CHECK(mod.SetHotkeyEnabled("action", false)); release();
    input.keys[VK_CONTROL] = input.keys[VK_F6] = true; sample();
    HOTKEY_CHECK(mod.SetHotkeyEnabled("action", true)); sample(); HOTKEY_CHECK(events.count == 4);
    release(); input.keys[VK_CONTROL] = input.keys[VK_F6] = true; sample(); HOTKEY_CHECK(events.count == 5);
    HOTKEY_CHECK(mod.ListenHotkey("action", "F7", &Record, &events));
    release(); input.keys[VK_CONTROL] = input.keys[VK_F6] = true; sample(); HOTKEY_CHECK(events.count == 5);
    release(); input.keys[VK_F7] = true; sample(); HOTKEY_CHECK(events.count == 6);
    for (bool* suppressed : {&input.menu_open, &input.editing, &input.capturing, &input.dialog}) {
        *suppressed = true; release(); input.keys[VK_F7] = true; sample();
        *suppressed = false; sample(); HOTKEY_CHECK(events.count == 6);
    }
    input.foreground = false; release(); input.keys[VK_F7] = true; sample();
    input.foreground = true; sample(); HOTKEY_CHECK(events.count == 6);
    release(); input.keys[VK_F7] = true; sample(); HOTKEY_CHECK(events.count == 7);
    input.menu_open = true; release(); input.keys[VK_F7] = true; sample(); HOTKEY_CHECK(events.count == 7);
    input.editing = true; release(); input.keys[VK_F7] = true; sample(); HOTKEY_CHECK(events.count == 7);
    input.editing = input.menu_open = false;
    sample(); HOTKEY_CHECK(events.count == 7);
    release(); input.keys[VK_F7] = true; sample(); HOTKEY_CHECK(events.count == 8);
    HOTKEY_CHECK(mod.ListenHotkey("action", "LeftCtrl", &Record, &events));
    release(); input.keys[VK_LCONTROL] = true; sample(); HOTKEY_CHECK(events.count == 9);
    HOTKEY_CHECK(mod.ListenHotkey("action", "A", &Record, &events));
    release(); input.pads[0] = XINPUT_GAMEPAD_A; sample(); HOTKEY_CHECK(events.count == 9);
    input.keys['A'] = true; sample(); HOTKEY_CHECK(events.count == 10);
    HOTKEY_CHECK(mod.ListenHotkey("action", "Gamepad:A", &Record, &events));
    release(); input.connected[0] = false; sample();
    input.pads[0] = XINPUT_GAMEPAD_A; input.connected[0] = true; sample(); HOTKEY_CHECK(events.count == 10);
    release(); input.pads[0] = XINPUT_GAMEPAD_A; sample(); HOTKEY_CHECK(events.count == 11);
    HOTKEY_CHECK(mod.RemoveHotkeyListener("action"));
    HOTKEY_CHECK(mod.RemoveHotkeyListener("action"));
    release(); input.pads[0] = XINPUT_GAMEPAD_A; sample(); HOTKEY_CHECK(events.count == 11);
    char copied[] = "F12";
    HOTKEY_CHECK(mod.ListenHotkey("copy", copied, &Record, &events));
    copied[2] = '3';
    release(); input.keys[VK_F12] = true; sample(); HOTKEY_CHECK(events.count == 12);
    HOTKEY_CHECK(mod.ListenHotkeys("copy", nullptr, 0, &Record, &events));
    release(); input.keys[VK_F12] = true; sample(); HOTKEY_CHECK(events.count == 12);
    HOTKEY_CHECK(mod.RemoveHotkeyListener("copy"));
    {
        Events touch;
        const char* keys[] = {"Gamepad:Touchpad,L1"};
        CrimsonHotkeyListener listener{sizeof(listener), keys, 1, nullptr, nullptr, &Record, &touch,
                                       CRIMSON_HOTKEY_EXACT_GAMEPAD, 1};
        HOTKEY_CHECK(mod.SetHotkeyListener("touch", &listener));
        input.requiredButtons[3] = CRIMSON_GAMEPAD_TOUCHPAD;
        release();
        input.pads[0] = XINPUT_GAMEPAD_LEFT_SHOULDER;
        input.pads[3] = CRIMSON_GAMEPAD_TOUCHPAD;
        sample();
        input.pads[3] |= XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_BACK;
        sample();
        HOTKEY_CHECK(touch.count == 0);
        input.pads[3] &= ~XINPUT_GAMEPAD_BACK;
        sample();
        sample();
        HOTKEY_CHECK(touch.count == 1 && touch.device == 3 && touch.binding == "Gamepad:Touchpad,LeftShoulder");
        input.requiredButtons[3] = 0;
        release();
        HOTKEY_CHECK(mod.RemoveHotkeyListener("touch"));
    }

    // 单次按键回调发生异常时，不得阻塞下一次按键派发。
    // A fault on one press must not block dispatch on the next press.
    int presses = 0;
    HOTKEY_CHECK(mod.ListenHotkey("recovery", "F6", [](const CrimsonHotkeyEvent*, void* user) {
        if (++*static_cast<int*>(user) == 1) RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
    }, &presses));
    release(); input.keys[VK_F6] = true; sample(); sample();
    HOTKEY_CHECK(presses == 1);
    release(); input.keys[VK_F6] = true; sample();
    HOTKEY_CHECK(presses == 2);
    HOTKEY_CHECK(mod.RemoveHotkeyListener("recovery"));

    // 使用真实菜单和弹窗状态验证强制优先级，同时覆盖键盘及设置项手柄监听。
    // Exercise real menu and dialog states for mandatory priority, covering keyboard and item-linked gamepad listeners.
    auto& overlay = cmm::Overlay::Instance();
    auto& hostInput = cmm::OverlayInput::Instance();
    auto& dialogVisual = cmm::OverlayRenderer::Instance().Controller().TestDialogModel().confirmModal;
    events = {};
    HOTKEY_CHECK(mod.ListenHotkey("keyboard_priority", "F6", &Record, &events));
    HOTKEY_CHECK(mod.ListenItemHotkey("pad_priority", "settings", "pad", &Record, &events));
    release();
    auto pressBoth = [&] { input.keys[VK_F6] = true; input.pads[0] = XINPUT_GAMEPAD_A; sample(); };
    overlay.Open();
    pressBoth(); HOTKEY_CHECK(events.count == 0 && overlay.BlocksModHotkeys());
    overlay.Close();
    release(); pressBoth(); HOTKEY_CHECK(events.count == 0 && overlay.IsClosing());
    overlay.FinishClose();
    sample(); HOTKEY_CHECK(events.count == 0);
    release(); pressBoth(); HOTKEY_CHECK(events.count == 2);
    // 关闭后立即重开，按住产生的重复消息不应再次切换。
    // Reopen immediately after closing. Held-key repeats must not toggle again.
    cmm::test::ScopedKeyboardState keyboard;
    hostInput.SetToggleBindings("F5", "Back,LeftShoulder");
    hostInput.HandleWin32Message(nullptr, WM_KEYDOWN, VK_F5, 1);
    HOTKEY_CHECK(hostInput.ConsumePendingAction() == cmm::OverlayAction::ToggleOpen);
    overlay.Open();
    hostInput.HandleWin32Message(nullptr, WM_KEYDOWN, VK_F5, (1LL << 30) | 1);
    HOTKEY_CHECK(hostInput.ConsumePendingActions().empty());
    hostInput.HandleWin32Message(nullptr, WM_KEYUP, VK_F5, (3LL << 30) | 1);
    hostInput.HandleWin32Message(nullptr, WM_KEYDOWN, VK_F5, 1);
    HOTKEY_CHECK(hostInput.ConsumePendingAction() == cmm::OverlayAction::ToggleOpen);
    hostInput.HandleWin32Message(nullptr, WM_KEYUP, VK_F5, (3LL << 30) | 1);
    release(); pressBoth(); HOTKEY_CHECK(events.count == 2);
    overlay.Close(); overlay.FinishClose();
    sample(); HOTKEY_CHECK(events.count == 2);
    release(); pressBoth(); HOTKEY_CHECK(events.count == 4);
    CrimsonDialogOptions dialogOptions{}; dialogOptions.message = "Hotkey isolation";
    const auto dialog = mod.ShowDialog(dialogOptions);
    HOTKEY_CHECK(dialog != 0);
    release(); pressBoth(); HOTKEY_CHECK(events.count == 4);
    HOTKEY_CHECK(mod.CloseDialog(dialog));
    dialogVisual.active = true;
    release(); pressBoth(); HOTKEY_CHECK(events.count == 4);
    dialogVisual.active = false;
    sample(); HOTKEY_CHECK(events.count == 4);
    release(); pressBoth(); HOTKEY_CHECK(events.count == 6);

    // 尚未消费的打开菜单动作同样阻断本帧，禁止开菜单的组合键同时触发游戏动作。
    // An unconsumed menu-open action also blocks this frame so opening the menu cannot trigger gameplay simultaneously.
    hostInput.SetToggleBindings("F5", "Back,LeftShoulder");
    hostInput.SetVirtualGamepadState({});
    XINPUT_GAMEPAD togglePad{}; togglePad.wButtons = XINPUT_GAMEPAD_BACK | XINPUT_GAMEPAD_LEFT_SHOULDER;
    hostInput.SetVirtualGamepadState(togglePad);
    HOTKEY_CHECK(hostInput.HasPendingMenuToggle());
    release(); pressBoth(); HOTKEY_CHECK(events.count == 6);
    hostInput.ConsumePendingActions(); hostInput.SetVirtualGamepadState({});
    sample(); HOTKEY_CHECK(events.count == 6);
    release(); pressBoth(); HOTKEY_CHECK(events.count == 8);
    HOTKEY_CHECK(mod.RemoveHotkeyListener("keyboard_priority") && mod.RemoveHotkeyListener("pad_priority"));

    HOTKEY_CHECK(mod.ListenHotkey("pending_page", "F6", &Record, &events));
    release(); overlay.RequestOpen(); pressBoth(); HOTKEY_CHECK(events.count == 8);
    overlay.Open(); overlay.Close(); overlay.FinishClose();
    sample(); HOTKEY_CHECK(events.count == 8);
    release(); pressBoth(); HOTKEY_CHECK(events.count == 9);
    HOTKEY_CHECK(mod.RemoveHotkeyListener("pending_page"));

    // 同一监听同时命中多个绑定时，第一个回调打开弹窗后不再发出第二个回调。
    // When multiple bindings of a listener match, a dialog opened by the first callback prevents the second callback.
    struct DialogTrigger { crimson::Mod* mod; int count = 0; CrimsonDialogHandle handle = 0; } trigger{&mod};
    const char* dialogBindings[] = {"F6", "Gamepad:A"};
    const auto openDialog = +[](const CrimsonHotkeyEvent*, void* data) {
        auto& state = *static_cast<DialogTrigger*>(data);
        ++state.count;
        CrimsonDialogOptions options{}; options.message = "Priority";
        state.handle = state.mod->ShowDialog(options);
    };
    HOTKEY_CHECK(mod.ListenHotkeys("opens_dialog", dialogBindings, 2, openDialog, &trigger));
    release(); pressBoth(); HOTKEY_CHECK(trigger.count == 1 && trigger.handle != 0);
    HOTKEY_CHECK(mod.CloseDialog(trigger.handle));
    sample(); HOTKEY_CHECK(trigger.count == 1);
    release(); pressBoth(); HOTKEY_CHECK(trigger.count == 2 && trigger.handle != 0);
    HOTKEY_CHECK(mod.CloseDialog(trigger.handle) && mod.RemoveHotkeyListener("opens_dialog"));
    registry.DispatchDialogResults();
    hostInput.Reset();

    // 尚未打开菜单时加载绑定；覆盖 UI 改键、完整更新、清空、恢复与内容替换。
    // Load bindings before opening the menu; cover UI rebinding, full updates, clearing, restoring and content replacement.
    events = {};
    HOTKEY_CHECK(mod.ListenItemHotkey("item", "settings", "key", &Record, &events));
    release(); input.keys[VK_F6] = true; sample(); HOTKEY_CHECK(events.count == 1 && events.item == "key");
    HOTKEY_CHECK(registry.SetItemTextValue(0, 0, 0, 0, "F8"));
    release(); input.keys[VK_F6] = true; sample(); HOTKEY_CHECK(events.count == 1);
    release(); input.keys[VK_F8] = true; sample(); HOTKEY_CHECK(events.count == 2);
    HOTKEY_CHECK(mod.UpdateItem("settings", crimson::Keybind("key", "Key", "F9")));
    release(); input.keys[VK_F9] = true; sample(); HOTKEY_CHECK(events.count == 3);
    cmm::OwnedSettingValue value; value.type = CRIMSON_VALUE_STRING;
    HOTKEY_CHECK(registry.ApplySettingChange("hotkey_test", "settings", "key", value));
    release(); input.keys[VK_F9] = true; sample(); HOTKEY_CHECK(events.count == 3);
    keyValue = "F10";
    HOTKEY_CHECK(mod.Refresh("settings"));
    release(); input.keys[VK_F10] = true; sample(); HOTKEY_CHECK(events.count == 4);
    CrimsonModSettingItem item = crimson::Keybind("key", "Key", "F11");
    CrimsonModSection section{"keys", "Keys", &item, 1};
    CrimsonModTabContent content{&section, 1};
    HOTKEY_CHECK(mod.SetTabContent("settings", &content));
    release(); input.keys[VK_F11] = true; sample(); HOTKEY_CHECK(events.count == 5);
    content.section_count = 0;
    HOTKEY_CHECK(mod.SetTabContent("settings", &content));
    release(); input.keys[VK_F11] = true; sample(); HOTKEY_CHECK(events.count == 5);
    HOTKEY_CHECK(mod.Refresh("settings"));
    HOTKEY_CHECK(mod.ListenItemHotkey("item", "settings", "pad", &Record, &events));
    release(); input.pads[2] = XINPUT_GAMEPAD_A; sample(); HOTKEY_CHECK(events.count == 6 && events.item == "pad");
    HOTKEY_CHECK(registry.SetItemTextValue(0, 0, 0, 1, "LeftTrigger,RightTrigger"));
    release(); input.pads[2] = 65536; sample(); HOTKEY_CHECK(events.count == 6);
    input.pads[2] |= 131072; sample(); HOTKEY_CHECK(events.count == 7);
    HOTKEY_CHECK(mod.RemoveHotkeyListener("item"));
    HOTKEY_CHECK(mod.ListenItemHotkey("missing", "absent", "key", &Record, &events));
    release(); input.keys[VK_F6] = true; sample(); HOTKEY_CHECK(events.count == 7);
    HOTKEY_CHECK(mod.RemoveHotkeyListener("missing"));

    events = {}; events.remove_self = true;
    const char* simultaneous[] = {"F6", "F7"};
    HOTKEY_CHECK(mod.ListenHotkeys("self", simultaneous, 2, &Record, &events));
    release(); input.keys[VK_F6] = input.keys[VK_F7] = true; sample(); HOTKEY_CHECK(events.count == 1);
    HOTKEY_CHECK(!registry.HasHotkeyListeners());
    events = {};
    HOTKEY_CHECK(mod.ListenHotkey("replace", "F6", &Record, &events));
    release(); HOTKEY_CHECK(mod.Register(registration));
    input.keys[VK_F6] = true; sample(); HOTKEY_CHECK(events.count == 0 && !registry.HasHotkeyListeners());

    // 外部注销必须等待执行中的回调结束；同步测试不依赖硬件输入。
    // External removal must wait for in-flight callbacks; the synchronization test needs no physical input.
    struct Blocking { std::atomic<bool> entered{false}, release{false}; } blocking;
    const auto blockingCallback = +[](const CrimsonHotkeyEvent*, void* data) {
        auto& state = *static_cast<Blocking*>(data);
        state.entered.store(true);
        while (!state.release.load()) std::this_thread::yield();
    };
    HOTKEY_CHECK(mod.ListenHotkey("blocking", "F6", blockingCallback, &blocking));
    release(); input.keys[VK_F6] = true;
    std::thread dispatch(sample);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!blocking.entered.load() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
    std::atomic<bool> started{false}, removed{false};
    std::thread remove([&] { started = true; removed = mod.Unregister(); });
    while (!started.load()) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const bool waited = !removed.load();
    blocking.release = true;
    dispatch.join(); remove.join();
    HOTKEY_CHECK(blocking.entered && waited && removed && !registry.HasHotkeyListeners());
    HOTKEY_CHECK(mod.Register(registration));
    HOTKEY_CHECK(mod.ListenHotkey("clear", "F6", &Record, &events));
    registry.Clear(); sample(); HOTKEY_CHECK(!registry.HasHotkeyListeners());
    keyValue = "F6";

    // 分发解析设置项时，get_tab_content 可等待另一线程注册和注销模组，不得死锁。
    // While dispatch resolves an item, get_tab_content may wait for another thread to register and unregister a mod without deadlock.
    struct WorkerState { const crimson::Client* client; std::atomic<int> calls{0}; std::atomic<bool> ok{false}; } worker{&client};
    CrimsonModRegistration workerRegistration{};
    workerRegistration.get_tabs = &LoadTabs;
    workerRegistration.get_tab_content = +[](const char* lang, const char* tab, CrimsonModTabContent* out, void* data) -> int {
        auto& state = *static_cast<WorkerState*>(data);
        ++state.calls;
        std::thread peer([&state] {
            crimson::Mod other(*state.client, "hotkey_peer");
            CrimsonModRegistration peerRegistration{};
            peerRegistration.get_tabs = &LoadTabs;
            state.ok = other.Register(peerRegistration) && other.Unregister();
        });
        peer.join();
        return LoadContent(lang, tab, out, data);
    };
    workerRegistration.user_data = &worker;
    crimson::Mod workerMod(client, "hotkey_worker");
    HOTKEY_CHECK(workerMod.Register(workerRegistration));
    events = {};
    HOTKEY_CHECK(workerMod.ListenItemHotkey("worker", "settings", "key", &Record, &events));
    // 首次分发在辅助线程中解析设置项，便于超时检测。
    // The first dispatch resolves the item on a helper thread so a timeout can detect a hang.
    input.keys.fill(false); input.pads.fill(0);
    std::atomic<bool> dispatched{false};
    std::thread resolving([&] { sample(); dispatched = true; });
    const auto resolveDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!dispatched.load() && std::chrono::steady_clock::now() < resolveDeadline) std::this_thread::yield();
    if (!dispatched.load()) {
        // 死锁的线程无法回收，直接以失败退出而不是挂起测试。
        // A deadlocked thread cannot be reclaimed; exit with failure instead of hanging the test run.
        std::fprintf(stderr, "Hotkey check failed at %d: dispatch deadlocked in get_tab_content\n", __LINE__);
        std::fflush(stderr);
        std::_Exit(1);
    }
    resolving.join();
    HOTKEY_CHECK(worker.calls.load() >= 1 && worker.ok.load());
    input.keys[VK_F6] = true; sample(); HOTKEY_CHECK(events.count == 1 && events.item == "key");
    HOTKEY_CHECK(workerMod.Unregister() && !registry.HasHotkeyListeners());
    // 替换失败时保留原 SDK 令牌的所有权，旧绑定仍可触发。
    // A failed replacement leaves the original SDK token owned and the old binding live.
    crimson::App app("hotkey_sdk", "Hotkey SDK");
    auto marker = std::make_shared<int>(0);
    std::weak_ptr<int> old = marker;
    int fired = 0, items = 0, replacement = 0;
    bool survived = false, rebound = false;
    HOTKEY_CHECK(app.OnHotkey("plain", "F8", [&, marker](const CrimsonHotkeyEvent&) {
        if (++fired == 2) {
            rebound = app.OnHotkey("plain", "F9", [&](const CrimsonHotkeyEvent&) { ++replacement; });
            survived = !old.expired();
        }
    }));
    marker.reset();
    HOTKEY_CHECK(app.OnItemHotkey("item", "settings", "key", [&](const CrimsonHotkeyEvent&) { ++items; }));
    HOTKEY_CHECK(app.Start(GetModuleHandleW(nullptr)));
    HOTKEY_CHECK(!app.OnHotkey("plain", "NotAValidBinding", [](const CrimsonHotkeyEvent&) {}));
    HOTKEY_CHECK(!old.expired());
    HOTKEY_CHECK(!app.OnItemHotkey("item", "settings", "", [](const CrimsonHotkeyEvent&) {}));
    auto press = [&](int key) { release(); input.keys[key] = true; sample(); };
    press(VK_F8);
    HOTKEY_CHECK(fired == 1 && registry.TriggerItemHotkey("hotkey_sdk", "settings", "key") && items == 1);
    app.Stop();
    HOTKEY_CHECK(!registry.HasHotkeyListeners());
    HOTKEY_CHECK(app.Start(GetModuleHandleW(nullptr)));
    press(VK_F8);
    HOTKEY_CHECK(fired == 2 && rebound && survived && old.expired());
    HOTKEY_CHECK(registry.TriggerItemHotkey("hotkey_sdk", "settings", "key") && items == 2);
    press(VK_F9);
    HOTKEY_CHECK(replacement == 1);
    app.Stop();
    HOTKEY_CHECK(!registry.HasHotkeyListeners());
    std::puts("[PASS] TestHotkeyListeners");
    return 0;
#undef HOTKEY_CHECK
}
