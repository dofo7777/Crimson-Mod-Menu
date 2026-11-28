# Settings Model

Settings form a hierarchy of tabs, sections, and items. The mod supplies localized presentation and current values through query callbacks. Stable keys connect those descriptions to events and saved data.

## Tabs and sections

| Type | Fields | Meaning |
| --- | --- | --- |
| CrimsonModTabDescriptor | key, title | Stable tab identity and localized label |
| CrimsonModTabList | tabs, tab_count | Array of tab descriptors and its element count |
| CrimsonModTabContent | sections, section_count | Array of sections for one tab |
| CrimsonModSection | key, title | Section identity and localized heading |
| CrimsonModSection | items, item_count | Array of setting items and its element count |
| CrimsonModSection | collapsible | 1 enables folding; 0 keeps the section expanded |
| CrimsonModSection | default_collapsed | 1 starts a collapsible section folded |
| CrimsonModSection | sec_reserved | Two bytes initialized to zero |

Provide a valid array whenever its count is positive. Keep item keys unique within a tab, including items in different sections. A tab can contain up to 16,384 setting items (CRIMSON_TAB_MAX_ITEMS) across at most 16,384 sections. Content exceeding these limits is rejected. Each table counts as one setting item; its data rows and cells have separate [table limits](Controls.md#tables).

Use concise stable keys such as General, Display, and OverlayEnabled. Item keys accept up to 256 characters. For predictable persistence, use letters, digits, underscores, and periods with trimmed boundaries. Localized titles belong in title fields.

## CrimsonModSettingItem

| Field | Meaning |
| --- | --- |
| key | Stable item identity |
| title | Localized row title, with the item key as the default display |
| description | Localized detail text, also used as the body of LONG_TEXT |
| control_type | A CrimsonControlType value from [Controls](Controls.md) |
| default_value | Value used for restoring defaults |
| current_value | Current mod value; CRIMSON_VALUE_NONE selects default_value during content ingestion |
| constraints | CrimsonSettingConstraints describing the control's behavior |
| read_only | 1 makes the item informational and excludes it from ordinary reset and save processing |
| hidden | 1 removes the item from display and focus navigation |
| reserved | Two bytes initialized to zero |

Initialize every descriptor with zero values, then populate the fields relevant to the selected control. Provide valid initial and default values as well as valid values in later updates.

## CrimsonSettingValue

A value consists of a type tag and one matching payload. Use the payload associated with that tag.

| Type tag | Numeric value | Payload | Meaning |
| --- | --- | --- | --- |
| CRIMSON_VALUE_NONE | 0 | Empty | Action or unspecified value |
| CRIMSON_VALUE_BOOL | 1 | bool_val | uint8_t, normally 0 or 1 |
| CRIMSON_VALUE_INT | 2 | int_val | Signed 32 bit integer |
| CRIMSON_VALUE_FLOAT | 3 | float_val | Single precision number |
| CRIMSON_VALUE_STRING | 4 | str_val | Pointer to text encoded as UTF 8 |
| CRIMSON_VALUE_COLOR | 5 | color_val | CrimsonColorRGBA |

CrimsonColorRGBA contains r, g, b, and a as uint8_t components, each from 0 to 255. Alpha 0 is transparent and alpha 255 is opaque.

## Change events

on_setting_changed receives tab_key, item_key, a pointer to the new CrimsonSettingValue, and user_data. Check both keys and the type tag before applying the payload. Keep a complete configuration in mod owned state, then serve current_value from that state when content is requested again.

Immediate menu changes and persistent storage are distinct stages. A mod can preview gameplay behavior immediately, retain working values, and commit them when saving.

## Saving

on_save_config receives entries, entry_count, and user_data. Each CrimsonModConfigEntry contains tab_key, item_key, and value. The supplied data is valid for the callback's duration.

The snapshot includes eligible settings from currently loaded tabs. Eligible items are writable settings with persistent values. Buttons, empty rows, descriptive text, custom rows, and items marked read_only are excluded. Hidden writable settings in loaded tabs can still participate.

Merge the supplied entries into your complete mod configuration, then persist that configuration. This preserves settings belonging to tabs the player has yet to visit. Copy the snapshot before passing it to a background save task.

The callback returns void. Provide any desired save status or error feedback through a status item or [dialog](Dialogs.md).

## Restoring defaults

Supply reset_defaults to restore the mod's values for the requested tab. A null tab_key represents all tabs. Keep the query response consistent with the restored state.

When reset_defaults is omitted, the host restores eligible loaded items to their default_value and sends corresponding on_setting_changed notifications. Mark informational content read_only to keep reset behavior focused on editable settings.

## Refreshing presentation

Use refresh when the next content query should rebuild a view. Use update_item to replace an existing loaded item, and update_tab_content to supply complete replacement content for a known tab. [Updates](Updates.md) explains the timing and scope of each operation.
