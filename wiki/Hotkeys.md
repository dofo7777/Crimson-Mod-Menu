# Hotkey Listeners

The host can watch keyboard, mouse button, and gamepad bindings and call a mod automatically. Native PlayStation input and XInput use the same binding names. Create on DualSense and Share on DualShock 4 both map to Back. Options maps to Start and Cross maps to A. Native DualShock 4 support starts with Crimson Mod Menu 2.2.0.

A listener can use one or more binding strings, or follow the live value of a keyboard or controller setting. Mods can replace, pause, resume, and remove listeners at runtime.

All examples on this page use API version 1 and registration ABI version 1. The Latest C++ SDK, Legacy 1.1.0 C++ SDK and C API forms are different SDK shapes for the same CrimsonModMenuApiV1 function table. They are not different API versions. Product version 2.2.5 does not change either version.

The examples assume that the mod has negotiated the table and completed registration. The mod owns its state, configuration loading and saving, callback lifetime and error handling. Check registration results, keep callback state alive while the listener exists, and remove the listener before unregistration.

## Connect & prerequisites

Connect once through the C++ Client or crimson::App. HasHotkeys reports whether the negotiated table provides hotkey operations. Register the mod before adding listeners.

## Binding strings

| String | Meaning |
| --- | --- |
| F6 | Keyboard F6 |
| Keyboard:Ctrl+F6 | Ctrl together with F6 |
| Alt+Shift+K | Alt and Shift together with K |
| Keyboard:MouseX1 | First mouse side button |
| A | Keyboard letter A |
| Gamepad:A | Controller face button A |
| Gamepad:Back,LeftShoulder | View together with LB on one controller |
| Gamepad:Touchpad,LeftShoulder | Physical touchpad click and L1 on one native PlayStation controller |
| Gamepad:LeftTrigger,RightTrigger | Both triggers on one controller |

Names and device prefixes are case insensitive. Keyboard chords use plus signs and controller chords use commas. Unprefixed strings try keyboard interpretation first, then controller interpretation; prefix Gamepad: for ambiguous names such as A, B, X, and Y.

## Setting-bound listeners

Setting listeners follow a CRIMSON_CONTROL_KEYBIND or CRIMSON_CONTROL_GAMEPAD_BIND setting automatically. The host reads that tab before it is ever opened, and updates the listener immediately when the user rebinds the control, imports settings, or restores defaults.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Chain .Hotkey directly onto a Keybind or GamepadBind item; rebinding updates automatically.
crimson::Setting<std::string> g_toggleKey{"F8"};

void AddBoundHotkey(crimson::App& app) {
    app.Tab("Input", "Input")
       .Section("Keys", "Hotkeys")
       .Keybind("ToggleKey", "Toggle feature", g_toggleKey)
       .Hotkey("toggle_hk", [&app](const CrimsonHotkeyEvent& ev) {
           app.Toast("Feature toggled.");
           (void)ev;
       });
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
static void OnBoundTriggerLegacy(const CrimsonHotkeyEvent*, void* user) {
    auto* count = static_cast<std::atomic<unsigned>*>(user);
    count->fetch_add(1, std::memory_order_relaxed);
}

void AddBoundHotkeyLegacy(crimson::Mod& mod, std::atomic<unsigned>& count) {
    mod.ListenItemHotkey("toggle_hk", "Input", "ToggleKey", &OnBoundTriggerLegacy, &count);
}
```

#### C API

```c
static void OnBoundTriggerC(const CrimsonHotkeyEvent* ev, void* user) {
    (void)ev; (void)user;
}

void AddBoundHotkeyC(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, set_hotkey_listener)) return;
    CrimsonHotkeyListener listener = {0};
    listener.struct_size = sizeof(listener);
    listener.tab_key = "Input";
    listener.item_key = "ToggleKey";
    listener.on_triggered = OnBoundTriggerC;
    listener.enabled = 1;
    api->set_hotkey_listener("example_mod", "toggle_hk", &listener);
}
```

<!-- sdk-tabs:end -->

## Standalone & multi-binding listeners

Standalone listeners watch up to 32 explicit alternative bindings (up to 256 bytes per string) on one listener identity. Call set_hotkey_enabled to pause or resume a listener without removing it, or pass a null listener to remove it.

| CrimsonHotkeyListener field | Contract |
| --- | --- |
| struct_size | Exactly sizeof(CrimsonHotkeyListener) |
| bindings | Array of null terminated strings for a standalone listener |
| binding_count | Number of alternatives, 0 through 32 |
| tab_key, item_key | Tab and item identity for setting listeners; null or empty for standalone |
| on_triggered | Required CrimsonHotkeyCallbackFn |
| user_data | Borrowed mod state passed to the callback |
| flags | Use 0 for standard input, CRIMSON_HOTKEY_EXACT_GAMEPAD for exact digital buttons, CRIMSON_HOTKEY_OWN_PREVIEW for the owner's foreground preview, or combine both flags |
| enabled | 1 to listen, 0 to pause |

The following example registers one physical touchpad and L1 chord. CRIMSON_HOTKEY_EXACT_GAMEPAD requires the digital buttons to match exactly, and CRIMSON_HOTKEY_OWN_PREVIEW allows the listener to remain active on its owner's foreground preview. The callback runs on the presentation thread, so external readers must synchronize access to the counter.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Register the chord with explicit flags and remove it during cleanup.
static void OnStandaloneHotkey(const CrimsonHotkeyEvent* event, void* user) {
    (void)event;
    auto* counter = static_cast<unsigned*>(user);
    if (counter) ++(*counter);
}

bool SetupStandaloneHotkeys(crimson::App& app, unsigned* counter, bool paused) {
    const char* bindings[] = { "Gamepad:Touchpad,LeftShoulder" };
    CrimsonHotkeyListener listener{};
    listener.struct_size = sizeof(listener);
    listener.bindings = bindings;
    listener.binding_count = 1;
    listener.on_triggered = &OnStandaloneHotkey;
    listener.user_data = counter;
    listener.flags = CRIMSON_HOTKEY_EXACT_GAMEPAD | CRIMSON_HOTKEY_OWN_PREVIEW;
    listener.enabled = paused ? 0 : 1;
    return app.Mod().SetHotkeyListener("pad_shortcut", &listener);
}

bool RemoveStandaloneHotkeys(crimson::App& app) {
    return app.Mod().RemoveHotkeyListener("pad_shortcut");
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
// Register the same chord through the legacy Mod wrapper.
static void OnStandaloneHotkeyLegacy(const CrimsonHotkeyEvent* event, void* user) {
    (void)event;
    auto* counter = static_cast<unsigned*>(user);
    if (counter) ++(*counter);
}

bool SetupStandaloneHotkeysLegacy(crimson::Mod& mod, unsigned* counter, bool paused) {
    const char* bindings[] = { "Gamepad:Touchpad,LeftShoulder" };
    CrimsonHotkeyListener listener{};
    listener.struct_size = sizeof(listener);
    listener.bindings = bindings;
    listener.binding_count = 1;
    listener.on_triggered = &OnStandaloneHotkeyLegacy;
    listener.user_data = counter;
    listener.flags = CRIMSON_HOTKEY_EXACT_GAMEPAD | CRIMSON_HOTKEY_OWN_PREVIEW;
    listener.enabled = paused ? 0 : 1;
    return mod.SetHotkeyListener("pad_shortcut", &listener);
}

bool RemoveStandaloneHotkeysLegacy(crimson::Mod& mod) {
    return mod.RemoveHotkeyListener("pad_shortcut");
}
```

