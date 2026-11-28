# Font Selection and Game Fonts

The font picker communicates a selection to the mod. The mod applies that selection to its own drawing or text formats.

## Picker values

| Value | Meaning |
| --- | --- |
| Auto | Use the mod's automatic font policy |
| Game | Use the game's current language font |
| A system family name | Use that installed family, such as Segoe UI |

Expose CRIMSON_CONTROL_FONT with a STRING value. Add Game to constraints.options and set option_count to include it when the mod supports game fonts. Set max_length appropriately for family names and keep stored names within 255 UTF 8 bytes.

on_setting_changed receives the selected name. Persist the selection as part of the mod's configuration and rebuild the relevant text format when it changes.

## Using the text drawing API

CrimsonDrawTextParams.custom_font_family accepts a wide family name. A null pointer follows the game font. For a system selection, convert the selected UTF 8 family name to wide text and retain it while drawing.

Auto is a mod policy choice. A mod that wants Auto to follow the game can use the same null family setting as Game. Another mod can map Auto to its preferred system font.

## CrimsonModMenu_CopyGameFont

This optional exported operation returns the current game family and an owned DirectWrite collection reference.

| Parameter | Meaning |
| --- | --- |
| family | Writable wchar_t array |
| family_capacity | Array capacity in wchar_t elements, including space for the terminator |
| collection | Address of a void* receiving IDWriteFontCollection* |

A result of 1 means both the family and collection are ready. The collection carries an added reference, and the caller releases it when finished. A result of 0 leaves the collection null. Retry later when fonts are becoming available, or increase the family capacity when needed.

Resolve this export as CrimsonModMenuCopyGameFontFn. Its availability is checked separately from the v1 function table.

## CrimsonModMenu_GameFontRevision

This optional exported operation takes no arguments and returns uint64_t. Resolve it as CrimsonModMenuGameFontRevisionFn.

The revision increases when font loading or active language changes affect the game font state. Store the revision associated with your current font, then acquire a new family and collection after it changes. Keep the existing valid font until replacement succeeds.

## Borrowed and owned collections

font_collection in CrimsonOverlayRenderContext is borrowed for the callback. The collection returned by CrimsonModMenu_CopyGameFont is owned through its added reference. Apply the corresponding lifetime rule when creating DirectWrite formats.

See [Examples](Examples.md) for polling the revision, copying the collection, and releasing it during cleanup.
