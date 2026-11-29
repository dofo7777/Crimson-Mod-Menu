# Enabling and Disabling Mods

Players can turn any registered mod off and on again from the mod list, so mods do not need their own "Enabled" setting. The choice is stored in CrimsonModMenu.ini and applies again the next time the game starts. Crimson Mod Menu itself cannot be disabled.

## Player use

| Input | Action |
| --- | --- |
| R (keyboard) | Toggle the focused mod |
| Y (Xbox style controller) | Toggle the focused mod |
| Mouse | Click the Enable or Disable key guide while the mod is focused |

The key guide shows Disable for an enabled mod and Enable for a disabled one. A disabled mod is shown dimmed with a Disabled badge, and its settings cannot be opened until it is enabled again. When a mod can only switch after a restart, its row shows Takes effect after restart and a restart notice appears; toggling again before restarting withdraws the change.

## What the host stops

While a mod is disabled, Crimson Mod Menu:

| Area | Behavior |
| --- | --- |
| Overlay layers | Not drawn; each layer keeps its own enabled state and returns when the mod is enabled |
| Hotkey listeners | Not dispatched; after enabling, held keys must be released and pressed again |
| Custom pages | Cannot be opened; an open page of the mod is closed when it is disabled |
| Settings pages | Not shown; the mod list offers only the toggle |
| Dialogs | show_dialog returns 0; queued dialogs of the mod are cancelled and their result callbacks receive CRIMSON_DIALOG_CANCELLED |

The host cannot stop code that a mod runs on its own, such as game hooks, timers, or threads. A well behaved mod checks its state at startup and listens for changes, then stops its gameplay effects while it is disabled and resumes them when it is enabled.

## Extension exports

The switch is an optional extension declared in crimson_mod_menu_enable_api.h. Resolve the exports with GetProcAddress; on an older host they are missing and the mod should treat itself as always enabled.

| Export | Return | Parameters | Purpose |
| --- | --- | --- | --- |
| CrimsonModMenu_IsModEnabled | int state | const char* mod_id | 1 enabled, 0 disabled, -1 invalid ID |
| CrimsonModMenu_SetEnabledListener | int | const char* mod_id, CrimsonModEnabledChangedFn on_changed, void* user_data, uint32_t flags | Set or clear the change listener and the restart flag |

CrimsonModMenu_IsModEnabled reports the current state of a registered mod. For an ID that is not registered yet it reports the stored choice, so a mod can decide before registering whether to install its features. Treat any value other than 0 as enabled.

CrimsonModMenu_SetEnabledListener requires a registered mod. It returns 1 on success and 0 for an absent mod, an invalid ID, or unknown flags. A null on_changed clears the listener and keeps the flags. Registering the same mod_id again keeps the listener and flags; unregistering removes them.

| Flag | Value | Meaning |
| --- | --- | --- |
| CRIMSON_MOD_ENABLE_DEFAULT | 0 | The mod can switch while the game runs |
| CRIMSON_MOD_ENABLE_REQUIRES_RESTART | 1 | The mod cannot switch at runtime; a toggle only stores the choice |

## Change callback

CrimsonModEnabledChangedFn receives user_data and enabled, which is 1 for enabled and 0 for disabled. It is called once for each actual change, on the host render thread, outside host locks, and under the [callback watchdog](Callback-Timeouts.md). The host keeps the callback's module loaded during the call. Keep the work short: set a flag, remove hooks, or hide state, and leave heavy work to the mod's own thread.

For a mod with CRIMSON_MOD_ENABLE_REQUIRES_RESTART, a toggle does not change its current state and does not call the listener. The new choice applies at the next registration, normally after restarting the game. If the configuration loads after a mod registered, the stored choice is applied then and the listener is called once.

## C++ client

Client::Connect resolves both exports. HasEnableSwitch reports their availability and IsModEnabled returns true on an older host.

```cpp
crimson::Client client;
client.Connect();
crimson::Mod mod(client, "my_mod");
if (mod.IsEnabled()) InstallHooks();
mod.Register(registration);
mod.SetEnabledListener([](void*, int enabled) {
    if (enabled) InstallHooks(); else RemoveHooks();
});
```

A mod that can only apply the switch at startup passes CRIMSON_MOD_ENABLE_REQUIRES_RESTART as the third argument of SetEnabledListener.

## Configuration

Choices are stored in the [Mods] section of CrimsonModMenu.ini, one key per mod_id with 1 for enabled and 0 for disabled. Mods without an entry are enabled. Restoring the host's default settings keeps these entries. See [Configuration](Configuration.md).
