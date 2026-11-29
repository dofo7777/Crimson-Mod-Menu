# Radial Quick Menu

The radial quick menu changes mod settings from a wheel without opening the full menu, similar to a weapon wheel. Like the game's item quick slot wheel, the wheel has eight slots drawn with the game's own slot textures, and unused slots stay empty. The mod wheel shows one slice per registered mod. Choosing a mod opens that mod's ring with its quick settings. Changes use the same paths as the full menu, so mods receive the same callbacks and the same saving rules apply.

## Open the wheel

Hold F6 on the keyboard, or hold RB + View on an Xbox style controller, while the full menu is closed and the game window is in the foreground. The wheel opens centered on screen and takes input exactly like the full menu does: the game receives no keyboard, mouse, raw input, or controller input while it is open. When it closes, input returns to the game the same way it does after the full menu closes.

Both triggers can be changed on the Crimson Mod Menu General page under Radial Quick Menu, or through [Configuration](Configuration.md). Disabling the wheel there stops the trigger key from being captured at all.

## Choose a mod

While holding the trigger, point at a slice with the mouse or with either stick. The center shows the highlighted mod's full name, version, and author. Release the trigger on a highlighted slice to open that mod's ring. Releasing with nothing highlighted, for example with the mouse still at the center, closes the wheel. After you return from a mod's ring with Back, the mod wheel stays open until you choose a mod or close it. Clicking a slice, or pressing A, also opens the mod's ring while the trigger is held.

Crimson Mod Menu itself appears first when it has quick settings, as in the full menu. With more than eight mods, the last slice is More and dots below the center show the current page.

## Change settings

The mod ring stays open after you release the trigger. Each slice shows the setting's name and current value, and sliders also show a gauge.

| Setting | Primary action | Reverse action |
| --- | --- | --- |
| Switch | Click, A, F, or Enter flips it | None |
| Button | Click, A, F, or Enter runs it | None |
| Option list or enum button | Click, A, F, Enter, wheel up, RB, or Right selects the next option | Right click, wheel down, LB, or Left selects the previous option |
| Slider or number | Click, A, F, Enter, wheel up, RB, or Right steps up | Right click, wheel down, LB, or Left steps down |

Sliders and numbers use the setting's own step and stop at its bounds. Option lists cycle around. When the settings do not fit the eight slots together with Back (and Save, if shown), they are split into pages: the More slice, or LB and RB and the mouse wheel when no adjustable slice is highlighted, change the page, and dots below the center show the current page.

| Action | Keyboard and mouse | Xbox style controller |
| --- | --- | --- |
| Highlight a slice | Move the mouse, or Up and Down | Left or right stick |
| Return to the mod wheel | Back slice, or right click anywhere except an adjustable slice | Back slice or B |
| Close the wheel | Esc, or press the trigger again | B on the mod wheel, or press the trigger again |
| Open the full menu | F5 | LB + View |

The stick keeps the last highlighted slice when it returns to the center, so you can release the stick before pressing A.

## Saving

With AutoSave enabled, each change is saved immediately, exactly like in the full menu. With AutoSave disabled, changes apply during the session and the mod ring shows a Save slice while the mod has unsaved changes. Choose Save to persist them. Settings that require a restart show the usual Restart Required notice after saving.

## Which settings appear

The wheel lists switches, buttons, option lists, enum buttons, sliders, and number fields from all of a mod's tabs. It skips text, colors, bindings, tables, files, fonts, custom rows, read only and hidden settings, and settings in hidden sections. Buttons that ask for confirmation in the full menu are not shown in the wheel; use the full menu to run them through their confirmation prompt. A mod with no quick settings shows an empty ring with a Back slice.

The wheel identifies every setting by mod, tab, and item key. If a mod replaces or removes a setting while the wheel is open, the change is rejected instead of being applied to a different setting, and the ring is rebuilt from the mod's current content.

## For mod authors

No registration change is needed: eligible settings appear automatically, loaded through the same tab callbacks as the full menu. Your on_setting_changed, on_button_clicked, on_item_activated, and on_save_config callbacks run exactly as they do for the full menu, on the render thread and under the callback watchdog. A setting changed from the wheel has the same value constraints as one changed from the full menu.

### Hiding and pinning settings

CrimsonModMenu_SetItemRadial accepts mod_id, tab_key, item_key, and a flag mask. Resolve it with GetProcAddress as CrimsonModMenuSetItemRadialFn from crimson_mod_menu_ui_api.h. An older host without this export simply shows every eligible setting, so check for a null pointer and continue without it.

| Flag | Value | Result |
| --- | --- | --- |
| CRIMSON_RADIAL_DEFAULT | 0 | Removes the override |
| CRIMSON_RADIAL_HIDE | 1 | Leaves the setting out of the wheel |
| CRIMSON_RADIAL_PIN | 2 | Places the setting before unpinned settings in the mod's ring |

```c
HMODULE host = GetModuleHandleW(L"CrimsonModMenu.asi");
CrimsonModMenuSetItemRadialFn setRadial = host
    ? (CrimsonModMenuSetItemRadialFn)GetProcAddress(host, "CrimsonModMenu_SetItemRadial") : NULL;
if (setRadial) {
    setRadial("my_mod", "general", "enabled", CRIMSON_RADIAL_PIN);
    setRadial("my_mod", "general", "debug_dump", CRIMSON_RADIAL_HIDE);
}
```

The host copies the identifiers before returning, so the strings only need to stay valid during the call. Call it from any thread after registering the mod, including before the item is first loaded. Flags survive content refreshes and are removed when the mod unregisters. The full menu is not affected. A return value of 1 means the flags were accepted; zero means invalid arguments, unsupported flag bits, or an unregistered mod.
