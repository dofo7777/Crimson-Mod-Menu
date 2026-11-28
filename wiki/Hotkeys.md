# Hotkey Listeners

The host can watch keyboard, mouse button, and XInput controller bindings and call a mod automatically. A listener can use one or more binding strings, or follow the current value of a keyboard or controller setting. Mods can replace, pause, resume, and remove listeners at runtime.

## Connect

Resolve CrimsonModMenu_GetHotkeyApi as CrimsonModMenuGetHotkeyApiFn and request CRIMSON_HOTKEY_API_VERSION_1 with space for CrimsonHotkeyApiV1. Success returns 1 and fills the complete table. Unknown versions, null output, and insufficient capacity return 0 without changing the output. Extra trailing bytes remain untouched.

Check the returned api_version, struct_size, set_listener, and set_enabled before use. The extension version is 1. It is independent of product version, the main API version, and registration ABI version. Its availability is determined by this capability check. Register the mod through the main API before adding listeners.

The C++ Client negotiates this optional extension during Connect. HasHotkeys reports availability and HotkeyApi returns the table. A missing extension still permits the main API connection. LoadHotkeyApi also supports a separate query.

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
| Gamepad:LeftTrigger,RightTrigger | Both triggers on one controller |

Names and device prefixes are case insensitive. Keyboard chords use plus signs and controller chords use commas. Unprefixed strings try keyboard interpretation first, then controller interpretation. Use Gamepad: for ambiguous names such as A, B, X, and Y. Setting values keep the format described in [Bindings](Bindings.md); their control type selects the device automatically.

A standalone listener accepts up to 32 alternatives, with at most 256 bytes per string. Each array entry is one complete binding. Equivalent bindings are deduplicated within a listener. Keyboard modifiers must match exactly; extra Ctrl, Alt, or Shift prevents a match. A modifier used as the main key is excluded from that modifier comparison. Controller combinations permit extra buttons, and triggers become pressed above the XInput trigger threshold of 30.

## Listener operations

| Operation | Parameters | Result |
| --- | --- | --- |
| set_listener | mod_id, listener_id, const CrimsonHotkeyListener* listener | 1 creates, replaces, or removes a listener; 0 rejects the request |
| set_enabled | mod_id, listener_id, int enabled | 1 updates an existing listener; 0 rejects an unknown listener or a value other than 0 or 1 |

Listener identities belong to one registered mod. Use a stable, nonempty listener_id, at most 256 bytes, without newline characters. Reusing that identity replaces the entire descriptor atomically. Failed validation preserves the previous listener. A null descriptor removes it; removing an already absent identity succeeds while its mod remains registered.

| CrimsonHotkeyListener field | Contract |
| --- | --- |
| struct_size | Exactly sizeof(CrimsonHotkeyListener) |
| bindings | Array of null terminated strings for a standalone listener; copied on success |
| binding_count | Number of alternatives, from 0 through 32; positive counts require a valid array and strings |
| tab_key | Exact tab identity for a setting listener; null or empty for standalone use |
| item_key | Exact setting identity for a setting listener; null or empty for standalone use |
| on_triggered | Required CrimsonHotkeyCallbackFn |
| user_data | Borrowed mod state passed to the callback |
| flags | Reserved; set to 0 |
| enabled | 1 to listen, 0 to pause |

Setting listeners require both tab_key and item_key, with binding_count equal to 0. Both identities must be nonempty, at most 256 bytes, and contain no newline characters. The host requests tab content when it first samples the listener, so the player can use the binding before opening that settings page. The setting must be CRIMSON_CONTROL_KEYBIND or CRIMSON_CONTROL_GAMEPAD_BIND. A missing setting, another control type, or an empty value leaves the listener dormant. Invalidated content is requested again when the registration or settings state changes. Failed content requests are retried after a subsequent state change, such as Refresh.

Changes through capture, UpdateItem, content replacement, refresh, and restoring defaults take effect on the next input sample. Hidden and read only settings can still supply active bindings. Pause the listener explicitly when gameplay should ignore it. A standalone listener with zero alternatives is also dormant; an empty string inside its array is rejected.

## Trigger behavior

The host samples physical input during game presentation. Each binding fires once when its complete combination becomes pressed. Holding it produces no repeats. Separate bindings or separate controllers that become pressed in the same sample each produce an event; event order between listeners is unspecified. A combination always uses buttons from one controller. Up to four XInput controllers are supported.

The game window must be foreground. Crimson Mod Menu always has input priority: the menu, custom pages, file browser, dialogs, text editing, and binding capture suspend all hotkey listeners automatically. Suspension includes opening requests and closing animations. A press opening the menu is reserved for the menu. If a callback opens a dialog or requests a menu page, the remaining hotkey callbacks in that sample stop immediately. Following registration, replacement, resumption, focus recovery, controller reconnection, or closing a host interface, the host first requires an eligible sample where the combination is released. A key held through those transitions produces no surprise action.

These listeners observe input and do not consume gameplay controls. Choose shortcuts that coexist with game controls and the menu toggle. A press completed entirely between presentation samples may be missed. No events are delivered while the game stops presenting.

## Callback event

CrimsonHotkeyCallbackFn receives const CrimsonHotkeyEvent* and the registered user_data.

| Event field | Meaning |
| --- | --- |
| struct_size | sizeof(CrimsonHotkeyEvent) |
| mod_id | Owning registered mod |
| listener_id | Listener that triggered |
| binding | Canonical binding with Keyboard: or Gamepad: prefix |
| tab_key | Setting tab, or an empty string for standalone listeners |
| item_key | Setting key, or an empty string for standalone listeners |
| gamepad_index | 0 through 3 for controllers; CRIMSON_HOTKEY_KEYBOARD_INDEX for keyboard and mouse |

