# Configuration

CrimsonModMenu.ini lives in Bin64\CrimsonModMenu\CrimsonModMenu, the folder of the host module. The menu reads it during initialization and persists its own settings as they change. Close the game before editing the file manually, then restart to load the edited values.

## Switching the overlay renderer

Present is the default. If the menu or a registered overlay fails to display correctly with Present, open Crimson Mod Menu, select General, then Configuration & Saving. Set the overlay renderer to DirectComposition, save and restart the game.

If the menu is invisible, exit the game and open CrimsonModMenu.ini at the location above. Set Renderer in the Rendering section as shown below. Add the section only if it is missing. Save and restart the game. To restore the default, set Renderer to Present.

```ini
[Rendering]
Renderer=DirectComposition
```

If another graphics tool conflicts with DXGI hooks, try adding IsolateDirectComposition=true under [Rendering] with Renderer=DirectComposition. Restart the game. This skips the menu's DXGI and Streamline hooks and finds the game window by enumeration. Present timing and frame generation statistics are unavailable in this mode. Set the option to false to restore normal window capture. Present ignores this option.

Both renderer selections remain available. If Present cannot open a hardware drawing target for the menu, use DirectComposition and restart the game. The menu has no software bitmap fallback.

## Options

| Section | Key | Default | Meaning |
| --- | --- | --- | --- |
| Rendering | Renderer | Present | Output backend for the menu and registered overlays. Select Present or DirectComposition and restart the game. |
| Localization | Language | Auto | Follow the game's language, with the Windows language as a fallback |
| Input | ToggleKey | F5 | Keyboard shortcut used to toggle the menu |
| Input | GamepadToggle | Back,LeftShoulder | Controller combination for opening and closing the menu |
| Input | GamepadIconStyle | Xbox | Icon family: Auto, Xbox, or PlayStation |
| Input | ForceGamepadUI | false | Use gamepad presentation while working with keyboard or mouse |
| Input | ForceVirtualKeyboard | false | Show the virtual keyboard during mouse text editing as well |
| Input | VirtualGamepadOverlay | false | Show a clickable controller panel for simulated controller input |
| Radial | Enabled | true | Enable the hold-to-open [radial quick menu](Radial-Menu.md) |
| Radial | Key | F6 | Keyboard key held to show the radial quick menu |
| Radial | GamepadKey | Back,RightShoulder | Controller combination held to show the radial quick menu |
| General | AutoSave | false | Request saving when mod settings change |
| Notifications | Enabled | true | Allow mod Toasts; disabling clears existing notifications and rejects new submissions and updates |
| Audio | Volume | 100 | Menu sound volume, from 0 through 100; zero mutes host and mod playback independently of game volume |
| Appearance | MenuBackground | Automatic | Automatic follows the current local player state; Menu keeps the main-menu background; Gameplay keeps the translucent settings background |
| Appearance | MenuBackgroundOpacity | 100 | Percentage of the selected background strength, 0 through 100 |
| Appearance | RadialBackgroundOpacity | 100 | Percentage of the native radial backdrop strength, 0 through 100 |
| Safety | CallbackTimeoutMs | 2000 | Elapsed time limit in milliseconds for a mod callback; 0 disables monitoring, 100 through 60000 are accepted |
| Mods | mod_id | 1 | Written when the player toggles a mod in the mod list; 0 keeps that mod disabled, see [Enabling mods](Enabling-Mods.md) |
| Diagnostics | Performance | true | Sample frame pacing, every mod overlay callback, and the memory and utilisation readings; disabling removes all sampling from the frame path |
| Diagnostics | CrashReportsPerType | 5 | Number of recent reports to keep for each diagnostic report type across game sessions, from 1 to 5 |
| Diagnostics | PeriodSeconds | 60 | Aggregation window in seconds, 10 through 600; one summary plus one memory and utilisation sample plus one line per overlay layer is written to the host log per window |

Use true or false for Boolean options. Use the exact section and key names shown above. Language choices and canonical values appear in [Localization](Localization.md).

The Show Mod Notifications toggle under General, Mod Notifications controls Notifications, Enabled. Turning it off clears active Toasts. Turning it on permits future notifications; cleared Toasts are not restored.

## Common configurations

| Goal | Section | Key | Value |
| --- | --- | --- | --- |
| Use English menus | Localization | Language | eng |
| Follow the game language | Localization | Language | Auto |
| Use F6 for the menu | Input | ToggleKey | F6 |
| Use Ctrl and F6 | Input | ToggleKey | Ctrl+F6 |
| Hold F7 for the radial quick menu | Radial | Key | F7 |
| Turn off the radial quick menu | Radial | Enabled | false |
| Use PlayStation button artwork | Input | GamepadIconStyle | PlayStation |
| Show the keyboard while using a mouse | Input | ForceVirtualKeyboard | true |
| Save changes automatically | General | AutoSave | true |
| Mute menu sounds | Audio | Volume | 0 |
| Hide mod Toasts | Notifications | Enabled | false |
| Measure frame pacing and overlay cost | Diagnostics | Performance | true |
| Write a performance summary every two minutes | Diagnostics | PeriodSeconds | 120 |

