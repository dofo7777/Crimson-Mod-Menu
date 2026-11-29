# Registration and Callbacks

register_mod accepts a CrimsonModRegistration descriptor and returns 1 when accepted, otherwise 0. unregister_mod accepts mod_id and returns 1 when a registered mod is removed, otherwise 0.

## Identity

| Field | Type | Meaning |
| --- | --- | --- |
| abi_version | uint32_t | Set to CRIMSON_MOD_SETTINGS_ABI_VERSION, equal to 1 |
| struct_size | uint32_t | Set to sizeof(CrimsonModRegistration) |
| mod_id | const char* | Stable, unique identity using 1 to 80 ASCII letters, digits, underscores, or hyphens |
| fallback_name | const char* | Display name used before localized metadata is available; a null pointer uses mod_id |
| mod_version | const char* | The participating mod's version string |
| mod_author | const char* | Author or team display name |
| has_homepage | uint8_t | Set to 1 to show the optional homepage tab; 0 keeps only the mod's own tabs |
| reserved | Three bytes | Initialize to zero |
| user_data | void* | Mod owned state passed to the registration callbacks |

Use mod_id as a persistent identifier across language and product updates. A second registration with the same mod_id replaces the registration. Independent item handlers are retained during replacement; initialize the new descriptor with every registration callback the mod requires.

## Query callbacks

Query callbacks receive the active lang_code and user_data. They return a positive integer on success and 0 when content is unavailable. get_tab_content also receives tab_key.

| Registration member | Callback type | Output |
| --- | --- | --- |
| get_mod_info | CrimsonModGetInfoFn | CrimsonModInfo through out_info |
| get_tabs | CrimsonModGetTabsFn | CrimsonModTabList through out_tabs |
| get_tab_content | CrimsonModGetTabContentFn | CrimsonModTabContent through out_content |
| get_homepage | CrimsonModGetHomepageFn | CrimsonModHomepage through out_homepage |

The menu requests content on demand and retains its own copies. Keep response strings, arrays, and nested descriptors in stable storage through the host's consumption of the response. Mod owned storage that remains valid until the next query is suitable. Ordinary local variables with automatic lifetime are unsuitable backing storage for returned pointers.

## Metadata and homepage

| Type | Field | Meaning |
| --- | --- | --- |
| CrimsonModInfo | mod_name | Localized name shown in the mod list |
| CrimsonModInfo | mod_description | Localized introduction |
| CrimsonModHomepage | title | Homepage title |
| CrimsonModHomepage | summary | Main introduction text |
| CrimsonModHomepage | author | Optional author display |
| CrimsonModHomepage | version | Optional version display |
| CrimsonModHomepage | url | Full HTTP or HTTPS address with a host; null or empty keeps the homepage within the menu |

Provide get_homepage and a valid url to show the localized Mod Page action, which opens the player's default browser. Set has_homepage to 1 to also display the built in introduction tab, or leave it at 0 to keep the mod's own tab layout. Hosts that require has_homepage to be 1 show external links only with the introduction tab.

## Event callbacks

All callbacks in this table return void except on_custom_row_input, whose result indicates whether the event was consumed.

| Member | Callback type | Arguments before user_data | Purpose |
| --- | --- | --- | --- |
| on_setting_changed | CrimsonModOnSettingChangedFn | tab_key, item_key, new_value | Apply a changed value to mod state |
| on_item_activated | CrimsonModOnItemActivatedFn | tab_key, item_key | Handle row activation |
| on_button_clicked | CrimsonModOnButtonClickedFn | tab_key, item_key | Perform a button action |
| reset_defaults | CrimsonModResetDefaultsFn | tab_key | Restore one tab, or all tabs when tab_key is null |
| on_save_config | CrimsonModSaveConfigFn | entries, entry_count | Persist the supplied settings snapshot |
| on_custom_row_enter | CrimsonModCustomRowEnterFn | tab_key, item_key | Enter an interactive custom row |
| on_custom_row_exit | CrimsonModCustomRowExitFn | tab_key, item_key | Leave an interactive custom row |
| on_custom_row_render | CrimsonModCustomRowRenderFn | tab_key, item_key, ctx | Draw within the supplied row region |
| on_custom_row_input | CrimsonModCustomRowInputFn | tab_key, item_key, ev | Consume input with a nonzero result, or return 0 for host handling |

Registration callbacks are optional according to the features a mod supplies. A settings integration typically supplies get_tabs, get_tab_content, on_setting_changed, and on_save_config. A custom page integration can register identity and page callbacks independently of ordinary settings content.

## Independent item handlers

set_item_callbacks accepts mod_id, item_key, and a CrimsonItemCallbacks pointer. It returns 1 for an accepted update and 0 when the request cannot be applied.

| CrimsonItemCallbacks field | Meaning |
| --- | --- |
| on_button | CrimsonModButtonCallbackFn receiving mod_id, item_key, and button_user_data |
| button_user_data | State owned by the button handler |
| on_activated | CrimsonModItemActivatedFn receiving mod_id, tab_key, item_key, and activated_user_data |
| activated_user_data | State owned by the activation handler |

Each call replaces the pair of independent handlers. A null descriptor clears the pair. These handlers are associated with item_key throughout the mod, so use distinct item keys across tabs when assigning independent behavior.

Independent handlers supplement registration callbacks. Button handling calls the registration's on_button_clicked before the independent on_button handler. A button can also produce activation and a CRIMSON_VALUE_NONE setting notification. Choose a single action callback for the gameplay effect so one click performs it once.

## Lifetime and threads

Callbacks have a default elapsed time limit of 2000 milliseconds. A timeout disables subsequent callbacks for that mod until the player re-enables it on the [Diagnostics](Diagnostics.md) page (after the slow call has returned) or the game restarts. Active calls still need to return on their own. See [Callback timeouts & fault recovery](Callback-Timeouts.md) for configuration and recovery behavior.

Keep callback functions and their user_data valid throughout registration and while callbacks are active. Treat values delivered to an event callback as borrowed for that call, and copy data needed afterward.

Perform drawing and editor operations in host render callbacks. Registration, refresh requests, and other management operations can originate on workers. Synchronize mod state shared between callbacks and worker tasks.

unregister_mod removes the registration and its overlay, custom page, dialog, and visible item state. Perform feature cleanup while callbacks and render access are available, then unregister and finish active work before releasing the mod.
