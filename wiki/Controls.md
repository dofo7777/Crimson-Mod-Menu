# Control Reference

CrimsonControlType defines 24 controls. Each row below gives the numeric identifier, value representation, and primary constraints. All names retain their exact API spelling.

## Control catalog

| Identifier | Value | Setting representation | Purpose and main constraints |
| --- | --- | --- | --- |
| CRIMSON_CONTROL_TOGGLE | 0 | BOOL | Enable or disable a feature |
| CRIMSON_CONTROL_SLIDER | 1 | INT or FLOAT | Adjust within min_value and max_value using step and is_integer |
| CRIMSON_CONTROL_DROPDOWN | 2 | INT | Select an option using its index, starting at zero |
| CRIMSON_CONTROL_KEYBIND | 3 | STRING | Capture a keyboard combination, subject to its binding filter |
| CRIMSON_CONTROL_BUTTON | 4 | NONE | Perform an action using button_text and optional confirmation |
| CRIMSON_CONTROL_TEXT | 5 | STRING | Edit one line with max_length and placeholder |
| CRIMSON_CONTROL_COLOR | 6 | COLOR | Select RGBA components |
| CRIMSON_CONTROL_LONG_TEXT | 7 | NONE | Display the description as a multiline explanation |
| CRIMSON_CONTROL_ENUM_BUTTON | 8 | INT | Select an option and expose the associated action behavior |
| CRIMSON_CONTROL_NUMBER | 9 | INT or FLOAT | Edit or step a number within its constraints |
| CRIMSON_CONTROL_MULTILINE_TEXT | 10 | STRING | Edit multiple lines with max_length and placeholder |
| CRIMSON_CONTROL_DATE | 11 | STRING | Enter a date in YYYY-MM-DD form |
| CRIMSON_CONTROL_TIME | 12 | STRING | Enter a time in HH:MM:SS form |
| CRIMSON_CONTROL_GAMEPAD_BIND | 13 | STRING | Capture a controller button or combination |
| CRIMSON_CONTROL_CUSTOM_ROW | 14 | NONE | Draw an interactive row with custom_height |
| CRIMSON_CONTROL_EMPTY_ROW | 15 | NONE | Provide an activation row or visual spacing |
| CRIMSON_CONTROL_REORDER_ITEM | 16 | BOOL | Enable an item and expose order_index within order_total |
| CRIMSON_CONTROL_MULTI_SELECT | 17 | INT | Store selected option bits |
| CRIMSON_CONTROL_RANGE_SLIDER | 18 | STRING | Store a lower and upper endpoint as low,high |
| CRIMSON_CONTROL_PROGRESS_BAR | 19 | FLOAT | Display progress within min_value and max_value |
| CRIMSON_CONTROL_STATUS_BADGE | 20 | STRING | Display a status label with a semantic tone |
| CRIMSON_CONTROL_TABLE | 21 | NONE | Display column headers and rows of text |
| CRIMSON_CONTROL_FILE_PATH | 22 | STRING | Choose an existing file, a folder, or a save destination |
| CRIMSON_CONTROL_FONT | 23 | STRING | Choose Auto, Game when enabled, or a system font family |

Mark progress bars, status badges, tables, and descriptive rows read_only when defining informational content. Update their display through update_item or update_tab_content.

## Numeric constraints

| Field | Meaning |
| --- | --- |
| min_value | Inclusive lower numeric bound |
| max_value | Inclusive upper numeric bound |
| step | Positive increment; a default of 1 is used for an unusable step |
| is_integer | 1 uses INT values, 0 uses FLOAT values for sliders and number controls |
| value_format | Display format, such as %d, %.2f, %.1g, or %d%% |

Use finite values and a sensible range. Numeric format strings accept one matching numeric conversion, optionally with a single precision digit. A literal percent sign is written as %%. The default display uses %d for integers and %.2f for floating point values.

For example, an opacity slider can use FLOAT values from 0 to 1 with step 0.05 and value_format %.2f. A count control can use INT values from 1 to 20 with step 1.

## Options and multiple selection

options is an array of localized string pointers, and option_count gives its length. Provide up to 256 entries. Dropdown and enum values are integer indexes starting at zero.

For MULTI_SELECT, option index i corresponds to bit i. A value of 5 selects the first and third options. Keep groups within the 32 available bits and use the same option ordering when interpreting saved values.

For RANGE_SLIDER, a value such as 0.25,0.75 represents the two endpoints. Use ordered endpoints within min_value and max_value. step and is_integer describe their adjustment behavior.

## Text constraints

max_length limits stored text, and placeholder supplies an empty field hint. The current settings path enforces this limit in UTF 8 bytes. Plan capacity for international text, whose characters may occupy several bytes.

The default capacity is 64 for ordinary string controls, 1024 for MULTILINE_TEXT, and 4094 for FILE_PATH. The settings capacity ceiling is 4094. Explicit helper defaults can differ, so set the intended capacity when constructing a descriptor.

DATE and TIME use the formats shown in the catalog. Validate any domain specific calendar or scheduling requirements in the mod before applying the value.

## Buttons and confirmation

button_text supplies the action label for BUTTON and ENUM_BUTTON. A BUTTON can also supply confirm_title, confirm_message, confirm_yes_text, and confirm_no_text.

