# Actions and layout

Mods can put frequently used page actions in the bottom keyguide bar, give tabs custom save flows, attach icons to ordinary rows, and display standalone buttons as wide rows with a description underneath. These operations share CrimsonModMenuApiV1 with every other feature.

All examples on this page use API version 1 and registration ABI version 1. The Latest C++ SDK, Legacy 1.1.0 C++ SDK and C API forms are different SDK shapes for the same CrimsonModMenuApiV1 function table. They are not different API versions. Product version 2.2.5 does not change either version.

The examples assume that the mod has negotiated the table and completed registration before calling these operations. The mod owns its state, configuration loading and saving, callback lifetime and error handling. Check every returned result, keep callback state alive until the host releases it, and clear published hints, actions, icons and presentation overrides during page exit or before unregistration.

## Page actions

set_tab_actions accepts mod_id, tab_key, actions and count. Register the mod first. Each successful call replaces the tab's complete action list, up to four actions. A count of zero clears the list. A null array with a positive count returns 0 and preserves the previous list.

| CrimsonTabAction field | Meaning |
| --- | --- |
| key | Stable action identity, delivered as item_key to on_button_clicked |
| label | Localized short action label, up to 256 UTF 8 bytes |
| keyboard_vk | One Windows virtual key code, or zero to omit the keyboard binding |
| gamepad_button | One face button, shoulder button, stick press, Start, Back or CRIMSON_GAMEPAD_TOUCHPAD. Use zero to omit the gamepad binding. Directions, triggers, combinations and reserved bits are rejected. |
| enabled | Zero hides and disables the action. A nonzero value enables it. |

