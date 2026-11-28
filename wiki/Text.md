# Text Drawing and Editors

Use draw_text_utf8 or draw_text_wide for labels and informational text. Use a text editor for selectable, editable content within a custom menu page or row.

## Text drawing

Both draw functions return an integer result and accept the same layout parameters. A positive result indicates a successful drawing request. The text parameter is const char* encoded as UTF 8 for draw_text_utf8, and const wchar_t* for draw_text_wide.

| Parameter | Meaning |
| --- | --- |
| d2d1_render_target | Current target supplied by a host render callback |
| text_utf8 or text_wide | Text to draw |
| x, y | Top left of the text region |
| width, height | Positive size of the region |
| params | Optional CrimsonDrawTextParams pointer |

| CrimsonDrawTextParams field | Meaning |
| --- | --- |
| font_size | Requested size; values at or below zero use 18 |
| color | Optional CrimsonColorRGBA pointer; null uses white |
| shadowed | 1 enables a shadow, 0 disables it |
| text_alignment | 0 leading, 1 centered, 2 trailing |
| paragraph_alignment | 0 top, 1 centered, 2 bottom |
| custom_font_family | Optional wide family name; null follows the game font |

Use [Fonts](Fonts.md) when applying a font picker choice or working directly with game font collections.

## Editor operations

All editor operations belong on the host render callback thread. Interactive focus is available within custom pages and rows.

| Function | Parameters | Result |
| --- | --- | --- |
| create_text_editor | initial_utf8, max_bytes, multiline | CrimsonTextEditorHandle, with 0 indicating failure |
| destroy_text_editor | editor | Releases the handle |
| default_text_editor_style | style | Fills a CrimsonTextEditorStyle descriptor |
| draw_text_editor | editor, d2d1_render_target, x, y, width, height, style | Bitmask of CrimsonTextEditorResult |
| get_text_editor_text | editor, buffer, capacity | Required UTF 8 byte count including the terminator, or 0 for an invalid handle |
| set_text_editor_text | editor, text_utf8 | 1 when the text is accepted, otherwise 0 |
| focus_text_editor | editor | 1 when focus is requested for a valid handle, otherwise 0 |

max_bytes must be positive and limits the text payload. A null initial_utf8 starts with empty text. multiline equal to zero selects a single line editor; a positive value permits line breaks.

draw_text_editor requires a valid handle, target, and positive dimensions. Pass null style to use the editor's current default styling. Call focus_text_editor before drawing when the page should start in editing mode.

## Read text safely

First call get_text_editor_text with a null buffer and capacity zero. Allocate the returned size, then call again with that buffer and capacity. The returned size includes the terminating zero byte. A buffer with sufficient capacity receives the complete text and terminator. A smaller buffer remains unchanged while the required size is returned.

set_text_editor_text replaces text within the editor's byte budget and resets edit history and scroll state. Use it to load a different document or explicitly restore a value.

## Edit results

| Flag | Value | Meaning |
| --- | --- | --- |
| CRIMSON_EDITOR_CHANGED | 1 | Text changed |
| CRIMSON_EDITOR_COMMITTED | 2 | The user confirmed the edit |
| CRIMSON_EDITOR_CANCELLED | 4 | The edit was cancelled and the focus entry value restored |
| CRIMSON_EDITOR_FOCUSED | 8 | The editor currently has focus |

Treat the result as a bitmask. A draw can report both CHANGED and FOCUSED, for example. Read text on COMMITTED when the mod applies values after confirmation, or on CHANGED when it offers a live preview.

## CrimsonTextEditorStyle

Initialize the style with default_text_editor_style, then override the fields you need.

| Field | Default | Purpose |
| --- | --- | --- |
| font_family | Null | Follow the current game language font; a family name selects that font |
| font_size | 24 | Text size |
| padding | 12 | Inner spacing |
| border_width | 1 | Border thickness |
| text_color | RGBA 200, 200, 200, 255 | Text |
| background_color | RGBA 53, 53, 53, 255 | Field background |
| border_color | RGBA 83, 83, 83, 255 | Field border |
| selection_color | RGBA 241, 148, 8, 89 | Selection highlight |
| caret_color | RGBA 241, 148, 8, 255 | Text cursor |

An alpha value of zero makes the relevant background or border transparent for custom surrounding artwork.

## Editing features

Editors support selection, clipboard operations, undo, redo, word navigation, line navigation, mouse selection, and scrolling. Single line confirmation uses Enter or Tab; multiline confirmation uses Ctrl+Enter. Multiline input normalizes line endings, and single line pasted line breaks become spaces.

The host supplies input method composition and candidate handling. The virtual keyboard reduces the available page region automatically, so derive the editor rectangle from the current context each frame.

Create the editor in page entry or another appropriate render callback, draw it while active, and destroy it during render thread cleanup. See [Examples](Examples.md) for a complete page lifecycle.