A populated confirm_message enables confirmation before the action. An empty confirm_title uses the item's title. Empty confirmation labels use localized host labels.

Represent each action as its own settings row. A separate BUTTON row is suitable for operations such as applying a selected preset or exporting the current configuration.

## Custom rows and ordering

custom_height is measured in virtual 1080p units. The default is 64, and positive requests are constrained to 24 through 600. The host supplies the row width and drawing region. See [Pages](Pages.md) for rendering and input.

REORDER_ITEM uses a Boolean enabled value and separate order_index and order_total constraints. order_index starts at zero. The general setting callback carries CrimsonSettingValue, so keep any richer ordering model in your own state when the mod needs explicit order persistence.

## Status and progress

| CrimsonStatusTone | Value | Intended meaning |
| --- | --- | --- |
| CRIMSON_STATUS_NEUTRAL | 0 | General information |
| CRIMSON_STATUS_OK | 1 | Ready or successful |
| CRIMSON_STATUS_WARNING | 2 | Attention or degraded operation |
| CRIMSON_STATUS_ERROR | 3 | Failed operation |

status_tone sets the semantic appearance. overlay_text can replace the displayed text. A progress bar defaults to a percentage when overlay_text is empty. A badge uses current_value.str_val as its fallback text.

## Tables

table_headers contains column labels. table_column_count supports up to 8 columns (CRIMSON_TABLE_MAX_COLUMNS). table_row_count supports up to 16,384 data rows (CRIMSON_TABLE_MAX_ROWS). table_cells contains the cell text in row order, with table_row_count multiplied by table_column_count entries. A positive row count requires a positive column count and a valid cell array. Tables beyond either limit are rejected without truncation.

A table is one setting item regardless of its number of data rows or cells. Tables with more than 512 rows can stay together in one control. The independent tab item limit is described in [Settings](Settings.md).

The table displays its column headers and data, with no separate title above it. The item title remains available for search and setting identification. Supply null table_headers to omit the header row. All columns have equal width. Cell text wraps to fit the column, honors explicit newlines, and breaks long words when necessary. Each row grows to fit its tallest cell. Column labels use the same wrapping behavior.

The complete table scrolls within the settings page. Mouse scrolling and keyboard or controller navigation can move through a table taller than the visible area. Keep the arrays and UTF 8 strings alive until the host finishes consuming the query or update. Publish a complete replacement through update_item or update_tab_content when the data changes.

For a table with two columns and three rows, supply six cells in this order: row 1 column 1, row 1 column 2, row 2 column 1, row 2 column 2, row 3 column 1, row 3 column 2.

## Table cell text colors

CrimsonModMenu_SetTableCellStyles is an optional export available separately from the v1 function table. Resolve it as CrimsonModMenuSetTableCellStylesFn. It lets a mod color individual data cells, such as the status column of a diagnostics table, while retaining wrapping and the standard text shadow.

| Parameter | Meaning |
| --- | --- |
| mod_id | Registered mod identity |
| tab_key | Exact tab key |
| item_key | Table item key |
| styles | Array of CrimsonTableCellStyle entries, copied before the call returns |
| count | Number of entries, up to CRIMSON_TABLE_MAX_ROWS multiplied by CRIMSON_TABLE_MAX_COLUMNS; zero clears the styles |

Each entry contains a zero based row, zero based column, and text_color in RGBA bytes. Row numbers address data rows, excluding column headers. An alpha value of zero uses the normal theme text color. The last entry for a repeated coordinate wins. Coordinates must fit the public table limits; entries outside the current table dimensions have no effect.

Call after registration, including before a tab is loaded. A return value of 1 means the complete style list was accepted; 0 means an invalid argument or an unknown mod. Each successful call replaces the previous list for that table. Styles survive content refreshes and are removed on unregister. After changing row order, replace the style list to match the new order. The host owns its copy, so the caller can release the input array after return. Keep the host loaded during calls and stop updates before unregistering.

## File selection

For leading row icons, wide buttons, descriptions beneath titles, and actions in the bottom keyguide bar, see [Actions and layout](Actions-and-Layout.md).

| Field | Meaning |
| --- | --- |
| file_dialog_mode | CrimsonFileDialogMode value |
| confirm_overwrite | 0 or 1 requests overwrite confirmation in save mode; 2 bypasses that prompt |
| file_filter | Semicolon separated extensions, such as .ini;.json; an empty string shows all files |
| initial_directory | Optional initial folder encoded as UTF 8 |
| file_reserved | Two bytes initialized to zero |

| Mode | Value | Result |
| --- | --- | --- |
| CRIMSON_FILE_OPEN | 0 | Existing file path |
| CRIMSON_FILE_SELECT_FOLDER | 1 | Selected folder path |
| CRIMSON_FILE_SAVE | 2 | Intended save destination |

The result is a selected path. The mod owns file reading, writing, and error reporting. Allocate sufficient max_length for complete paths.

## Font selection

FONT returns Auto, Game, or a system family name. Include the exact option Game in constraints.options to offer game fonts. Populate option_count accordingly. [Fonts](Fonts.md) describes how to apply each selection.
