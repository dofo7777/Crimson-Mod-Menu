# Actions and layout

Mods can put frequently used page actions in the bottom keyguide bar, attach icons to ordinary rows and display standalone buttons as wide rows with a description underneath. These optional exports extend API version 1 without changing its function table or registration ABI. Resolve the exports by name after connecting, and retain ordinary buttons when an export is unavailable.

## Page actions

CrimsonModMenu_SetTabActions accepts mod_id, tab_key, actions, and count. Use the CrimsonModMenuSetTabActionsFn function type. Register the mod first. The host copies all entries and strings before returning. Each call replaces the tab's complete action list, and count zero clears it. A tab accepts up to four actions.

| CrimsonTabAction field | Meaning |
| --- | --- |
| key | Stable action identity, delivered as item_key to on_button_clicked |
| label | Localized short action label, up to 256 UTF 8 bytes |
| keyboard_vk | One Windows virtual key code, or zero to omit the keyboard binding |
| gamepad_button | One XInput digital button bit, or zero to omit the gamepad binding |
| enabled | Zero hides and disables the action; nonzero enables it |

Each entry needs at least one binding. Keys, keyboard bindings, and gamepad bindings must be unique within the list. Directional arrows, W, A, S, D, gamepad directions, and F5 are reserved. A custom Back action must bind both Escape and gamepad B together. Other supported gamepad bindings are A, X, Y, Start, View, the shoulder buttons, and the stick buttons. Analog triggers and chords are outside this interface. Keyboard actions require an unmodified key press. An action that conflicts with the currently configured menu toggle is temporarily unavailable.

The bar uses the active input device's icons, including the selected controller icon style. Buttons can also be clicked. Long bars wrap onto additional lines and leave room for scrolling content. Actions sharing a standard page shortcut take priority. When A has a custom action, X remains available to activate the selected row.

Registering an enabled action on Space, gamepad A, or gamepad Start gives that tab ownership of saving. Its standard Save and Reset prompts and inputs are disabled on both devices, so an editor with its own draft and save action cannot accidentally invoke the host's defaults. The mod may still register its own Reset action explicitly. Disabling or removing the custom Save action restores normal host behavior.

Actions run once per press. Text editing, key recording, searches, file pickers, confirmation dialogs, and custom pages pause page actions. Escape and B normally navigate back; a registered Back action can instead return from a mod's detail view to its list. Keep that return action available whenever the mod enters such a view.

A return value of 1 means the list was accepted. Zero means invalid arguments or an unregistered mod. Action lists survive tab refreshes and are removed when the mod unregisters. Update the list when the language or page context changes. The host verifies that the tab and action still exist before dispatching its callback.

## Tabs managed by the mod

CrimsonModMenu_SetTabManaged accepts mod_id, tab_key, and managed. Resolve it with CrimsonModMenuSetTabManagedFn. A nonzero managed value declares that the mod owns that tab's editing, persistence, and confirmation flow. Zero restores normal host management. Register this policy immediately after mod registration, before the player edits the tab.

Values still update and reach on_setting_changed normally. They do not mark the mod as having unsaved host settings, trigger automatic saving, or enter the host's configuration export. The tab has no default Save or Reset controls or keyboard actions; its registered actions remain available. Host reset and discard operations skip managed tabs. Use this for search filters, location browsers, and editors with their own Save, Delete, and Back actions.

The host copies the policy by tab identity, retains it through content refreshes and delayed tab loading, and removes it on unregister. A return value of 1 means the policy was accepted. Zero means invalid identifiers or an unregistered mod. Changing the policy does not erase an existing unsaved flag or changes on other tabs. A mod that enables the policy after editing must resolve those earlier changes through the normal save or discard flow.

## Wide action rows and descriptions

CrimsonModMenu_SetItemPresentation accepts mod_id, tab_key, item_key, and a presentation bit mask. Use the CrimsonModMenuSetItemPresentationFn function type. Set the presentation after registration, including before the item is first loaded.

| Flag | Value | Result |
| --- | --- | --- |
| CRIMSON_PRESENTATION_DEFAULT | 0 | Removes the presentation override |
| CRIMSON_PRESENTATION_ACTION_ROW | 1 | A BUTTON uses the full row width with no separate right side button |
| CRIMSON_PRESENTATION_DESCRIPTION_BELOW | 2 | Displays the item's description beneath its title |

Combine flags 1 and 2 for a list entry containing a name and useful context, such as a location's category, distance, or status. Titles and descriptions wrap, and the row expands to fit the actual text. Whole row buttons retain their normal activation, read only state, and confirmation behavior. Other controls retain their usual interactive area. Use the existing section controls to organize forms into collapsible groups.

