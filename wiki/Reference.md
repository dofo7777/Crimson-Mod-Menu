# API Index

On Windows x64, the current v1 table is 1104 bytes and contains api_version, struct_size, and 137 function slots. The original 200 byte prefix remains supported. [Versions](Versions.md#compatible-table-prefixes) lists the appended members and their size boundaries. Return values of int generally use 1 for success and 0 for an unsuccessful request. State queries, text sizes, handles, and bitmasks have the specific meanings listed here.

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
| draw_text_editor | uint32_t flags | CrimsonTextEditorHandle editor, void* d2d1_render_target, float x, float y, float width, float height, const CrimsonTextEditorStyle* style | Deprecated. Returns zero. [Migration](Overlays.md#compatibility) |
| get_text_editor_text | uint32_t required bytes | CrimsonTextEditorHandle editor, char* buffer, uint32_t capacity | [Text](Text.md) |
| set_text_editor_text | int | CrimsonTextEditorHandle editor, const char* text_utf8 | [Text](Text.md) |
| focus_text_editor | int | CrimsonTextEditorHandle editor | [Text](Text.md) |
| update_tab_content | int | const char* mod_id, const char* tab_key, const CrimsonModTabContent* new_content | [Updates](Updates.md) |
| set_section_visible | int | const char* mod_id, const char* tab_key, const char* section_key, int visible | [Updates](Updates.md) |
| open_custom_page | int | const char* mod_id, const char* page_id, const CrimsonModCustomPageCallbacks* callbacks, void* user_data | [Pages](Pages.md) |
| close_custom_page | int | const char* mod_id | [Pages](Pages.md) |
| get_visible_items | int | const char* mod_id, CrimsonVisibleItemInfo* out_items, uint32_t max_count, uint32_t* out_total_count | [Pages](Pages.md) |
| is_menu_open | int state | None | 1 means open, 0 means closed |
| draw_text_utf8 | int | void* d2d1_render_target, const char* text_utf8, float x, float y, float width, float height, const CrimsonDrawTextParams* params | Deprecated. Returns zero. [Migration](Overlays.md#compatibility) |
| draw_text_wide | int | void* d2d1_render_target, const wchar_t* text_wide, float x, float y, float width, float height, const CrimsonDrawTextParams* params | Deprecated. Returns zero. [Migration](Overlays.md#compatibility) |
| refresh | int | const char* mod_id, const char* tab_key, CrimsonRefreshScope scope | [Updates](Updates.md) |
| set_item_callbacks | int | const char* mod_id, const char* item_key, const CrimsonItemCallbacks* callbacks | [Registration](Registration.md) |
| set_overlay_layer | int | const char* mod_id, const char* layer_id, const CrimsonOverlayLayer* layer | Deprecated. Returns zero. [Migration](Overlays.md#compatibility) |
| show_dialog | CrimsonDialogHandle | const char* mod_id, const CrimsonDialogOptions* options | [Dialogs](Dialogs.md) |
| show_input_dialog | CrimsonDialogHandle | const char* mod_id, const CrimsonInputDialogOptions* options | [Dialogs](Dialogs.md) |
| show_multiline_input_dialog | CrimsonDialogHandle | const char* mod_id, const CrimsonInputDialogOptions* options | [Dialogs](Dialogs.md) |
| open_custom_page_ex | int | const char* mod_id, const char* page_id, const CrimsonCustomPageOptions* options | [Pages](Pages.md) |
| close_dialog | int | const char* mod_id, CrimsonDialogHandle dialog | [Dialogs](Dialogs.md) |
| show_knowledge_popup | CrimsonDialogHandle | const char* mod_id, const CrimsonKnowledgePopup* popup | [Dialogs](Dialogs.md) |
| set_tab_actions | int | const char* mod_id, const char* tab_key, const CrimsonTabAction* actions, uint32_t count | [Actions and layout](Actions-and-Layout.md) |
| set_mod_key_hints | int | const char* mod_id, const CrimsonKeyHint* hints, uint32_t count | [Actions and layout](Actions-and-Layout.md#key-hints) |
| report_save_failure | void | void* user_data | [Host persistence](Host-Persistence.md#failed-writes-and-discard) |
| is_mod_enabled | int state | const char* mod_id | [Enabling mods](Enabling-Mods.md) |
| set_enabled_listener | int | const char* mod_id, CrimsonModEnabledChangedFn on_changed, void* user_data, uint32_t flags | [Enabling mods](Enabling-Mods.md) |
| set_discard_callback | int | const char* mod_id, CrimsonModDiscardChangesFn callback, void* user_data | [Discarding changes](Settings.md#discarding-changes) |
| set_tab_managed | int | const char* mod_id, const char* tab_key, int managed | [Actions and layout](Actions-and-Layout.md) |
| set_item_presentation | int | const char* mod_id, const char* tab_key, const char* item_key, uint32_t presentation | [Actions and layout](Actions-and-Layout.md) |
| set_item_icon | int | const char* mod_id, const char* tab_key, const char* item_key, const CrimsonItemIcon* icon | [Actions and layout](Actions-and-Layout.md) |
| set_table_cell_styles | int | const char* mod_id, const char* tab_key, const char* item_key, const CrimsonTableCellStyle* styles, uint32_t count | [Controls](Controls.md#table-cell-text-colors) |
| copy_active_language | int | char* code, uint32_t capacity | [Localization](Localization.md) |
| overlay_state | int state | const char* mod_id, const char* layer_id | [Overlays](Overlays.md) |
| copy_game_font | int | wchar_t* family, uint32_t family_capacity, void** collection | Deprecated. Returns zero. [Migration](Overlays.md#compatibility) |
| game_font_revision | uint64_t | None | Deprecated. Returns zero. [Migration](Overlays.md#compatibility) |
| enable_host_persistence | int | const char* mod_id, uint32_t flags | [Host persistence](Host-Persistence.md) |
| get_stored_value | int result | const char* mod_id, const char* tab_key, const char* item_key, CrimsonSettingValue* out_value, char* text_buffer, uint32_t text_capacity, uint32_t* out_text_bytes | [Host persistence](Host-Persistence.md) |
| set_item_chart | int | const char* mod_id, const char* tab_key, const char* item_key, const CrimsonChart* chart | [Charts](Charts.md) |
| push_chart_sample | int | const char* mod_id, const char* tab_key, const char* item_key, uint32_t series_index, float value | [Charts](Charts.md) |
| show_toast | CrimsonToastHandle | const char* mod_id, const CrimsonToast* toast | [Toasts](Toasts.md) |
| cancel_toast | int | const char* mod_id, CrimsonToastHandle handle | [Toasts](Toasts.md) |
| set_hotkey_listener | int | const char* mod_id, const char* listener_id, const CrimsonHotkeyListener* listener | [Hotkey listeners](Hotkeys.md) |
| set_hotkey_enabled | int | const char* mod_id, const char* listener_id, int enabled | [Hotkey listeners](Hotkeys.md) |
| audio_is_available | int state | None | [Audio](Audio.md) |
| play_ui_sound | int | uint32_t sound, float volume | [Audio](Audio.md) |
| play_ui_event | int | const char* event_name, float volume | [Audio](Audio.md) |
| ui_sound_event_name | const char* | uint32_t sound | [Audio](Audio.md) |
| update_toast | int | const char* mod_id, CrimsonToastHandle handle, const CrimsonToast* toast | [Toasts](Toasts.md) |
| dismiss_toast | int | const char* mod_id, CrimsonToastHandle handle | [Toasts](Toasts.md) |
| set_item_tooltip | int | const char* mod_id, const char* tab_key, const char* item_key, const char* utf8_text | [Tooltips](Tooltips.md) |
| set_item_radial | int | const char* mod_id, const char* tab_key, const char* item_key, uint32_t flags | Choose menu only, menu and wheel, or wheel only placement for one control, with optional pinning in the [radial quick menu](Radial-Menu.md) |
| set_item_radial_options | int | const char* mod_id, const char* tab_key, const char* item_key, const CrimsonRadialItemOptions* options | Configure radial placement flags and ON & OFF or multi-state conversion for a control in the [radial quick menu](Radial-Menu.md) |
| set_item_radial_state | int | const char* mod_id, const char* tab_key, const char* item_key, const CrimsonRadialItemState* state | Push runtime active state, highlight override or status label to a [radial quick menu](Radial-Menu.md) item |
| scroll_tab | int | const char* mod_id, const char* tab_key, CrimsonTabScrollMode mode, float offset | Request tab scroll position or bottom following; see [Updates](Updates.md) |
| get_tab_scroll | int | const char* mod_id, const char* tab_key, CrimsonTabScrollState* state | Query latest tab scroll offset, viewport, and follow state; see [Updates](Updates.md) |
| configure_mod_log | int | const char* mod_id, const CrimsonModLogConfig* config | Configure per-mod retention count (default 5), minimum level, and flags; see [Managed logging](Logging.md) |
| log_mod_message | int | const char* mod_id, CrimsonLogLevel level, const char* category_utf8, const char* message_utf8 | Enqueue a host-formatted log entry for mod_id; see [Managed logging](Logging.md) |
| flush_mod_log | int | const char* mod_id | Flush queued log entries for mod_id to disk; see [Managed logging](Logging.md) |
| copy_mod_log_path | uint32_t | const char* mod_id, char* out_path_utf8, uint32_t capacity | Copy active UTF-8 log file path for mod_id; see [Managed logging](Logging.md) |
| scan_module_info | int | const char* module_name_utf8, CrimsonModuleInfo* out_info | Query loaded PE64 module bounds, sections, and exception directory; see [Hooks and memory scanning](Hooks-and-Scanning.md) |
| scan_pattern | int | const CrimsonScanRequest* request, CrimsonScanResult* out_result | Scan PE sections or address ranges using IDA patterns or raw bytes and masks; see [Hooks and memory scanning](Hooks-and-Scanning.md) |
| scan_resolve | int | const CrimsonScanResolveRequest* request, CrimsonScanResolveResult* out_result | Resolve RIP-relative targets, branches, .pdata function bounds, calls, captures, and section classes; see [Hooks and memory scanning](Hooks-and-Scanning.md) |
| scan_rtti_vtable | int | const CrimsonRttiVtableRequest* request, CrimsonRttiVtableResult* out_result | Locate an MSVC x64 RTTI vtable and slot by class name; see [Hooks and memory scanning](Hooks-and-Scanning.md) |
| install_hook | CrimsonHookHandle | const char* mod_id, const CrimsonHookRequest* request | Install an inline or virtual table slot hook into a multi-mod chain; see [Hooks and memory scanning](Hooks-and-Scanning.md) |
| install_hooks | int | const char* mod_id, const CrimsonHookRequest* requests, uint32_t count, CrimsonHookHandle* out_handles | Transactionally install a batch of hooks with automatic rollback; see [Hooks and memory scanning](Hooks-and-Scanning.md) |
| install_export_hook | CrimsonHookHandle | const char* mod_id, const char* module_name_utf8, const char* proc_name_utf8, const CrimsonHookRequest* request | Resolve a module export and install a multi-mod chained hook; see [Hooks and memory scanning](Hooks-and-Scanning.md) |
| install_rtti_vtable_hook | CrimsonHookHandle | const char* mod_id, const CrimsonRttiVtableRequest* rtti_request, const CrimsonHookRequest* hook_request, CrimsonRttiVtableResult* out_rtti_result | Locate an RTTI vtable slot and install a multi-mod hook in one call; see [Hooks and memory scanning](Hooks-and-Scanning.md) |
| scan_and_install_hook | CrimsonHookHandle | const char* mod_id, const CrimsonScanRequest* scan_request, const CrimsonHookRequest* hook_request, CrimsonScanResult* out_scan_result | Scan a target and install a multi-mod hook in one fail-closed call; see [Hooks and memory scanning](Hooks-and-Scanning.md) |
| enable_hook | int | const char* mod_id, CrimsonHookHandle handle | Enable a managed hook; see [Hooks and memory scanning](Hooks-and-Scanning.md) |
| disable_hook | int | const char* mod_id, CrimsonHookHandle handle | Disable a managed hook while keeping chain integrity; see [Hooks and memory scanning](Hooks-and-Scanning.md) |
| set_hooks_enabled | int | const char* mod_id, const CrimsonHookHandle* handles, uint32_t count, int enabled | Batch enable or disable hooks owned by mod_id; see [Hooks and memory scanning](Hooks-and-Scanning.md) |
| set_hook_priority | int | const char* mod_id, CrimsonHookHandle handle, int32_t new_priority | Update chain priority and atomically relink execution order; see [Hooks and memory scanning](Hooks-and-Scanning.md) |
| remove_hook | int | const char* mod_id, CrimsonHookHandle handle | Remove a single managed hook; see [Hooks and memory scanning](Hooks-and-Scanning.md) |
| remove_mod_hooks | int | const char* mod_id | Remove all managed hooks owned by mod_id; see [Hooks and memory scanning](Hooks-and-Scanning.md) |
| get_hook_info | int | CrimsonHookHandle handle, CrimsonHookInfo* out_info | Query hook metadata, chain depth, and chain index; see [Hooks and memory scanning](Hooks-and-Scanning.md) |
| list_target_hooks | int | void* target, int is_vtable_slot, CrimsonHookInfo* out_infos, uint32_t max_count, uint32_t* out_total_count | Enumerate all hooks chained on a target address; see [Hooks and memory scanning](Hooks-and-Scanning.md) |
| inspect_target_detour | int | const void* target, CrimsonDetourInfo* out_info | Decode a pre-existing entry jump and target module; see [Hooks and memory scanning](Hooks-and-Scanning.md) |
| list_mod_hooks | int | const char* mod_id, CrimsonHookInfo* out_infos, uint32_t max_count, uint32_t* out_total_count | Enumerate hooks owned by one mod or all mods when mod_id is NULL; see [Hooks and memory scanning](Hooks-and-Scanning.md) |
| get_hook_diagnostics | int | CrimsonHookDiagnostics* out_diag | Query process-wide multi-hook counts, max chain depth, and last error; see [Hooks and memory scanning](Hooks-and-Scanning.md) |
| get_mod_data_dir | int | const char* mod_id, char* out_path, uint32_t capacity | Query the module folder in UTF-8, creating it when missing; see [Managed files](Managed-Files.md) |
| get_mod_file_path | int | const char* mod_id, const char* relative, char* out_path, uint32_t capacity | Resolve a relative path inside the module folder; absolute paths, drive letters and parent segments are rejected |
| file_open | CrimsonFileHandle | const char* mod_id, const char* relative, uint32_t mode | Open a streaming handle with CrimsonFileMode bits; 0 means failure |
| file_read | int64_t | CrimsonFileHandle file, void* buffer, uint32_t bytes | Read one chunk, returning the byte count or -1 |
| file_write | int64_t | CrimsonFileHandle file, const void* buffer, uint32_t bytes | Write one chunk, returning the byte count or -1 |
| file_seek | int | CrimsonFileHandle file, int64_t offset, int origin | Move the position with a 64-bit offset |
| file_size | int64_t | CrimsonFileHandle file | Total size in bytes, or -1 |
| file_flush | int | CrimsonFileHandle file | Force buffered content to disk |
| file_close | void | CrimsonFileHandle file | Release the handle; safe to call with 0 |
| file_replace | int | const char* mod_id, const char* temporary_relative, const char* target_relative | Atomically swap a finished temporary file onto its final name |
| file_delete | int | const char* mod_id, const char* relative | Remove a file, success when it is gone afterwards |
| file_exists | int | const char* mod_id, const char* relative | Report whether a relative path currently exists |
| file_import_legacy | int | const char* mod_id, const char* source_path, const char* target_relative, int overwrite | Copy a legacy file into the module folder, keeping an existing target when overwrite is 0 |
| file_copy | int | const char* mod_id, const char* source_relative, const char* target_relative, int overwrite | Copy a complete file within the mod's managed folder; see [Managed files](Managed-Files.md) |
| ini_parse | CrimsonIniHandle | const void* data, uint32_t bytes | Parse a UTF-8, UTF-8 BOM, or UTF-16LE INI buffer into a host-managed document; 0 on failure |
| ini_release | void | CrimsonIniHandle document | Release a handle allocated by ini_parse |
| ini_get | int64_t | CrimsonIniHandle document, const char* section, const char* key, char* output, uint32_t capacity | Read a value from an INI document, returning required byte length including terminator or -1 |
| ini_visit | int | CrimsonIniHandle document, CrimsonIniVisitFn visitor, void* context | Enumerate every key in an INI document |
| ini_set | int | CrimsonIniHandle document, const char* section, const char* key, const char* value | Set or update a key inside an INI document while preserving comments |
| ini_append | int | CrimsonIniHandle document, const char* text_utf8, uint32_t bytes | Append raw INI text to a document handle |
| ini_copy_text | int64_t | CrimsonIniHandle document, char* output, uint32_t capacity | Serialize an INI document back to UTF-8 |
| ini_update | int | const char* mod_id, const char* relative, const char* template_utf8, uint32_t template_bytes, CrimsonIniUpdateFn update, void* context | Perform a comment-preserving transactional INI update with atomic replacement |
| memory_is_readable | int | const void* address, size_t bytes | Check whether an address range is committed and readable |
| memory_is_executable | int | const void* address | Check whether an address resides in an executable memory page |
| read_mod_log | int | const char* mod_id, const char* file_name_utf8, uint32_t max_tail_bytes, char* output, uint32_t capacity, uint32_t* out_bytes, uint64_t* out_revision | Read the tail of a mod's log on a worker thread |
| visit_mod_logs | int | const char* mod_id, CrimsonModLogVisitFn visitor, void* context | Enumerate rotated log files owned by mod_id, newest first |
| read_key_down | int | uint32_t virtual_key | Sample physical keyboard state bypassing menu input suppression |
| read_gamepad | int | uint32_t controller_index, CrimsonGamepadState* state | Sample physical controller state bypassing menu input suppression |
| memory_query | int | const void* address, CrimsonMemoryRegion* region | Query committed memory region bounds and access flags |
| memory_read | int | const void* source, void* destination, size_t bytes | Safely copy committed memory without altering page protections |
| windows_hook_install | void* | const char* mod_id, int32_t hook_id, void* callback, uint32_t thread_id | Install a Windows thread message or low-level input hook owned by mod_id |
| windows_hook_remove | int | const char* mod_id, void* handle | Remove a hook created by windows_hook_install |
| scan_imports | int | const char* module_name, CrimsonImportVisitFn visitor, void* context | Enumerate imported modules and symbols for a loaded PE64 module |
| prepare_hook_memory | int | const char* module_name | Reserve nearby hook trampoline memory once for module_name |
| get_overlay_backend | CrimsonOverlayBackend | None | Optional query for the running host overlay backend. [Which backend draws my layer](Overlays.md#which-backend-draws-my-layer) |
| is_input_captured | int state | None | 1 while the host is capturing game input, including the main menu, the radial quick menu, standalone dialogs and the closing transition. [Enabling mods](Enabling-Mods.md) |
| register_mod_owned | uint64_t owner | const CrimsonModRegistration* reg, uint64_t owner | Create a registration with a zero owner handle or update it with the returned handle. [Registration](Registration.md#registration-ownership) |
| unregister_mod_owned | int | const char* mod_id, uint64_t owner | End one owned registration, failing when the handle does not match. [Registration](Registration.md#registration-ownership) |
| open_custom_page_owned | int | const char* mod_id, const char* page_id, const CrimsonCustomPageOptions* options, const CrimsonCallbackLifetime* lifetime | Open a custom page and let the host hold one user data reference. [Pages](Pages.md) |
| set_overlay_layer_owned | int | const char* mod_id, const char* layer_id, const CrimsonOverlayLayer* layer, const CrimsonCallbackLifetime* lifetime | Deprecated. Returns zero. [Migration](Overlays.md#compatibility) |
| submit_draw_commands | int | const CrimsonDrawCommand* commands, uint32_t count | Accepts commands during a drawing callback. Returns zero for unavailable or invalid submissions. [Drawing](Overlays.md#submitting-commands) |
| draw_editor | uint32_t flags | CrimsonTextEditorHandle editor, float x, float y, float width, float height, const CrimsonTextEditorStyle* style | [Text](Text.md) |
| get_font_info | int | CrimsonFontInfo* info | [Fonts](Fonts.md) |
| set_draw_layer | int | const char* mod_id, const char* layer_id, const CrimsonDrawLayer* config | Adds or updates a command or native layer. Pass null to remove the layer. [Layers](Overlays.md#registering-a-layer) |
| measure_text | int | const char* utf8, const wchar_t* wide, const CrimsonDrawTextParams* params, float max_width, float max_height, CrimsonTextMetrics* out | Measures text with host layout. [Text measurement](Fonts.md#measuring-text) |
| create_image | uint64_t image_id | const uint8_t* pixels, uint32_t width, uint32_t height, uint32_t stride, uint32_t byte_count | Register a resident image; pixels upload once and the identity is drawn per frame with CRIMSON_DRAW_IMAGE. [Images](Drawing-API.md#6-images) |
| destroy_image | void | uint64_t image_id | Release a resident image registered by create_image; an unknown or already released identity is ignored. [Images](Drawing-API.md#6-images) |
| update_image | int | uint64_t image_id, const uint8_t* pixels, uint32_t width, uint32_t height, uint32_t stride, uint32_t byte_count | Update a registered resident image in place when dimensions match, uploading only the dirty rectangle. [Images](Drawing-API.md#6-images) |
| get_frame_counter | uint64_t | None | Monotonically increasing count of accepted presented frames since process start, for frame-number timing. [API reference](ApiReference.md#137-get_frame_counter) |
| set_tab_custom_page | int | const char* mod_id, const char* tab_key, const CrimsonCustomPageOptions* options | Bind or clear a custom canvas for a settings tab while keeping the top tab bar. [Pages](Pages.md) |
| set_mod_custom_page | int | const char* mod_id, const char* page_id, const CrimsonCustomPageOptions* options | Declare a third level custom page as the mod entry view from the mod list. [Pages](Pages.md) |
| draw_control | uint32_t state | const char* mod_id, const char* tab_key, const char* item_key, float left, float top, float right, float bottom, const CrimsonControlDrawOptions* options | Draw a registered control inside a custom page or row rectangle with host input. [Pages](Pages.md) |
| focus_control | int | const char* mod_id, const char* tab_key, const char* item_key | Set or clear shared host focus on an embedded control in a custom page. [Pages](Pages.md) |
| get_theme_palette | int | CrimsonThemePalette* out_palette | Copy the active theme palette colors. [Pages](Pages.md) |
| draw_keyguide | uint32_t state | float left, float top, float right, float bottom, const CrimsonKeyguideDrawOptions* options | Draw a keyguide icon or keyguide button inside a custom page or row rectangle. [Pages](Pages.md) |
| draw_scrollbar | uint32_t state | float left, float top, float right, float bottom, const CrimsonScrollbarDrawOptions* options, float* out_new_offset | Draw a settings scrollbar with drag and wheel handling. [Pages](Pages.md) |
| draw_tab_bar | uint32_t state | float left, float top, float right, float bottom, const CrimsonTabBarDrawOptions* options, uint32_t* out_new_index | Draw a tab bar supporting click and tab switching. [Pages](Pages.md) |
| draw_section_header | uint32_t state | float left, float top, float right, float bottom, const CrimsonSectionHeaderDrawOptions* options | Draw a section header (plain or collapsible). [Pages](Pages.md) |
| draw_panel_sheet | int | float left, float top, float right, float bottom, float opacity | Draw a panel background sheet. [Pages](Pages.md) |
| begin_scroll_area | int | float left, float top, float right, float bottom, const CrimsonScrollbarDrawOptions* options, float* out_new_offset | Begin a clipped scroll container with scrollbar and auto-scroll-into-view. [Pages](Pages.md) |
| end_scroll_area | void | none | End the scroll container clip started by begin_scroll_area. [Pages](Pages.md) |
| get_font_size_info | int | CrimsonFontSizeInfo* out_info | Query the active minimum font size and game minimum font size setting. [API reference](ApiReference.md#151-get_font_size_info) |
| request_screenshot | int | mod_id, request | [Queue a screenshot](Capture-and-Streams.md) |
| set_frame_stream | int | mod_id, stream_id, config | [Subscribe or stop](Capture-and-Streams.md) |
| set_page_texture | int | mod_id, texture, release_fence, value | [Publish a page texture](Capture-and-Streams.md#preview-pages-and-capture-exclusion) |
| set_capture_exclusion | int | mod_id, layer_id, excluded | [Exclude owned content](Capture-and-Streams.md#preview-pages-and-capture-exclusion) |
| draw_to_texture_d3d11 | int | mod_id, texture, commands, count | [Draw on a private texture](Capture-and-Streams.md#drawing-on-a-private-texture) |
| forward_preview_click | int | mod_id, x, y | [Forward one preview click](Capture-and-Streams.md#preview-input) |

Use CRIMSON_API_HAS to check an operation against the returned table size before calling it. [Versions](Versions.md) explains shorter version 1 tables and ownership.

The Toast operations accept CrimsonToastStyle values CRIMSON_TOAST_SHORT (0), CRIMSON_TOAST_PANEL (1) and CRIMSON_TOAST_EVENT (2). EVENT follows the game's live event notification, with an optional gold title, an optional subtitle and a white body; Toasts carry no icon. All three styles share CrimsonToast, configurable display timing and the same function table. See [Toasts](Toasts.md) for placement, limits and lifecycle rules.

## Entry points

| Entry point | Return | Parameters | Purpose |
| --- | --- | --- | --- |
| CrimsonModMenu_GetApi | int | uint32_t api_version, void* out_api, uint32_t out_size | Acquire the single API table |
| CrimsonModMenu_Shutdown | void | None | Stop the host through its lifecycle entry point |
| CrimsonModMenu_IsModEnabled | int state | const char* mod_id | Legacy binary entry point forwarding to is_mod_enabled. Query whether the player [enabled](Enabling-Mods.md) a mod |
| CrimsonModMenu_SetEnabledListener | int | const char* mod_id, CrimsonModEnabledChangedFn on_changed, void* user_data, uint32_t flags | Legacy binary entry point forwarding to set_enabled_listener. Receive [enable](Enabling-Mods.md) changes or declare a restart requirement |

The named feature exports are retained for existing clients and only forward to the unified table. New integrations use the corresponding members, is_mod_enabled and set_enabled_listener. The earlier CrimsonModMenu_CopyGameFont, CrimsonModMenu_GameFontRevision and CrimsonModMenu_OverlayState exports are gone: use get_font_info and overlay_state on the negotiated table, as [Versions](Versions.md#per-version-variant-map) records. A mod ends its own integration with unregister_mod.

## Author implementation guide

[Examples](Examples.md) provides API usage patterns. [Safety](Safety.md) describes lifetime, thread, ABI and persistence hazards. [Quickstart](Quickstart.md) gives the shortest integration sequence.