#### C API

```c
/* Register the same chord through the shared version 1 table. */
static void OnStandaloneHotkeyC(const CrimsonHotkeyEvent* event, void* user) {
    unsigned* counter = (unsigned*)user;
    (void)event;
    if (counter) ++(*counter);
}

int SetupStandaloneHotkeysC(const CrimsonModMenuApiV1* api, unsigned* counter, int paused) {
    const char* bindings[] = { "Gamepad:Touchpad,LeftShoulder" };
    CrimsonHotkeyListener listener = {0};
    if (!api || !CRIMSON_API_HAS(*api, set_hotkey_listener)) return 0;
    listener.struct_size = sizeof(listener);
    listener.bindings = bindings;
    listener.binding_count = 1;
    listener.on_triggered = &OnStandaloneHotkeyC;
    listener.user_data = counter;
    listener.flags = CRIMSON_HOTKEY_EXACT_GAMEPAD | CRIMSON_HOTKEY_OWN_PREVIEW;
    listener.enabled = paused ? 0 : 1;
    return api->set_hotkey_listener("example_mod", "pad_shortcut", &listener);
}

int RemoveStandaloneHotkeysC(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, set_hotkey_listener)) return 0;
    return api->set_hotkey_listener("example_mod", "pad_shortcut", NULL);
}
```

<!-- sdk-tabs:end -->

## Trigger behavior & callback event

The host evaluates [touchpad combinations](Bindings.md#playstation-buttons) using one native PlayStation report, even when XInput is also available. These events report the same index as read_gamepad. With XInput present, the native controller takes the highest free slot and only handles bindings that require the touchpad. Standard bindings continue through XInput to avoid duplicate events. When all four XInput slots are occupied, the native controller has no free slot. Exact gamepad matching includes the click in the digital buttons of a native sample.

The host samples physical input during game presentation while the game window is foreground and no host overlay (menu, custom page, dialog, file browser, or binding capture) is active. Each binding fires once on press transition without key repeat.

A listener with CRIMSON_HOTKEY_OWN_PREVIEW (2) also works while its own CRIMSON_PAGE_PREVIEW page is in front. Keep the same listener registered when opening the page. Holding the opening key does not trigger a second callback on entry. Release and press it again to close. Text input, binding capture, dialogs, the radial menu, a host menu above the page and other owners' pages still block the listener. If an older host rejects this flag, registration returns 0 and the previous listener remains installed. Retry without the flag for gameplay on that host, and keep an on screen exit action available.

| Event field | Meaning |
| --- | --- |
| struct_size | sizeof(CrimsonHotkeyEvent) |
| mod_id | Owning registered mod |
| listener_id | Listener that triggered |
| binding | Canonical binding with Keyboard: or Gamepad: prefix |
| tab_key | Setting tab, or empty string for standalone listeners |
| item_key | Setting key, or empty string for standalone listeners |
| gamepad_index | 0 through 3 for controllers; CRIMSON_HOTKEY_KEYBOARD_INDEX for keyboard and mouse |

## Lifetime & thread safety

Callbacks run on the game presentation thread and participate in the host callback timeout policy. Keep them brief, copy borrowed strings before returning, never block on a lock held by an unregistering thread, and never register or remove listeners inside DllMain. Unregistering a mod removes all of its listeners cleanly. See [Safety](Safety.md) and [Callback timeouts](Callback-Timeouts.md).
