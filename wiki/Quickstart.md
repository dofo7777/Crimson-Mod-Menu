# API Quickstart

The API uses a C compatible function table. A mod can call this table directly or use the [C++ client](Cpp.md). Both approaches use API version 1 and the same registered mod state.

## 1. Connect to the host

Wait until CrimsonModMenu.asi is loaded, then resolve CrimsonModMenu_GetApi. Perform this work during normal mod initialization after the module loader has completed its callbacks.

| Argument | Value |
| --- | --- |
| api_version | CRIMSON_MOD_MENU_API_VERSION_1, equal to 1 |
| out_api | Writable storage for CrimsonModMenuApiV1 |
| out_size | sizeof(CrimsonModMenuApiV1) |

A result of 1 supplies the function table. Check that api_version is 1 and struct_size matches sizeof(CrimsonModMenuApiV1). A result of 0 means the request needs a supported version, a valid output pointer, or sufficient storage. Retry connection after a delayed host load.

Keep the table while the host remains loaded. Acquire a fresh table after the host reloads.

## 2. Register your mod

Initialize CrimsonModRegistration with zero values, then populate the identity, size, and callbacks.

| Field | Example value or role |
| --- | --- |
| abi_version | CRIMSON_MOD_SETTINGS_ABI_VERSION, equal to 1 |
| struct_size | sizeof(CrimsonModRegistration) |
| mod_id | example_mod |
| fallback_name | Example Mod |
| mod_version | 1.0.0 |
| mod_author | Your display name |
| user_data | Your persistent mod state |
| get_tabs | Supplies the settings tabs |
| get_tab_content | Supplies each tab's sections and settings |
| on_setting_changed | Applies values to the mod's working state |
| on_save_config | Persists the mod's configuration |

Call register_mod with the registration descriptor. A result of 1 means the host accepted it. [Registration](Registration.md) describes optional metadata and additional callbacks.

## 3. Expose one setting

Have get_tabs return one tab with key General and title General. Have get_tab_content return one section with key Main and the following item.

| Field | Value |
| --- | --- |
| key | OverlayEnabled |
| title | Enable overlay |
| description | Show the overlay during gameplay. |
| control_type | CRIMSON_CONTROL_TOGGLE |
| default_value.type | CRIMSON_VALUE_BOOL |
| default_value.bool_val | 1 |
| current_value.type | CRIMSON_VALUE_BOOL |
| current_value.bool_val | The value currently held in your mod state |

Return a positive result from each successful query callback. Keep the returned arrays and strings in mod owned storage while the host consumes the response. Persistent storage reused on the next query is a suitable approach.

## 4. Apply changes

When the player changes OverlayEnabled, on_setting_changed receives the General tab key, the OverlayEnabled item key, and a CrimsonSettingValue tagged CRIMSON_VALUE_BOOL. Read bool_val and update the working configuration.

Keep get_tab_content aligned with that configuration so a refresh or language change returns the intended values.

## 5. Save

on_save_config receives an array of CrimsonModConfigEntry records. Merge those records into the mod's complete configuration and persist that configuration. The snapshot covers eligible settings in loaded tabs, so the mod's own state supplies values for other tabs.

Copy the callback data into owned storage before handing it to asynchronous work. Keep rendering and input callbacks responsive while saving.

## 6. Verify the experience

Open the menu, select Example Mod, and confirm that the toggle appears. Change it, save, and restart the game. Confirm the mod restores the saved value. Check the same flow with a gamepad and with a different menu language.

## 7. Finish the lifetime cleanly

Close active custom pages and dialogs while their callbacks remain valid. Destroy text editors on the render callback thread. Stop new host calls, unregister the mod, and allow active callbacks to finish before releasing mod state or unloading the mod.
