# Using the Menu

## Open and navigate

F5 toggles the menu by default. The default controller combination is LB + View. Both shortcuts can be changed in the menu's settings or through [Configuration](Configuration.md).

Crimson Mod Menu stays at the top of the mod list. Matching search results also place it first. The localized Mod Page action opens the selected mod's external page.

The bottom prompts describe the actions available in the current view. Text fields, file dialogs, binding capture, and custom pages give their own actions priority while active.

| Action | Keyboard | Xbox style controller |
| --- | --- | --- |
| Open or close | F5 | LB + View |
| Move between rows | Up and Down | Direction pad or left stick |
| Adjust a value | Left and Right | Left and Right |
| Activate a row | F or Enter | X |
| Return | Esc | B |
| Previous tab | Q, Z, or Page Up | LB |
| Next tab | E, C, or Page Down | RB |
| Apply and save settings | Hold Space | Hold A or Start |
| Restore current page defaults | R | Y |
| Search | V or Ctrl+F | Follow the search prompt |
| Mod Page, when available | H | Left stick click |

Mouse users can select rows, click controls, drag sliders, and scroll lists. The active device determines the navigation prompts. PlayStation icon styling is available in the menu configuration.

## Change settings

Select a mod, choose a tab, and navigate its sections. A collapsible section expands or folds when activated. Hidden settings stay outside the displayed list, while settings marked read_only remain informational.

Controls cover switches, numbers, option lists, text, colors, bindings, files, fonts, and specialized displays. [Controls](Controls.md) describes the complete catalog for mod authors.

## Save and restore

With AutoSave set to false, changes can be applied during the session before the player explicitly saves. Leaving a changed mod can present Save, Discard, and Cancel choices. Save asks the mod to persist its settings. Discard clears the menu's edited view so the mod can provide its values again. Cancel keeps the current view open.

The participating mod determines how live gameplay changes and stored settings relate. For example, a visual change may appear immediately and become persistent after Save. A mod that maintains a working configuration can also return that working state when its settings are requested again.

Restore defaults applies to the current settings page. Save afterward to persist the restored configuration. Enabling AutoSave requests saving as settings change.

Some settings take effect after restarting the game. When a mod marks these settings, saving a changed value displays a Restart Required notice naming the mod. Choose Close to dismiss it, then restart the game to apply the saved changes.

## Search

Use V or Ctrl+F where the search action is available. Enter the setting or mod name you want to locate, then navigate the matching results. The current search prompt offers a clear action to restore the full list.

## Capture a binding

Activate a keyboard or gamepad binding and press the desired input or combination. Keyboard bindings accept the categories permitted by the mod. Gamepad bindings use controller inputs. Esc cancels capture; Delete or Backspace clears the binding.

## Edit text

Activate a text field to begin editing. Standard selection, clipboard, undo, and redo actions are available. Enter confirms a single line field. Ctrl+Enter confirms a multiline field. Esc first resolves the active input method composition, then cancels the edit, then returns from the view as appropriate.

The virtual keyboard supports gamepad entry and installed Windows input methods. ForceVirtualKeyboard can also show it while using the mouse. Within the virtual keyboard, A activates a key, X performs backspace, Y changes letter case, and Start confirms composition followed by the field. LB and RB switch candidate pages or symbol pages according to context.

## Choose files and fonts

A file control opens the appropriate file, folder, or save dialog. File filters and the initial directory come from the mod. Save dialogs can request confirmation before an existing destination is selected for replacement. The mod performs the actual file operation.

A font control offers Auto, system font families, and Game when the mod enables that choice. The mod applies the selected font to its own content.

## Manage overlays

The menu's overlay settings list registered layers. Change their enabled state and order there. A layer can remain visible during gameplay, and the menu appears above mod layers when opened.

## Play the logo puzzle

Crimson Mod Menu's About page turns its logo into a shuffled 3 by 3 puzzle. Click two tiles to exchange them. With a keyboard or controller, select the logo, press F, Enter or X to start, then use the direction keys or direction pad to choose a tile and the same selection button to pick it. Select a second tile to swap the pair. Selecting the same tile again cancels the first selection.

The description shows the move count and instructions in the current menu language. Restoring all nine pieces reveals the complete logo. Use Shuffle in the bottom prompts, R on a keyboard or Y on an Xbox style controller, to begin again. Esc or B stops playing so normal page navigation can resume. F5 still closes the menu. The puzzle keeps its progress while browsing other pages during the current session and does not change mod settings.