A return value of 1 means the override was accepted; zero means invalid arguments or an unregistered mod. Overrides survive content refreshes and are removed on unregister. Pass zero for old item keys when replacing dynamically generated entries, so obsolete overrides do not accumulate.

## Leading row icons

CrimsonModMenu_SetItemIcon attaches an image to an ordinary setting row by mod_id, tab_key and item_key. Resolve it as CrimsonModMenuSetItemIconFn after registering the mod. The extension leaves API version 1 and its registration ABI unchanged. An older host without this export continues to show the ordinary text row.

Pass a CrimsonItemIcon descriptor to set or replace the image, or a null descriptor to clear it. The function copies the pixels before returning. It returns 1 when accepted and 0 for invalid arguments, an unregistered mod or a resource limit. A rejected update retains the previous icon. The mod owns the input buffer and can release it after the call returns. Its memory must remain readable and unchanged throughout the call.

| CrimsonItemIcon field | Required value |
| --- | --- |
| struct_size | sizeof(CrimsonItemIcon) |
| width, height | Each dimension is between 1 and 256 pixels |
| stride_bytes | At least width × 4 bytes per row |
| pixels_rgba8 | Top to bottom RGBA8 pixels with straight alpha |
| byte_count | Readable buffer size, at least (height − 1) × stride_bytes + width × 4 |

Each mod can retain up to 4,096 icon identities and 32 MiB of image storage. Each image counts as width × height × 8 bytes toward that storage limit. Clear obsolete keys when changing a dynamic list. Reusing the same identity replaces its image; an identical image leaves the current presentation intact.

Icons use the file browser's leading image placement and shadow: a 25 pixel left inset, a 27 pixel image slot, a 15 pixel gap before text and a shadow displaced by 2 pixels. Images preserve their aspect ratio, original colors and transparency. These dimensions follow the menu's normal screen scaling. The title and any description reserve the icon space and wrap to fit. Icons stay in the same ordinary row as the existing control, including wide action rows. Section headings, long text, tables, custom rows and generated child rows retain their own layouts.

Publish icons from a worker when preparing a page, before or after its content is loaded. Assignments survive content refreshes and language changes, and are cleared when the mod unregisters or replaces its registration. The mod remains responsible for decoding its images and for selecting stable item keys. Keep the ordinary row label meaningful when an icon is missing.

This helper publishes a decoded image after the mod has connected and registered. Keep setIcon null when the optional export is absent.

```cpp
struct IconPublisher {
    CrimsonModMenuSetItemIconFn setIcon = nullptr;

    bool Publish(const char* itemKey, const uint8_t* rgba,
                 uint32_t width, uint32_t height, uint32_t stride,
                 uint64_t readableBytes) const {
        if (!setIcon) return true;
        CrimsonItemIcon image{};
        image.struct_size = sizeof(image);
        image.width = width;
        image.height = height;
        image.stride_bytes = stride;
        image.pixels_rgba8 = rgba;
        image.byte_count = readableBytes;
        return setIcon("example.locations", "locations", itemKey, &image) != 0;
    }

    bool Remove(const char* itemKey) const {
        return !setIcon || setIcon("example.locations", "locations", itemKey, nullptr) != 0;
    }
};
```

Initialize setIcon with the optional export from the connected host. Keep decoded image buffers in the mod's owned page model until Publish returns. Handle a false result by retaining the ordinary row and recording a bounded error outside rendering. In on_button_clicked, use the row's item key to select the location; the icon does not add a separate callback. Load location data before publishing, save it on the mod's worker after explicit edits, and remove keys for deleted entries. Stop workers and unregister before releasing callback state or the host module. Icon metadata itself is presentation state and is published again on the next registration.

## Integration responsibilities

Load the mod's configuration before publishing its pages. Keep an owned model for the current browsing or editing view. In on_button_clicked, copy the tab and action keys before returning if another thread will handle the operation. The callback must stay short; queue file work and configuration persistence to a worker. Save explicitly when the player's chosen action calls for it, and republish the resulting view and actions after completion.

For example, a location list can register New, Previous, Next, and Refresh, with ordinary wide rows opening each location. Its editor can replace those with Save, Delete, and Back. Delete can use the existing confirmation dialog API before changing data. The callback distinguishes these operations by their stable action keys, while labels can change with the language.

Keep the host module loaded while calling these extensions. Stop worker updates before unregistering the mod, and keep callback state alive until unregister has completed. A missing extension should leave the mod operable through its ordinary controls.
