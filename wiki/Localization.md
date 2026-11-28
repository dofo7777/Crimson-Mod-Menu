# Localization

The host passes lang_code to content query callbacks. Return titles, descriptions, options, homepage text, and button labels for that language while retaining the same keys.

## Language codes

| Code | Language |
| --- | --- |
| Auto | Follow the game's language, then the Windows language as fallback |
| eng | English |
| zho-cn | Simplified Chinese |
| zho-tw | Traditional Chinese |
| kor | Korean |
| jpn | Japanese |
| ger | German |
| fre | French |
| spa-es | Spanish, Spain |
| spa-mx | Spanish, Mexico |
| por-br | Portuguese, Brazil |
| rus | Russian |
| ita | Italian |
| pol | Polish |
| tur | Turkish |
| ara | Arabic |

Auto is a configuration choice. Content queries receive the resolved active language. The host recognizes common aliases such as en and en-US, while the canonical code for English is eng.

## Stable identifiers

Keep mod_id, tab keys, section keys, item keys, page IDs, and layer IDs stable. Translate display fields such as title, description, mod_name, and option labels. Keep option ordering stable across languages so an integer selection retains its meaning.

For example, an item can always use OverlayEnabled as its key while its title changes with lang_code. Persist the key and value, and generate the display text when queried.

## Encoding and storage

Public const char* text fields use UTF 8. Wide drawing and font family fields use wchar_t text. Retain localized strings and arrays in stable storage through the host's response consumption.

Choose an explicit fallback language for translations your mod has yet to provide. English is a suitable default for this workflow.

## Font changes

The default text drawing functions follow the game language font. Mods that retain their own game font formats can check CrimsonModMenu_GameFontRevision and replace their font state after the revision changes.

## Author checks

Test the same setting in more than one language, check long labels and option text, and confirm that saved values keep their meaning. Text capacity should account for UTF 8 byte length. Custom pages should use the current draw region and language rather than assuming a fixed text width.
