# Configuration

CrimsonModMenu.ini lives beside CrimsonModMenu.asi. The menu reads it during initialization and persists its own settings as they change. Close the game before editing the file manually, then restart to load the edited values.

## Options

| Section | Key | Default | Meaning |
| --- | --- | --- | --- |
| Localization | Language | Auto | Follow the game's language, with the Windows language as a fallback |
| Input | ToggleKey | F5 | Keyboard shortcut used to toggle the menu |
| Input | GamepadToggle | Back,LeftShoulder | Controller combination for opening and closing the menu |
| Input | GamepadIconStyle | Xbox | Icon family, either Xbox or PlayStation |
| Input | ForceGamepadUI | false | Use gamepad presentation while working with keyboard or mouse |
| Input | ForceVirtualKeyboard | false | Show the virtual keyboard during mouse text editing as well |
| Input | VirtualGamepadOverlay | false | Show a clickable controller panel for simulated controller input |
| Radial | Enabled | true | Enable the hold-to-open [radial quick menu](Radial-Menu.md) |
| Radial | Key | F6 | Keyboard key held to show the radial quick menu |
| Radial | GamepadKey | LeftShoulder,RightShoulder | Controller combination held to show the radial quick menu |
| General | AutoSave | false | Request saving when mod settings change |
| Audio | Volume | 100 | Menu sound volume, from 0 through 100; zero mutes host and mod playback independently of game volume |
| Safety | CallbackTimeoutMs | 2000 | Elapsed time limit in milliseconds for a mod callback; 0 disables monitoring, 100 through 60000 are accepted |

Use true or false for Boolean options. Use the exact section and key names shown above. Language choices and canonical values appear in [Localization](Localization.md).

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

## Binding names

Keyboard combinations use plus separated names, such as Ctrl+F6. Gamepad combinations use comma separated names such as Back,LeftShoulder or LeftTrigger,RightTrigger. Back corresponds to the View button on Xbox style controllers.

The menu toggle and the radial trigger must differ. When both use the same key or controller combination, the menu toggle takes priority and the radial trigger does nothing, so change Radial Key as well when moving the menu to F6.

GamepadIconStyle changes the displayed button artwork. GamepadToggle continues to use the same canonical controller names with either icon family.

## Persistence responsibilities

CrimsonModMenu.ini stores the host's configuration. Participating mods manage their own settings through their save callbacks and chosen configuration format. AutoSave requests those callbacks, so each mod controls how the resulting values are written.

## Callback timeouts

CallbackTimeoutMs applies to each callback invoked by the menu, including queries, settings events, custom drawing, custom pages, overlays, and dialog results. The limit is captured when the callback starts. Invalid values use 2000 milliseconds. Close the game, edit the value, and restart to apply it. For example, a value of 3000 gives each callback three seconds.

When a callback reaches its limit, the session log records the mod ID, callback name, thread ID, and elapsed time. The menu skips subsequent callbacks for that mod until the game restarts. Registering the same mod again keeps this disabled state. Queries and input callbacks that return after timing out yield an unsuccessful result, and a timed out save retains the pending changes state.

Monitoring checks active calls periodically, so detection can occur shortly after the configured limit. A timeout leaves an executing callback on its original thread until it returns. An infinite loop can therefore keep the game stalled. See [Callback timeouts & fault recovery](Callback-Timeouts.md) for recovery steps.