Each entry needs at least one unique binding. Directional arrows, W, A, S, D, gamepad directions and F5 are reserved. Modifier keys and other reserved keyboard inputs are rejected. A custom Back action must bind both Escape and gamepad B together. Registering an enabled action on Space, gamepad A or gamepad Start transfers saving ownership for that tab from the menu to your mod.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Publish two general page actions and report registration failure.
bool AddTabBarActions(crimson::App& app) {
    const CrimsonTabAction actions[] = {
        { "refresh", "Refresh", VK_F6, XINPUT_GAMEPAD_X, 1 },
        { "reset", "Reset", VK_DELETE, XINPUT_GAMEPAD_Y, 1 },
    };
    return app.Mod().SetTabActions("General", actions, 2);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
// Publish the same actions through the legacy Mod wrapper.
bool AddTabBarActionsLegacy(crimson::Mod& mod) {
    const CrimsonTabAction actions[] = {
        { "refresh", "Refresh", VK_F6, XINPUT_GAMEPAD_X, 1 },
        { "reset", "Reset", VK_DELETE, XINPUT_GAMEPAD_Y, 1 },
    };
    return mod.SetTabActions("General", actions, 2);
}
```

#### C API

```c
/* Publish the same actions through the shared version 1 table. */
int AddTabBarActionsC(const CrimsonModMenuApiV1* api) {
    const CrimsonTabAction actions[] = {
        { "refresh", "Refresh", VK_F6, XINPUT_GAMEPAD_X, 1 },
        { "reset", "Reset", VK_DELETE, XINPUT_GAMEPAD_Y, 1 },
    };
    if (!api || !CRIMSON_API_HAS(*api, set_tab_actions)) return 0;
    return api->set_tab_actions("example_mod", "General", actions, 2);
}
```

<!-- sdk-tabs:end -->

## Key hints

Register the mod before calling set_mod_key_hints. Each successful call replaces the complete list of up to CRIMSON_KEY_HINT_MAX_COUNT (8) hints. Pass a count of zero with a null or valid array to clear the list. A null array with a positive count returns 0 and preserves the previous list.

| CrimsonKeyHint field | Meaning |
| --- | --- |
| key | Stable hint identity, unique within the list |
| label | Localized action label, 1 to CRIMSON_KEY_HINT_MAX_LABEL_BYTES (256) UTF 8 bytes |
| keyboard_vk | One Windows virtual key code or up to four codes packed with CRIMSON_KEY_HINT_PACK_VK2, CRIMSON_KEY_HINT_PACK_VK3 or CRIMSON_KEY_HINT_PACK_VK4. The first packed byte must be nonzero. Use zero to omit the keyboard hint. |
| gamepad_button | One or more bits from CRIMSON_GAMEPAD_BINDING_MASK, including triggers and CRIMSON_GAMEPAD_TOUCHPAD. Use zero to omit the gamepad hint. |

The footer shows up to four supported icons per hint in [binding order](Bindings.md#playstation-buttons). Unsupported bits are omitted from the drawing. A hint with no supported icon for the current device is skipped. [Preview pages](Capture-and-Streams.md#preview-pages-and-capture-exclusion) draw their own prompts.

Each entry needs at least one input. A repeated key or a repeated binding in the same list is rejected. Strings are copied, so the caller's buffers can be freed immediately, and the list survives until it is replaced or the mod unregisters. A rejected call returns 0 and leaves the previous list untouched. Entries of a disabled mod are never drawn.

Your mod's hints appear in the footer of its third level page in the order you publish them. The menu's Back guide stays at the right end, including when the footer wraps. It shows Esc on keyboard and the Back button on the current gamepad. Leave Back out of your hint list because the menu supplies it. Publish the list from the page enter callback and clear it from the page exit callback.

Hints are display only and bind nothing, so list exactly the inputs your page really reacts to. A third level page receives page actions and mouse events rather than raw keyboard keys, so other keys reach a hotkey or a settings row instead of the page.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Publish display hints on page entry and clear them on page exit.
bool PublishPageHints(crimson::App& app) {
    return app.SetKeyHints({
        { "refresh", "Refresh", VK_F6, XINPUT_GAMEPAD_X },
        { "apply", "Apply", CRIMSON_KEY_HINT_PACK_VK2('Q', 'E'),
          CRIMSON_GAMEPAD_TOUCHPAD | XINPUT_GAMEPAD_LEFT_SHOULDER },
        { "reset", "Reset", VK_DELETE, XINPUT_GAMEPAD_Y },
    });
}

bool ClearPageHints(crimson::App& app) {
    return app.ClearKeyHints();
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
// Publish the same hints through the legacy Mod wrapper.
bool PublishPageHintsLegacy(crimson::Mod& mod) {
    const std::vector<crimson::KeyHint> hints = {
        { "refresh", "Refresh", VK_F6, XINPUT_GAMEPAD_X },
        { "apply", "Apply", CRIMSON_KEY_HINT_PACK_VK2('Q', 'E'),
          CRIMSON_GAMEPAD_TOUCHPAD | XINPUT_GAMEPAD_LEFT_SHOULDER },
        { "reset", "Reset", VK_DELETE, XINPUT_GAMEPAD_Y },
    };
    return mod.SetKeyHints(hints);
}

bool ClearPageHintsLegacy(crimson::Mod& mod) {
    return mod.ClearKeyHints();
}
```

#### C API

```c
/* Publish the same hints, or clear them when page_open is zero. */
int PublishPageHintsC(const CrimsonModMenuApiV1* api, const char* mod_id, int page_open) {
    const CrimsonKeyHint hints[] = {
        { "refresh", "Refresh", VK_F6, XINPUT_GAMEPAD_X },
        { "apply", "Apply", CRIMSON_KEY_HINT_PACK_VK2('Q', 'E'),
          CRIMSON_GAMEPAD_TOUCHPAD | XINPUT_GAMEPAD_LEFT_SHOULDER },
        { "reset", "Reset", VK_DELETE, XINPUT_GAMEPAD_Y },
    };
    if (!api || !CRIMSON_API_HAS(*api, set_mod_key_hints)) return 0;
    if (!page_open) return api->set_mod_key_hints(mod_id, NULL, 0);
    return api->set_mod_key_hints(mod_id, hints, 3);
}
```

<!-- sdk-tabs:end -->

## Tabs managed by the mod

set_tab_managed declares that the mod owns a tab's editing, persistence and confirmation flow. Values still reach change callbacks normally, while host auto-save, unsaved markers, default Save or Reset guides, host export and Discard skip the tab. Use this for search filters, browsers or custom editors.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Mark a general tab as managed and report rejection.
bool ConfigureManagedTab(crimson::App& app) {
    return app.Mod().SetTabManaged("General", true);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
// Mark the same tab through the legacy Mod wrapper.
bool ConfigureManagedTabLegacy(crimson::Mod& mod) {
    return mod.SetTabManaged("General", true);
}
```

#### C API

```c
/* Mark the same tab through the shared version 1 table. */
int ConfigureManagedTabC(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, set_tab_managed)) return 0;
    return api->set_tab_managed("example_mod", "General", 1);
}
```

<!-- sdk-tabs:end -->

## Wide action rows & descriptions

set_item_presentation changes how a setting row lays out its title, action area and description.

| Flag | Value | Result |
| --- | --- | --- |
| CRIMSON_PRESENTATION_DEFAULT | 0 | Removes the presentation override |
| CRIMSON_PRESENTATION_ACTION_ROW | 1 | A BUTTON uses the full row width with no separate right side button |
| CRIMSON_PRESENTATION_DESCRIPTION_BELOW | 2 | Displays the item's description beneath its title |

Combine flags 1 and 2 for list entries carrying a name plus context underneath.

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Apply the wide row presentation and report rejection.
bool ApplyWideRowStyle(crimson::App& app) {
    return app.Mod().SetItemPresentation(
        "General", "example_row",
        CRIMSON_PRESENTATION_ACTION_ROW | CRIMSON_PRESENTATION_DESCRIPTION_BELOW);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
// Apply the same presentation through the legacy Mod wrapper.
bool ApplyWideRowStyleLegacy(crimson::Mod& mod) {
    return mod.SetItemPresentation(
        "General", "example_row",
        CRIMSON_PRESENTATION_ACTION_ROW | CRIMSON_PRESENTATION_DESCRIPTION_BELOW);
}
```