## Binding names

Keyboard combinations use plus separated names, such as Ctrl+F6. Gamepad combinations use comma separated names such as Back,LeftShoulder or LeftTrigger,RightTrigger. Back corresponds to the View button on Xbox style controllers.

The menu toggle and the radial trigger must differ. When both use the same key or controller combination, the menu toggle takes priority and the radial trigger does nothing, so change Radial Key as well when moving the menu to F6.

GamepadIconStyle changes the displayed button artwork. Auto uses PlayStation prompts for native DualSense input and Xbox prompts for XInput, including controllers presented as Xbox devices by Steam Input. GamepadToggle continues to use the same controller names with every icon style.

## Persistence responsibilities

CrimsonModMenu.ini stores the host's configuration. Participating mods manage their own settings through their save callbacks and chosen configuration format. AutoSave requests those callbacks, so each mod controls how the resulting values are written. Mods that use [host persistence](Host-Persistence.md) have their values stored by the menu under Bin64\CrimsonModMenu\<mod_id>, one folder and one INI file per mod.

The RadialEntries section stores up to 1024 shortcuts in their selected order. Add and Remove in the [radial menu](Radial-Menu.md) update this section automatically. Repeated additions retain one copy. Temporarily unavailable mods and controls keep their stored shortcuts. Restoring the host's default settings preserves this list. Mod authors' per-control placement settings remain separate from the player's shortcut choices.

## Performance diagnostics

Record performance diagnostics on the General tab writes Performance, and the Diagnostics tab then appears directly before About. Turning the switch off hides that tab again, so the menu keeps only what is actually being recorded. The aggregation period slider sits beside that switch on the same General section and writes PeriodSeconds. Because the menu and the INI hold the same values, using the menu and editing the file by hand are equivalent. Diagnostics are on by default, and the memory and utilisation curves on the Diagnostics tab refresh once per second while it is visible; with the switch off the frame path reads one atomic flag and never samples, so disabling it costs nothing.

With this option and Diagnostic Logging enabled, a game window that stops responding for five seconds triggers a wait chain report and a thread stack snapshot. See [Crash and freeze reports](Troubleshooting.md#crash-and-freeze-reports).

The [Diagnostics tab](Usage.md#read-performance-diagnostics) groups memory and utilisation into four plots each. Memory limits adjust independently. Utilisation stays between 0% and 100%. The compact overlay includes a white frame rate trace. These display choices require no additional INI keys.

Measured frame pacing feeds two charts on the Diagnostics tab, frame rate and frame time, which keep filling while the menu is closed. Each aggregation window also writes a summary to the host session log, described in [Managed logging](Logging.md).

## Callback timeouts

CallbackTimeoutMs applies to each callback invoked by the menu, including queries, settings events, custom drawing, custom pages, overlays, and dialog results. The limit is captured when the callback starts. Invalid values use 2000 milliseconds. Close the game, edit the value, and restart to apply it. For example, a value of 3000 gives each callback three seconds.

When a callback reaches its limit, the session log records the mod ID, callback name, thread ID, elapsed time, and how many timed-out calls have occurred. The menu keeps calling that mod: once 5 calls have timed out, it adds a thread stack dump and skips subsequent callbacks for that mod until the game restarts. A call that keeps running past its limit also writes one thread stack dump for each further multiple of the limit, up to 5 dumps per call. Registering the same mod again keeps this skipped state. Queries and input callbacks that return after timing out yield an unsuccessful result while retried calls still run, and a timed out save retains the pending changes state.

Monitoring checks active calls periodically, so detection can occur shortly after the configured limit. A timeout leaves an executing callback on its original thread until it returns. An infinite loop can therefore keep the game stalled. See [Callback timeouts & fault recovery](Callback-Timeouts.md) for recovery steps.

## Background appearance

Under General, Background, select Menu Background and adjust the independent Menu Background Opacity and Radial Background Opacity sliders. Zero makes the backdrop transparent. A value of 100 preserves its original strength. Text, icons and controls retain their readability. These controls affect the host background; mods control the opacity of their own drawing.

Automatic is the default. It detects the current local player and switches to the game's translucent settings background during play, then returns to the main-menu background when the local player is removed. Opening the game process alone does not count as entering gameplay. Detection updates periodically, including while the menu is closed. Native gameplay settings use a different background and opacity from the main-menu presentation; the radial keeps its native masked backdrop.

Your saved percentages remain in effect across automatic changes. Choose Gameplay or Menu to select a background explicitly. When detection is unavailable for a game version or the current state cannot be read, Automatic uses the main-menu presentation. Manual choices remain available. A transparent custom page takes precedence over the menu backdrop setting while that page is open.
