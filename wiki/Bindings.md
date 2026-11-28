# Bindings and Input Filters

Keyboard and gamepad bindings are STRING values. The menu captures user input and returns a readable combination. [Hotkey listeners](Hotkeys.md) let the host watch these values and call the mod automatically, including before the settings page is opened. Mods can also interpret bindings themselves with the C++ helpers.

## Value examples

| Device | Value | Meaning |
| --- | --- | --- |
| Keyboard | F5 | Function key F5 |
| Keyboard | Ctrl+F6 | Ctrl together with F6 |
| Keyboard | Alt+Shift+K | Alt and Shift together with K |
| Gamepad | A | Face button A |
| Gamepad | Back,LeftShoulder | View together with LB |
| Gamepad | LeftTrigger,RightTrigger | Both triggers |

An empty string clears the assignment. CRIMSON_CONTROL_KEYBIND uses keyboard input by default, and a filter can opt into mouse buttons. CRIMSON_CONTROL_GAMEPAD_BIND uses controller input.

## set_binding_filter

| Parameter | Meaning |
| --- | --- |
| mod_id | Registered mod identity |
| tab_key | Specific tab, or null or empty for an item policy across tabs |
| item_key | Target setting key |
| filter | CrimsonBindingFilter descriptor; null removes the policy at this scope |

The result is 1 when the policy is accepted and 0 otherwise. Filters can be registered before a tab's content is loaded. They remain available through content refreshes. A policy for a specific tab takes precedence over the broader item policy.

## CrimsonBindingFilter

| Field | Meaning |
| --- | --- |
| struct_size | At least sizeof(CrimsonBindingFilter) |
| categories | Bitwise combination of allowed categories |
| allow_codes | Optional array of permitted input codes |
| allow_count | Number of permitted codes, up to 256 |
| deny_codes | Optional array of excluded input codes |
| deny_count | Number of excluded codes, up to 256 |

The host copies both arrays when accepting the filter. A positive count requires a valid array pointer. An empty allow list admits all codes in the chosen categories, then the deny list takes precedence. A zero categories value permits clearing and cancelling capture while restricting assignable inputs.

## Categories

| Constant | Value | Inputs |
| --- | --- | --- |
| CRIMSON_BIND_LETTERS | 1 | A through Z |
| CRIMSON_BIND_DIGITS | 2 | Main digits and numeric keypad digits |
| CRIMSON_BIND_FUNCTION | 4 | F1 through F24 |
| CRIMSON_BIND_NAVIGATION | 8 | Navigation keys including arrows, paging, Insert, Delete, and Tab |
| CRIMSON_BIND_MODIFIERS | 16 | Modifier keys |
| CRIMSON_BIND_OTHER_KEYS | 32 | Other keyboard keys |
| CRIMSON_BIND_MOUSE | 64 | Mouse buttons |
| CRIMSON_BIND_GAMEPAD | 128 | Controller buttons and triggers |
| CRIMSON_BIND_KEYBOARD | 63 | All keyboard categories |
| CRIMSON_BIND_ALL | 255 | All defined categories |

The default policy includes keyboard and gamepad categories. Keyboard chords are filtered by the main key. Controller chords pass when every member is permitted.

## Input codes

Keyboard and mouse arrays use Win32 virtual key codes. Gamepad arrays use individual XInput button bits, with bit 16 for LeftTrigger and bit 17 for RightTrigger. Put each allowed controller member in the array separately.

For example, a function key shortcut can select CRIMSON_BIND_FUNCTION and provide F6 and F7 in allow_codes. A controller combination restricted to triggers can select CRIMSON_BIND_GAMEPAD with code values 65536 and 131072 in allow_codes.

## Capture behavior

Esc cancels capture. Delete and Backspace clear a keyboard assignment. These capture actions retain their special roles while a filter is active. The completed value arrives through on_setting_changed with CRIMSON_VALUE_STRING.

The C++ Binding helpers can parse, serialize, and match these values. See [Cpp](Cpp.md) for the helper names and intended workflow.