For a listener containing Ctrl+F6 and Gamepad:A, pressing Ctrl with F6 produces binding Keyboard:Ctrl+F6 and gamepad_index UINT32_MAX. Pressing A on the third controller produces binding Gamepad:A and gamepad_index 2.

## C++ usage

| Mod method | Purpose |
| --- | --- |
| ListenHotkey(id, binding, callback, user) | Create or replace one standalone binding |
| ListenHotkeys(id, bindings, count, callback, user) | Create or replace multiple alternatives |
| ListenItemHotkey(id, tab, item, callback, user) | Follow a binding setting |
| SetHotkeyListener(id, descriptor) | Supply the complete descriptor |
| SetHotkeyEnabled(id, enabled) | Pause or resume |
| RemoveHotkeyListener(id) | Remove the listener |

user defaults to null. These methods return bool. The Listen methods create enabled listeners. SetHotkeyListener accepts an initially paused descriptor. Automatic suspension while host interfaces are active applies to every listener.

The following example uses application supplied configuration functions. LoadConfig must load the user's strings or supply defaults. SaveConfig must durably persist both strings, typically by writing and flushing a temporary file and then replacing the destination. Neither function runs inside a hotkey callback. Invoke Start, ChangeBindings, and Stop from one lifecycle thread outside DllMain. Invoke ConsumeActions from the thread permitted to perform gameplay changes.

```cpp
#include "crimson_mod_menu.hpp"
#include <atomic>
#include <string>

namespace hotkey_example {
struct Config {
    std::string keyboard = "Ctrl+F6";
    std::string controller = "Gamepad:LeftShoulder,A";
};
using LoadConfig = bool (*)(Config&);
using SaveConfig = bool (*)(const Config&);

crimson::Client client;
crimson::Mod mod(client, "hotkey_example");
Config config;
std::atomic<unsigned> pending{0};
bool registered = false;

void OnTrigger(const CrimsonHotkeyEvent*, void* user) {
    static_cast<std::atomic<unsigned>*>(user)->fetch_add(1);
}

bool Install(const Config& value) {
    const char* bindings[] = {value.keyboard.c_str(), value.controller.c_str()};
    return mod.ListenHotkeys("toggle", bindings, 2, &OnTrigger, &pending);
}

bool Start(LoadConfig load) {
    if (registered || !load || !load(config)) return false;
    if (!client.Connect() || !client.HasHotkeys()) return false;
    CrimsonModRegistration registration{};
    registration.fallback_name = "Hotkey Example";
    if (!mod.Register(registration)) return false;
    registered = true;
    if (Install(config)) return true;
    if (mod.Unregister()) registered = false;
    return false;
}

bool ChangeBindings(const Config& next, SaveConfig save) {
    if (!registered || !save || !Install(next)) return false;
    if (!save(next)) {
        mod.RemoveHotkeyListener("toggle");
        return false;
    }
    config = next;
    return true;
}

unsigned ConsumeActions() {
    return pending.exchange(0);
}

bool Stop() {
    if (registered && !mod.Unregister()) return false;
    registered = false;
    pending.store(0);
    return true;
}
}
```

A failed save in this example disables the shortcut by removing it and returns false for the caller to report. The previous stored configuration remains authoritative. The mod can retry with corrected configuration. Keep the state alive until Stop succeeds, and coordinate all calls with host availability.

For settings integration, register get_tabs and get_tab_content, expose Keybind and GamepadBind controls initialized from saved configuration, then call ListenItemHotkey once per setting. For example, ListenItemHotkey("toggle_keyboard", "settings", "toggle_key", &OnTrigger, &pending) follows that keyboard control. Register another listener for the controller setting. Handle on_setting_changed by copying the borrowed STRING into mod owned state, and implement on_save_config to persist the supplied settings snapshot. Automatic listening follows the host's current setting value; it does not save the mod's configuration.

Use SetHotkeyEnabled("toggle_keyboard", false) to pause, true to resume, and RemoveHotkeyListener("toggle_keyboard") to remove. Reusing the same identity with ListenHotkey or ListenHotkeys switches it to standalone bindings.

## Lifetime and thread safety

Callbacks run on the game presentation thread and participate in the host callback timeout policy. Keep them brief. Queue work for a gameplay thread when the game requires it, and perform file or network operations elsewhere. Event strings and the event pointer expire when the callback returns; copy needed fields before handing work to another thread. user_data remains owned by the mod.

Successful replacement, disabling, removal, and mod unregistration serialize with hotkey dispatch. An external caller returns after any running hotkey callback completes. Unregistering or replacing a mod registration removes all of its listeners. A callback can pause, replace, or remove itself, or unregister its mod; it must retain its state until its own return. Other callback families keep their own lifetime contracts.

Never wait inside a callback for a thread that is replacing, disabling, removing, registering, or unregistering listeners or mods: those operations can be waiting for that callback. Release any mutex needed by callbacks before calling these operations. Never perform them from DllMain. A hung callback can stall both presentation and cleanup; the watchdog prevents future calls after a timeout but does not terminate the active call. See [Callback timeouts](Callback-Timeouts.md).

The host retains the callback's module while it is needed, but owns neither user_data nor gameplay resources. Before unloading a mod, stop its workers from issuing new API calls, unregister outside DllMain, drain any work queued by callbacks, and release the mod's state and resources. Keep the host loaded for the duration of every API call. See [Safety](Safety.md) for broader integration requirements.
