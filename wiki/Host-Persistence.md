# Host persistence

Host persistence lets the menu store a mod's settings for it. Without it, a mod implements on_save_config, merges the snapshot of loaded tabs into its complete configuration, writes a file, and handles errors itself, as [Settings](Settings.md#saving) describes. With host persistence enabled, the host does all of that and the mod reads its values back with one call at startup.

These optional exports extend API version 1 without changing its function table or registration ABI. Declarations are in crimson_mod_menu_persistence_api.h. Resolve them by name with GetProcAddress and keep your own saving when they are unavailable on an older host.

## When to use it

Use it when your settings are ordinary menu values and you have no other reason to own the file format. Keep your own on_save_config when the values must live in an existing configuration file, be shared with external tools, or be validated together before they are written. Both can run together: the host saves first, then calls on_save_config if you registered one.

Tabs managed by the mod (CrimsonModMenu_SetTabManaged) are never stored by the host, just as they are excluded from the save snapshot.

## Enabling

| Export | Return | Parameters |
| --- | --- | --- |
| CrimsonModMenu_EnableHostPersistence | int | const char* mod_id, uint32_t flags |
| CrimsonModMenu_GetStoredValue | int | const char* mod_id, const char* tab_key, const char* item_key, CrimsonSettingValue* out_value, char* text_buffer, uint32_t text_capacity, uint32_t* out_text_bytes |

Function types are CrimsonModMenuEnableHostPersistenceFn and CrimsonModMenuGetStoredValueFn.

Call CrimsonModMenu_EnableHostPersistence once during initialization, preferably before register_mod. Pass CRIMSON_HOST_PERSISTENCE_DEFAULT (0) as flags; other values are reserved and rejected. It returns 1 when enabled and 0 for an invalid mod_id or unknown flags. The call reads the stored file on the calling thread, so later tab loads only use memory. Enabling lasts until the host unloads and survives unregistering and registering again. Both exports can be called from any thread.

## What is stored where

Values are written to `CrimsonModMenu.mods\<mod_id>.ini` in the folder that holds the menu's ASI. The folder is created on the first save. A mod_id equal to a Windows device name such as CON or COM1 is stored as `_CON.ini`. File names on Windows ignore case, so two mods whose IDs differ only by case share a file; keep IDs distinct.

Every tab is one [tab_key] section and every setting is one item_key=value line. The same items as in the save snapshot are stored: writable settings with persistent values. Buttons, empty rows, descriptive text, custom rows, and read only items are skipped. Tab and item keys must follow the key rules from [Settings](Settings.md#tabs-and-sections) (no = [ ] ; # or line breaks, no leading or trailing space); other keys are skipped and logged.

Values carry their type:

| Prefix | Type | Example |
| --- | --- | --- |
| b: | CRIMSON_VALUE_BOOL | enabled=b:1 |
| i: | CRIMSON_VALUE_INT | count=i:-3 |
| f: | CRIMSON_VALUE_FLOAT, shortest form that reads back exactly | scale=f:1.25 |
| s: | CRIMSON_VALUE_STRING, UTF 8 | `name=s:Line one\nLine two` |
| c: | CRIMSON_VALUE_COLOR as RRGGBBAA hexadecimal | tint=c:FF8000FF |

Strings escape a backslash as `\\`, line breaks as `\n` and `\r`, a tab as `\t`, and other control characters, a trailing space and bytes that are not valid UTF 8 as `\xHH`. Equals signs, semicolons and Unicode text are written as they are.

The file is replaced atomically: the host writes a temporary file, flushes it and moves it over the old one. A missing file is treated as empty. A file that exists but cannot be read (locked, larger than 16 MB, or not valid UTF 8, for example after editing it in another encoding) is never overwritten: saving fails, the mod keeps its unsaved state, and an error is logged. Fix or delete the file and save again.

## Saving

On every save the host reads the file again and merges the snapshot into it. Sections of tabs that were not loaded this session, keys the mod no longer shows, and comments are kept. The file is then written, and on_save_config is called if the mod registered one; on_save_config may be null. The save counts as successful only when both succeed. A failure keeps the unsaved state, so the next manual save, save before leaving, or AutoSave tries again. The [restart notice](Settings.md#settings-that-require-a-restart) follows the same rule. Saving runs synchronously on the thread that saves, as on_save_config does.

## Loading and the startup read pattern

Mods need their settings when the game starts, not when the player opens the menu. Read them with CrimsonModMenu_GetStoredValue during initialization. It works before register_mod and before the menu ever opens, whether or not persistence has been enabled yet.

The function returns CRIMSON_STORED_VALUE_FOUND (1) when a value is stored, CRIMSON_STORED_VALUE_MISSING (0) when nothing is stored, the file is missing or unreadable, or an argument is invalid, and CRIMSON_STORED_VALUE_BUFFER_TOO_SMALL (-1) when a string does not fit. For strings the text is copied into text_buffer and out_value->str_val points at it. out_text_bytes may be null; for strings it receives the required size including the terminating zero, so a short buffer can be enlarged and the call repeated. The host does not know your controls at this point, so check the type and range of every value before using it, and fall back to your default otherwise.

```cpp
crimson::Client client;
client.Connect();
crimson::Mod mod(client, "my_mod");
mod.EnableHostPersistence();
CrimsonSettingValue value{};
std::string text;
if (mod.GetStoredValue("General", "Strength", value, text) && value.type == CRIMSON_VALUE_INT &&
    value.int_val >= 0 && value.int_val <= 10) g_config.strength = value.int_val;
if (mod.GetStoredValue("General", "Greeting", value, text)) g_config.greeting = text;
mod.Register(registration);
```

crimson::EnableHostPersistence and crimson::GetStoredValue are the same helpers as free functions taking mod_id. They return false on an older host without the exports.

When the menu loads a tab, the host replaces each item's current_value with the stored value if that value is valid for the item: same type, inside the control's range, an existing option, the text length and line rules, and an allowed binding. Invalid stored values are ignored and the value from your query stays. For every item whose stored value differs from the value you supplied, the host calls on_setting_changed once, so your runtime state matches the menu. A mod that served its values from the startup read receives no such calls. This happens once per tab and session; refreshes, content updates and language changes keep unsaved edits instead of reapplying the file.

## Reset and discard

Restoring defaults works as before and the next save stores the defaults. When reset_defaults resets tabs that were not loaded yet, the host does not apply their stored values afterwards and removes their sections on the next save, so they come back with the defaults your mod restored. Discarding changes reloads the tabs and applies the stored values again, notifying the mod where they differ from its values.

## Compatibility

Older hosts lack both exports; resolve them by name and keep a fallback such as your own on_save_config. Hosts with the exports but a mod that never enables persistence behave exactly as before, including the requirement for an on_save_config to save at all.
