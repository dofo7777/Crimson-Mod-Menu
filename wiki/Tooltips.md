# Tooltips

Mods can attach a short hint to an ordinary setting row. The menu shows it in a small panel after the player rests the pointer on the row, or after keyboard or gamepad focus rests on it. The optional export extends API version 1 without changing its function table or registration ABI. An older host without the export shows the row without a tooltip.

## Tooltips and descriptions

The right side details panel already shows the selected row's full description, and hovering a row selects it. A tooltip is an additional short hint for the row itself, such as a unit, a side effect, a requirement or a shortcut. It does not repeat the description and does not replace it. Keep tooltips to one or two short sentences and leave longer explanations in the description.

## Setting a tooltip

CrimsonModMenu_SetItemTooltip accepts mod_id, tab_key, item_key and utf8_text. Resolve it as CrimsonModMenuSetItemTooltipFn after registering the mod. The host copies the text before returning, so the mod can release its buffer afterwards.

| Parameter or result | Meaning |
| --- | --- |
| mod_id, tab_key, item_key | Identity of the row; the item does not have to be loaded yet |
| utf8_text | Null terminated UTF 8 text of at most CRIMSON_ITEM_TOOLTIP_MAX_BYTES (1,024) bytes; null or an empty string clears the tooltip |
| 1 | The tooltip was set, replaced or cleared; clearing a row without a tooltip also returns 1 |
| 0 | Invalid identifiers, an unregistered mod, text that is too long or not valid UTF 8, or the per mod limit |

A rejected call keeps the previous tooltip. Each mod can retain up to CRIMSON_ITEM_TOOLTIP_MAX_COUNT (4,096) tooltip identities. Clear the keys of removed entries when replacing a dynamic list. Setting the same text again leaves the current presentation unchanged. The function is safe to call from any thread, including from the mod's content callbacks.

## Languages

Tooltips are keyed by the row identity, not by language. They survive content refreshes and language changes, and are removed when the mod unregisters or replaces its registration. Because the host keeps the last text, publish the tooltip again whenever the language changes.

The simplest way is to set the tooltips inside get_tab_content for the lang_code it receives. The host applies the tooltip map after that callback returns, so the newly loaded rows already show the text for the new language. A mod that loads its pages differently can follow CrimsonModMenu_CopyActiveLanguage from [Localization](Localization.md) and republish after a change.

## Display

| Input | Behavior |
| --- | --- |
| Mouse | The pointer rests on the row for 500 ms; the panel appears below and to the right of the cursor and stays in place while the pointer moves within the row |
| Keyboard or gamepad | Focus rests on the row for 500 ms; the panel appears below the row's title, or above the row when there is no space below |

The panel fades in over 150 ms. Text wraps at 420 design pixels and the panel shrinks to the longest line. The panel uses the menu's description font, the modal backdrop color and the details area's gold rule, and scales with the menu. It always stays inside the visible screen area, including the extra margins on ultrawide and narrow screens.

Scrolling, a click, a wheel step, any key or button press, a focus change, opening a dialog, search, a file picker or the multiline editor, text editing, key recording, dragging a slider or the scrollbar, custom pages and closing the menu hide the panel immediately. The delay starts again after the input ends. Section headings and the generated child rows of colors and multi selection groups never show the parent's tooltip.

## Example

```cpp
static CrimsonModMenuSetItemTooltipFn g_setTooltip = nullptr;

void ResolveTooltipExport(HMODULE host) {
    g_setTooltip = reinterpret_cast<CrimsonModMenuSetItemTooltipFn>(
        GetProcAddress(host, "CrimsonModMenu_SetItemTooltip"));
}

int GetTabContent(const char* tab, const char* lang, CrimsonModTabContent* out, void* user) {
    const bool german = std::strcmp(lang, "ger") == 0;
    if (g_setTooltip) {
        g_setTooltip("example.mod", tab, "fast_travel",
            german ? "Gilt erst nach dem Laden eines Spielstands." : "Takes effect after loading a save.");
    }
    // Fill out with the localized sections as usual.
    return FillSections(tab, lang, out, user);
}
```

Keep the host module loaded while calling the export, and stop calling it before unregistering the mod.