#### C API

```c
/* Apply the same presentation through the shared version 1 table. */
int ApplyWideRowStyleC(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, set_item_presentation)) return 0;
    return api->set_item_presentation(
        "example_mod", "General", "example_row",
        CRIMSON_PRESENTATION_ACTION_ROW | CRIMSON_PRESENTATION_DESCRIPTION_BELOW);
}
```

<!-- sdk-tabs:end -->

## Leading row icons

set_item_icon attaches an RGBA8 icon (1 through 256 pixels per side) to an ordinary row by mod_id, tab_key and item_key. Pass a null descriptor to clear it. Each mod may retain up to 4,096 icon identities and 32 MiB of decoded pixel storage.

| CrimsonItemIcon field | Required value |
| --- | --- |
| struct_size | sizeof(CrimsonItemIcon) |
| width, height | Each dimension is between 1 and 256 pixels |
| stride_bytes | At least width × 4 bytes per row |
| pixels_rgba8 | Top to bottom RGBA8 pixels with straight alpha |
| byte_count | Readable buffer size, at least (height − 1) × stride_bytes + width × 4 |

<!-- sdk-tabs:start -->

#### Latest C++ SDK (Recommended)

```cpp
// Validate the caller's pixels, attach the icon and report rejection.
bool AttachRowIcon(crimson::App& app, const uint8_t* rgba, uint32_t w, uint32_t h) {
    if (!rgba || !w || !h || w > 256 || h > 256) return false;
    CrimsonItemIcon icon{};
    icon.struct_size = sizeof(icon);
    icon.width = w;
    icon.height = h;
    icon.stride_bytes = w * 4u;
    icon.pixels_rgba8 = rgba;
    icon.byte_count = static_cast<uint64_t>(w) * h * 4u;
    return app.Mod().SetItemIcon("General", "example_row", &icon);
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
// Attach the same icon through the legacy Mod wrapper.
bool AttachRowIconLegacy(crimson::Mod& mod, const uint8_t* rgba, uint32_t w, uint32_t h) {
    if (!rgba || !w || !h || w > 256 || h > 256) return false;
    CrimsonItemIcon icon{};
    icon.struct_size = sizeof(icon);
    icon.width = w;
    icon.height = h;
    icon.stride_bytes = w * 4u;
    icon.pixels_rgba8 = rgba;
    icon.byte_count = static_cast<uint64_t>(w) * h * 4u;
    return mod.SetItemIcon("General", "example_row", &icon);
}
```

#### C API

```c
/* Attach the same icon through the shared version 1 table. */
int AttachRowIconC(const CrimsonModMenuApiV1* api, const uint8_t* rgba, uint32_t w, uint32_t h) {
    CrimsonItemIcon icon;
    if (!api || !CRIMSON_API_HAS(*api, set_item_icon)) return 0;
    if (!rgba || !w || !h || w > 256 || h > 256) return 0;
    icon.struct_size = sizeof(icon);
    icon.width = w;
    icon.height = h;
    icon.stride_bytes = w * 4u;
    icon.pixels_rgba8 = rgba;
    icon.byte_count = (uint64_t)w * h * 4u;
    return api->set_item_icon("example_mod", "General", "example_row", &icon);
}
```

<!-- sdk-tabs:end -->

## Integration responsibilities

Initialize the API table and registration before publishing layout state. Keep settings and callback state valid while the host can reference them. Load and save configuration through the mod's chosen persistence flow, and handle rejected calls without destroying the previous valid state. Keep callbacks short, queue file or network work to background workers, use stable item keys across languages, and clear obsolete dynamic icon, hint, action or presentation keys when regenerating lists. Remove published state before unregistration and release caller-owned buffers only after the host has copied them.
