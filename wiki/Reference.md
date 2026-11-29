# API Index

The v1 table contains api_version, struct_size, and the following 24 operations. Return values of int generally use 1 for success and 0 for an unsuccessful request. State queries, text sizes, handles, and bitmasks have the specific meanings listed here.

## Function table

| Function | Return | Parameters | Details |
| --- | --- | --- | --- |
| register_mod | int | const CrimsonModRegistration* reg | [Registration](Registration.md) |
| unregister_mod | int | const char* mod_id | [Registration](Registration.md) |
| set_binding_filter | int | const char* mod_id, const char* tab_key, const char* item_key, const CrimsonBindingFilter* filter | [Bindings](Bindings.md) |
| update_item | int | const char* mod_id, const char* tab_key, const char* item_key, const CrimsonModSettingItem* new_item | [Updates](Updates.md) |
| create_text_editor | CrimsonTextEditorHandle | const char* initial_utf8, uint32_t max_bytes, int multiline | [Text](Text.md) |
| destroy_text_editor | void | CrimsonTextEditorHandle editor | [Text](Text.md) |
| default_text_editor_style | void | CrimsonTextEditorStyle* style | [Text](Text.md) |
| draw_text_editor | uint32_t flags | CrimsonTextEditorHandle editor, void* d2d1_render_target, float x, float y, float width, float height, const CrimsonTextEditorStyle* style | [Text](Text.md) |
| get_text_editor_text | uint32_t required bytes | CrimsonTextEditorHandle editor, char* buffer, uint32_t capacity | [Text](Text.md) |
| set_text_editor_text | int | CrimsonTextEditorHandle editor, const char* text_utf8 | [Text](Text.md) |
| focus_text_editor | int | CrimsonTextEditorHandle editor | [Text](Text.md) |
| update_tab_content | int | const char* mod_id, const char* tab_key, const CrimsonModTabContent* new_content | [Updates](Updates.md) |
| set_section_visible | int | const char* mod_id, const char* tab_key, const char* section_key, int visible | [Updates](Updates.md) |
| open_custom_page | int | const char* mod_id, const char* page_id, const CrimsonModCustomPageCallbacks* callbacks, void* user_data | [Pages](Pages.md) |
| close_custom_page | int | const char* mod_id | [Pages](Pages.md) |
| get_visible_items | int | const char* mod_id, CrimsonVisibleItemInfo* out_items, uint32_t max_count, uint32_t* out_total_count | [Pages](Pages.md) |
| is_menu_open | int state | None | 1 means open, 0 means closed |
| draw_text_utf8 | int | void* d2d1_render_target, const char* text_utf8, float x, float y, float width, float height, const CrimsonDrawTextParams* params | [Text](Text.md) |
| draw_text_wide | int | void* d2d1_render_target, const wchar_t* text_wide, float x, float y, float width, float height, const CrimsonDrawTextParams* params | [Text](Text.md) |
| refresh | int | const char* mod_id, const char* tab_key, CrimsonRefreshScope scope | [Updates](Updates.md) |
| set_item_callbacks | int | const char* mod_id, const char* item_key, const CrimsonItemCallbacks* callbacks | [Registration](Registration.md) |
| set_overlay_layer | int | const char* mod_id, const char* layer_id, const CrimsonOverlayLayer* layer | [Overlays](Overlays.md) |
| show_dialog | CrimsonDialogHandle | const char* mod_id, const CrimsonDialogOptions* options | [Dialogs](Dialogs.md) |
| close_dialog | int | const char* mod_id, CrimsonDialogHandle dialog | [Dialogs](Dialogs.md) |

## Exported entry points

| Export | Return | Parameters | Purpose |
| --- | --- | --- | --- |
| CrimsonModMenu_GetApi | int | uint32_t api_version, void* out_api, uint32_t out_size | Negotiate an exact API table |
| CrimsonModMenu_GetHotkeyApi | int | uint32_t api_version, void* out_api, uint32_t out_size | Negotiate the optional [hotkey listener](Hotkeys.md) table |
| CrimsonModMenu_GetAudioApi | int | uint32_t api_version, void* out_api, uint32_t out_size | Negotiate the optional [audio](Audio.md) table |
| CrimsonModMenu_Shutdown | void | None | Stop the host through its lifecycle entry point |
| CrimsonModMenu_CopyGameFont | int | wchar_t* family, uint32_t family_capacity, void** collection | Acquire the current game font with an owned collection reference |
| CrimsonModMenu_GameFontRevision | uint64_t | None | Observe game font state changes |
| CrimsonModMenu_OverlayState | int state | const char* mod_id, const char* layer_id | Query an absent, disabled, or enabled layer |
| CrimsonModMenu_EnableHostPersistence | int | const char* mod_id, uint32_t flags | Let the host store the mod's settings ([Host persistence](Host-Persistence.md)) |
| CrimsonModMenu_GetStoredValue | int result | const char* mod_id, const char* tab_key, const char* item_key, CrimsonSettingValue* out_value, char* text_buffer, uint32_t text_capacity, uint32_t* out_text_bytes | Read a value stored by the host, also before the menu opens ([Host persistence](Host-Persistence.md)) |

Use the negotiated table for normal mod operations. Use unregister_mod for a single mod's cleanup. Check the font exports separately when using the optional font extension.

## Author implementation guide

[Examples](Examples.md) provides working API usage patterns. [Safety](Safety.md) describes concrete lifetime, thread, ABI, and persistence hazards. [Quickstart](Quickstart.md) gives the shortest integration sequence.
