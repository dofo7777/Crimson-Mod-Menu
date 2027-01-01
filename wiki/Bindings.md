# Bindings and Input Filters

Keyboard and gamepad bindings are STRING values. The menu captures user input and returns a readable combination. [Hotkey listeners](Hotkeys.md) let the host watch these values and call the mod automatically, including before the settings page is opened. Mods can also interpret bindings themselves with the C++ helpers.

All examples on this page use API version 1 and registration ABI version 1. The Latest C++ SDK, Legacy 1.1.0 C++ SDK and C API forms are different SDK shapes for the same CrimsonModMenuApiV1 function table. They are not different API versions. Product version 2.2.5 does not change either version.

The examples assume that the mod has negotiated the table and completed registration. The mod owns its state, configuration loading and saving, callback lifetime and error handling. Check returned results and remove listeners, filters and other published state before unregistration.

## Value formats & capture

| Device | Value | Meaning |
| --- | --- | --- |
| Keyboard | F5 | Function key F5 |
| Keyboard | Ctrl+F6 | Ctrl together with F6 |
| Keyboard | Alt+Shift+K | Alt and Shift together with K |
| Gamepad | A | Face button A |
| Gamepad | Back,LeftShoulder | View together with LB |
| Gamepad | Touchpad,LeftShoulder | Press the touchpad down with L1 |
| Gamepad | LeftTrigger,RightTrigger | Both triggers |

An empty string clears the assignment. CRIMSON_CONTROL_KEYBIND captures keyboard combinations by default, and a filter can opt into mouse buttons. CRIMSON_CONTROL_GAMEPAD_BIND captures controller buttons and triggers.

Esc cancels capture. Delete and Backspace clear a keyboard assignment. These capture actions retain their special roles while a filter is active. The completed value arrives through on_setting_changed with CRIMSON_VALUE_STRING.

Punctuation is captured as a key plus its modifiers. The binding picker uses the active keyboard layout to choose the punctuation icon or text label. For example, on Brazilian ABNT, the same key produces slash alone and question mark with Shift. The two shortcuts are distinct, and the picker shows Shift plus the slash icon for the latter. The keyboard Menu (Application) key saves as Apps, and Menu and Application are accepted aliases. In keyboard bindings it is distinct from Alt and from the controller's Menu button.

## PlayStation buttons

On DualShock 4, DualSense and DualSense Edge, select a gamepad binding, release all buttons, press the desired combination together and release it. Press the touchpad until it clicks. Touching or swiping the surface alone leaves capture waiting. Share or Create with L1 remains the menu default. Share or Create with R1 remains the radial default.

The parser accepts these names in gamepad fields without regard to case. Saved values use the standard names. Each button may occur only once, so Share,Back is invalid.

| Button names | Saved names in the same order |
| --- | --- |
| Share, Create or View | Back |
| Options or Menu | Start |
| Touchpad or TouchpadClick | Touchpad |
| Cross, Circle, Square, Triangle | A, B, X, Y |
| L1 or LB, R1 or RB | LeftShoulder, RightShoulder |
| L2 or LT, R2 or RT | LeftTrigger, RightTrigger |
| L3 or LS, R3 or RS | LeftStick, RightStick |
| DPadUp, DPadDown, DPadLeft, DPadRight | Same names |

