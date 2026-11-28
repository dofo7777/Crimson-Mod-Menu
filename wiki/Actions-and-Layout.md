# Actions and layout

Mods can put frequently used page actions in the bottom keyguide bar and display standalone buttons as wide rows with a description underneath. These optional exports extend API version 1 without changing its function table or registration ABI. Resolve the exports by name after connecting, and retain ordinary buttons when an export is unavailable.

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

Registering an enabled action on Space or gamepad Start gives that tab ownership of saving. Its standard Save and Reset prompts and inputs are disabled on both devices, so an editor with its own draft and save action cannot accidentally invoke the host's defaults. The mod may still register its own Reset action explicitly. Disabling or removing the custom Save action restores normal host behavior.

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

## Integration responsibilities

Load the mod's configuration before publishing its pages. Keep an owned model for the current browsing or editing view. In on_button_clicked, copy the tab and action keys before returning if another thread will handle the operation. The callback must stay short; queue file work and configuration persistence to a worker. Save explicitly when the player's chosen action calls for it, and republish the resulting view and actions after completion.

For example, a location list can register New, Previous, Next, and Refresh, with ordinary wide rows opening each location. Its editor can replace those with Save, Delete, and Back. Delete can use the existing confirmation dialog API before changing data. The callback distinguishes these operations by their stable action keys, while labels can change with the language.

Keep the host module loaded while calling these extensions. Stop worker updates before unregistering the mod, and keep callback state alive until unregister has completed. A missing extension should leave the mod operable through its ordinary controls.