The C++ SDK saves combinations in a fixed order. The [keyguide](Pages.md#keyguide-icon--keyguide-button-draw_keyguide) shows the first four supported icons in that order.

1. DPadUp, DPadDown, DPadLeft, DPadRight
2. Start, Back, Touchpad
3. LeftStick, RightStick, LeftShoulder, RightShoulder
4. A, B, X, Y
5. LeftTrigger, RightTrigger

When only a virtual Xbox controller is visible, XInput cannot distinguish a touchpad click from a mapped button. If capture shows Back or no input, try disabling Steam Input for the game so native reports can reach it. Selecting PlayStation artwork only changes the prompts. Keep a keyboard shortcut available while testing. Older hosts and SDK parsers can reject Touchpad, so retain a standard binding for compatibility and check registration results.

## Registering bindings

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Bind both keyboard and controller shortcuts safely to Setting<std::string>.
crimson::Setting<std::string> g_toggleKey{"Ctrl+F5"};
crimson::Setting<std::string> g_padChord{"Back,LeftShoulder"};

void BuildBindingItems(crimson::App& app) {
    auto sec = app.Tab("Input", "Input").Section("Shortcuts", "Shortcuts");
    sec.Keybind("ToggleHud", "HUD toggle key", g_toggleKey);
    sec.GamepadBind("PadToggleHud", "HUD controller chord", g_padChord);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
int BuildBindingItemsLegacy(const char*, const char*, CrimsonModTabContent* out, void*) {
    static thread_local CrimsonModSettingItem items[2];
    static thread_local CrimsonModSection section;
    items[0] = crimson::Keybind("ToggleHud", "HUD toggle key", "Ctrl+F5");
    items[1] = crimson::GamepadBind("PadToggleHud", "HUD controller chord", "Back,LeftShoulder");
    section = { "Shortcuts", "Shortcuts", items, 2 };
    out->sections = &section;
    out->section_count = 1;
    return 1;
}
```

#### C API

```c
int BuildBindingItemsC(const char* tab, const char* lang, CrimsonModTabContent* out, void* user) {
    static CrimsonModSettingItem items[2];
    static CrimsonModSection section;
    (void)tab; (void)lang; (void)user;
    memset(items, 0, sizeof(items));

    items[0].key = "ToggleHud";
    items[0].title = "HUD toggle key";
    items[0].control_type = CRIMSON_CONTROL_KEYBIND;
    items[0].default_value.type = CRIMSON_VALUE_STRING;
    items[0].default_value.str_val = "Ctrl+F5";
    items[0].current_value = items[0].default_value;

    items[1].key = "PadToggleHud";
    items[1].title = "HUD controller chord";
    items[1].control_type = CRIMSON_CONTROL_GAMEPAD_BIND;
    items[1].default_value.type = CRIMSON_VALUE_STRING;
    items[1].default_value.str_val = "Back,LeftShoulder";
    items[1].current_value = items[1].default_value;

    section.key = "Shortcuts";
    section.title = "Shortcuts";
    section.items = items;
    section.item_count = 2;
    out->sections = &section;
    out->section_count = 1;
    return 1;
}
```

<!-- sdk-tabs:end -->

## Category filtering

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

The default policy includes keyboard and gamepad categories. Keyboard chords are filtered by the main key. Controller chords pass when every member is permitted. A zero categories value permits clearing and cancelling capture while rejecting assignable inputs.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Opt a keybind into mouse buttons alongside letter and digit keys.
void AllowMouseAndAlphaKeys(crimson::App& app, crimson::Setting<std::string>& key) {
    app.Tab("Input", "Input")
       .Section("Aim", "Aiming")
       .Keybind("FocusKey", "Focus button", key)
       .BindingFilter(CRIMSON_BIND_LETTERS | CRIMSON_BIND_DIGITS | CRIMSON_BIND_MOUSE);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
void AllowMouseAndAlphaKeysLegacy(crimson::Mod& mod) {
    CrimsonBindingFilter filter{};
    filter.struct_size = sizeof(filter);
    filter.categories = CRIMSON_BIND_LETTERS | CRIMSON_BIND_DIGITS | CRIMSON_BIND_MOUSE;
    mod.SetBindingFilter("Input", "FocusKey", &filter);
}
```

#### C API

```c
void AllowMouseAndAlphaKeysC(const CrimsonModMenuApiV1* api) {
    if (!api || !api->set_binding_filter) return;
    CrimsonBindingFilter filter;
    memset(&filter, 0, sizeof(filter));
    filter.struct_size = sizeof(filter);
    filter.categories = CRIMSON_BIND_LETTERS | CRIMSON_BIND_DIGITS | CRIMSON_BIND_MOUSE;
    api->set_binding_filter("example_mod", "Input", "FocusKey", &filter);
}
```

<!-- sdk-tabs:end -->

## Allow & deny code lists

CrimsonBindingFilter provides fine grained allow and deny lists inside the chosen categories.

| Field | Meaning |
| --- | --- |
| struct_size | At least sizeof(CrimsonBindingFilter) |
| categories | Bitwise combination of allowed categories |
| allow_codes | Optional array of permitted input codes |
| allow_count | Number of permitted codes, up to 256 |
| deny_codes | Optional array of excluded input codes |
| deny_count | Number of excluded codes, up to 256 |

The host copies both arrays when accepting the filter. A positive count requires a valid array pointer. An empty allow list admits all codes in the chosen categories, then the deny list takes precedence. Keyboard and mouse arrays use Win32 virtual key codes. Gamepad arrays use individual XInput button bits, bit 16 (65536) for LeftTrigger, bit 17 (131072) for RightTrigger and CRIMSON_GAMEPAD_TOUCHPAD at bit 18 (262144) for a physical touchpad click. Put each allowed controller member in the array separately.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Allow only F6 or F7 for a keyboard binding, and exclude triggers for a gamepad binding.
bool RestrictSpecificInputs(crimson::App& app) {
    const uint32_t allow_keys[] = { VK_F6, VK_F7 };
    CrimsonBindingFilter key_filter{};
    key_filter.struct_size = sizeof(key_filter);
    key_filter.categories = CRIMSON_BIND_FUNCTION;
    key_filter.allow_codes = allow_keys;
    key_filter.allow_count = 2;

    const uint32_t deny_triggers[] = { 65536u, 131072u };
    CrimsonBindingFilter pad_filter{};
    pad_filter.struct_size = sizeof(pad_filter);
    pad_filter.categories = CRIMSON_BIND_GAMEPAD;
    pad_filter.deny_codes = deny_triggers;
    pad_filter.deny_count = 2;

    return app.Mod().SetBindingFilter("Input", "QuickAction", &key_filter) &&
           app.Mod().SetBindingFilter("Input", "PadAction", &pad_filter);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
// Apply the same two filters through the legacy Mod wrapper.
bool RestrictSpecificInputsLegacy(crimson::Mod& mod) {
    const uint32_t allow_keys[] = { VK_F6, VK_F7 };
    CrimsonBindingFilter key_filter{};
    key_filter.struct_size = sizeof(key_filter);
    key_filter.categories = CRIMSON_BIND_FUNCTION;
    key_filter.allow_codes = allow_keys;
    key_filter.allow_count = 2;

    const uint32_t deny_triggers[] = { 65536u, 131072u };
    CrimsonBindingFilter pad_filter{};
    pad_filter.struct_size = sizeof(pad_filter);
    pad_filter.categories = CRIMSON_BIND_GAMEPAD;
    pad_filter.deny_codes = deny_triggers;
    pad_filter.deny_count = 2;

    return mod.SetBindingFilter("Input", "QuickAction", &key_filter) &&
           mod.SetBindingFilter("Input", "PadAction", &pad_filter);
}
```

#### C API

```c
/* Apply the same two filters through the shared version 1 table. */
int RestrictSpecificInputsC(const CrimsonModMenuApiV1* api) {
    const uint32_t allow_keys[] = { VK_F6, VK_F7 };
    const uint32_t deny_triggers[] = { 65536u, 131072u };
    CrimsonBindingFilter key_filter;
    CrimsonBindingFilter pad_filter;
    if (!api || !CRIMSON_API_HAS(*api, set_binding_filter)) return 0;

    memset(&key_filter, 0, sizeof(key_filter));
    key_filter.struct_size = sizeof(key_filter);
    key_filter.categories = CRIMSON_BIND_FUNCTION;
    key_filter.allow_codes = allow_keys;
    key_filter.allow_count = 2;

    memset(&pad_filter, 0, sizeof(pad_filter));
    pad_filter.struct_size = sizeof(pad_filter);
    pad_filter.categories = CRIMSON_BIND_GAMEPAD;
    pad_filter.deny_codes = deny_triggers;
    pad_filter.deny_count = 2;

    if (!api->set_binding_filter("example_mod", "Input", "QuickAction", &key_filter)) return 0;
    return api->set_binding_filter("example_mod", "Input", "PadAction", &pad_filter);
}
```

<!-- sdk-tabs:end -->

## Removing & scoping filters

| Parameter | Meaning |
| --- | --- |
| mod_id | Registered mod identity |
| tab_key | Specific tab, or null or empty for an item policy across tabs |
| item_key | Target setting key |
| filter | CrimsonBindingFilter descriptor; null removes the policy at this scope |

set_binding_filter returns 1 when the policy is accepted and 0 otherwise. Filters can be registered before a tab's content is loaded and remain active through content refreshes. A policy for a specific tab takes precedence over a wildcard tab policy.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Clear a tab-specific binding restriction at runtime using the underlying Mod helper.
void ClearKeybindFilter(crimson::App& app) {
    app.Mod().SetBindingFilter("Input", "QuickAction", nullptr);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
void ClearKeybindFilterLegacy(crimson::Mod& mod) {
    mod.SetBindingFilter("Input", "QuickAction", nullptr);
}
```

#### C API

```c
void ClearKeybindFilterC(const CrimsonModMenuApiV1* api) {
    if (api && api->set_binding_filter) {
        api->set_binding_filter("example_mod", "Input", "QuickAction", NULL);
    }
}
```

<!-- sdk-tabs:end -->

The C++ Binding helpers can parse, serialize, and match these values. See [C++ Client and Helpers](Cpp.md) for the helper names and intended workflow.
