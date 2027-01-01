# Versions and Compatibility

## Version dimensions

| Version dimension | Value | Meaning |
| --- | --- | --- |
| Product version | 2.2.5 | Crimson Mod Menu product identity covered by this edition |
| API version | 1 | The single function table obtained through CrimsonModMenu_GetApi |
| Registration ABI version | 1 | Value supplied in CrimsonModRegistration.abi_version |
| Function table | CrimsonModMenuApiV1 | 157 function slots covering public mod features (1264 bytes on Windows x64) |

These dimensions are separate. A participating mod also has its own mod_version string. Settings, overlays, audio, hotkeys, fonts, charts, Toasts, radial menus, host persistence, managed logging, memory scanning, and multi-mod hooks all share the same unified version 1 table.

Latest C++ SDK, Legacy 1.1.0 C++ SDK and C API are SDK shapes, not separate API versions. Their complete examples use the same CrimsonModMenuApiV1 function table, API version 1 and registration ABI version 1, with the same operation and failure semantics.

## Input additions in 2.2.5

Crimson Mod Menu 2.2.5 uses the same 157 function slots as 2.2.4. API v1 and registration ABI v1 are unchanged. A slot check confirms that a function exists. It cannot tell you which button bits or flags an older host accepts.

| Public name | Value | Use |
| --- | --- | --- |
| CRIMSON_GAMEPAD_TOUCHPAD | 262144 (bit 18) | A physical click in [controller state](ApiReference.md#113-read_gamepad), [bindings](Bindings.md#playstation-buttons) and [key hints](Actions-and-Layout.md#key-hints). Share and Create still mean Back. |
| CRIMSON_GAMEPAD_BINDING_MASK | 0x7F3FF | The supported bits for controller combinations, including both triggers and the touchpad. [Page actions](Actions-and-Layout.md#page-actions) accept a smaller set and only one button. |
| CRIMSON_HOTKEY_OWN_PREVIEW | 2 | Allows a [hotkey listener](Hotkeys.md#trigger-behavior--callback-event) to fire on its owner's foreground preview. Combine it with CRIMSON_HOTKEY_EXACT_GAMEPAD for exact digital button matching. |

Keep a standard shortcut available when native PlayStation input is unavailable. An older host can leave CRIMSON_GAMEPAD_TOUCHPAD clear or reject the Touchpad binding name, so check registration and capture results before relying on the new bit. If an older host rejects the preview flag, register the listener again without that flag and provide an on screen exit action.

## How Crimson Mod Menu maintains compatibility

Existing binaries can continue to negotiate API v1. Mods that call retired drawing or font slots must migrate those calls to regain drawing or font metadata.

1. Single append-only v1 table: New public operations are added strictly to the end of CrimsonModMenuApiV1. Existing member offsets and signatures never shift, so a binary compiled against an older SDK continues to call the exact same slots on newer hosts.
2. Size-bounded copy and capability checks: CrimsonModMenu_GetApi copies only up to the caller's struct_size and reports the actual copied size back. Calling CRIMSON_API_HAS(api, member) lets a newer mod run cleanly on an older host with graceful fallback for optional features.
3. Explicit struct_size on extensible descriptors: Option, request, and result structs carry a struct_size field validated by the host, preventing silent memory mismatches across SDK revisions.
4. Decoupled product and API versions: Updating Crimson Mod Menu for game patches, UI improvements, or new controls does not bump the API or registration ABI version.
5. Parallel version negotiation reserve: If an unavoidable breaking layout change ever requires a future API version 2, CrimsonModMenu_GetApi will negotiate version 2 alongside version 1 so all existing version 1 mods keep running untouched.

## What Crimson Mod Menu handles to minimize adaptation work

Crimson Mod Menu handles shared runtime infrastructure cleanly so you can focus on gameplay logic:

| Area | What Crimson Mod Menu handles for you |
| --- | --- |
| Configuration storage | [Host persistence](Host-Persistence.md) writes type-preserving INI files atomically under CrimsonModMenu\<mod_id>, merges unloaded tabs, and restores values at startup with zero custom parser code |
| Logging and crash diagnostics | [Managed logging](Logging.md) creates per-mod folders, formats UTC timestamps identically to the host, rotates files (default 5, customizable), writes off the game thread, and pairs with host crash capture in CrimsonModMenu-crash.log |
| Multi-mod hooking | [Hooks and memory scanning](Hooks-and-Scanning.md) chains multiple mods hooking the same target through atomic W^X relays, supports arbitrary unload order, rolls back failed batches, and pauses hooks automatically via CRIMSON_HOOK_AUTO_DISABLE_WITH_MOD |
| Game update resilience | Abstract PE64 scanning supports IDA nibble wildcards, pipe alternatives, .pdata function-boundary verification, RIP-relative resolution, and MSVC x64 RTTI vtable lookup, failing closed when a game patch changes a target |
| Native UI, input, and localization | One settings registration automatically gains keyboard, mouse, and controller navigation, IME text editing, keybinding capture, live hotkey listeners, radial quick-menu integration, viewport scaling, native game fonts, and 15-language routing |
| Lifecycle cleanup | Calling unregister_mod automatically tears down the mod's hotkeys, overlays, dialogs, Toasts, managed hooks, and managed log handles |

## CrimsonModMenu_GetApi

The entry point accepts uint32_t api_version, void* out_api and uint32_t out_size, and returns int. Resolve it using CrimsonModMenuGetApiFn. Zero the destination before requesting CRIMSON_MOD_MENU_API_VERSION_1 and sizeof(CrimsonModMenuApiV1).

Success returns 1. api_version is 1 and struct_size reports the number of bytes copied. On Windows x64, the full current table is 1264 bytes. The original 24 operations occupy a 200 byte prefix, which remains accepted. Shorter tables contain complete members from the start of the same table. Capacity from 200 to 1263 bytes must end on an eight byte member boundary. A capacity of at least 1264 bytes receives the current complete table, leaving any additional tail space unchanged.

An unsupported version, null destination, capacity below 200 bytes or incomplete member boundary returns 0 and leaves the destination unchanged. Use the result only after successful negotiation and validation. Keep all returned pointers valid by keeping the host loaded.

## Compatible table prefixes

The first 384 bytes contain 47 operations, ending with dismiss_toast. Later capabilities append in the following order on Windows x64 with standard alignment. The API version and registration ABI remain 1 throughout.

| Member | Byte offset | Size needed to include the member | Operation count |
| --- | --- | --- | --- |
| set_item_tooltip | 384 | 392 | 48 |
| show_knowledge_popup | 392 | 400 | 49 |
| set_item_radial | 400 | 408 | 50 |
| show_input_dialog | 408 | 416 | 51 |
| show_multiline_input_dialog | 416 | 424 | 52 |
| open_custom_page_ex | 424 | 432 | 53 |
| is_mod_enabled | 432 | 440 | 54 |
| set_enabled_listener | 440 | 448 | 55 |
| set_discard_callback | 448 | 456 | 56 |
| set_item_radial_options | 456 | 464 | 57 |
| set_item_radial_state | 464 | 472 | 58 |
| scroll_tab | 472 | 480 | 59 |
| get_tab_scroll | 480 | 488 | 60 |
| configure_mod_log | 488 | 496 | 61 |
| log_mod_message | 496 | 504 | 62 |
| flush_mod_log | 504 | 512 | 63 |
| copy_mod_log_path | 512 | 520 | 64 |
| scan_module_info | 520 | 528 | 65 |
| scan_pattern | 528 | 536 | 66 |
| scan_resolve | 536 | 544 | 67 |
| scan_rtti_vtable | 544 | 552 | 68 |
| install_hook | 552 | 560 | 69 |
| install_hooks | 560 | 568 | 70 |
| install_export_hook | 568 | 576 | 71 |
| install_rtti_vtable_hook | 576 | 584 | 72 |
| scan_and_install_hook | 584 | 592 | 73 |
| enable_hook | 592 | 600 | 74 |
| disable_hook | 600 | 608 | 75 |
| set_hooks_enabled | 608 | 616 | 76 |
| set_hook_priority | 616 | 624 | 77 |
| remove_hook | 624 | 632 | 78 |
| remove_mod_hooks | 632 | 640 | 79 |
| get_hook_info | 640 | 648 | 80 |
| list_target_hooks | 648 | 656 | 81 |
| inspect_target_detour | 656 | 664 | 82 |
| list_mod_hooks | 664 | 672 | 83 |
| get_hook_diagnostics | 672 | 680 | 84 |
| get_overlay_frame_info (retired) | 680 | 688 | 85 |
| get_mod_data_dir | 688 | 696 | 86 |
| get_mod_file_path | 696 | 704 | 87 |
| file_open | 704 | 712 | 88 |
| file_read | 712 | 720 | 89 |
| file_write | 720 | 728 | 90 |
| file_seek | 728 | 736 | 91 |
| file_size | 736 | 744 | 92 |
| file_flush | 744 | 752 | 93 |
| file_close | 752 | 760 | 94 |
| file_replace | 760 | 768 | 95 |
| file_delete | 768 | 776 | 96 |
| file_exists | 776 | 784 | 97 |
| file_import_legacy | 784 | 792 | 98 |
| file_copy | 792 | 800 | 99 |
| ini_parse | 800 | 808 | 100 |
| ini_release | 808 | 816 | 101 |
| ini_get | 816 | 824 | 102 |
| ini_visit | 824 | 832 | 103 |
| ini_set | 832 | 840 | 104 |
| ini_append | 840 | 848 | 105 |
| ini_copy_text | 848 | 856 | 106 |
| ini_update | 856 | 864 | 107 |
| memory_is_readable | 864 | 872 | 108 |
| memory_is_executable | 872 | 880 | 109 |
| read_mod_log | 880 | 888 | 110 |
| visit_mod_logs | 888 | 896 | 111 |
| read_key_down | 896 | 904 | 112 |
| read_gamepad | 904 | 912 | 113 |
| memory_query | 912 | 920 | 114 |
| memory_read | 920 | 928 | 115 |
| windows_hook_install | 928 | 936 | 116 |
| windows_hook_remove | 936 | 944 | 117 |
| scan_imports | 944 | 952 | 118 |
| prepare_hook_memory | 952 | 960 | 119 |
| get_overlay_backend | 960 | 968 | 120 |
| set_mod_key_hints | 968 | 976 | 121 |
| set_item_function_icon | 976 | 984 | 122 |
| report_save_failure | 984 | 992 | 123 |
| is_input_captured | 992 | 1000 | 124 |
| register_mod_owned | 1000 | 1008 | 125 |
| unregister_mod_owned | 1008 | 1016 | 126 |
| open_custom_page_owned | 1016 | 1024 | 127 |
| set_overlay_layer_owned | 1024 | 1032 | 128 |
| submit_draw_commands | 1032 | 1040 | 129 |
| draw_editor | 1040 | 1048 | 130 |
| get_font_info | 1048 | 1056 | 131 |
| set_draw_layer | 1056 | 1064 | 132 |
| measure_text | 1064 | 1072 | 133 |
| create_image | 1072 | 1080 | 134 |
| destroy_image | 1080 | 1088 | 135 |
| get_output_color_info | 1088 | 1096 | 136 |
| get_frame_counter | 1096 | 1104 | 137 |
| set_tab_custom_page | 1104 | 1112 | 138 |
| set_mod_custom_page | 1112 | 1120 | 139 |
| draw_control | 1120 | 1128 | 140 |
| focus_control | 1128 | 1136 | 141 |
| get_theme_palette | 1136 | 1144 | 142 |
| draw_keyguide | 1144 | 1152 | 143 |
| draw_scrollbar | 1152 | 1160 | 144 |
| draw_tab_bar | 1160 | 1168 | 145 |
| draw_section_header | 1168 | 1176 | 146 |
| draw_panel_sheet | 1176 | 1184 | 147 |
| begin_scroll_area | 1184 | 1192 | 148 |
| end_scroll_area | 1192 | 1200 | 149 |
| update_image | 1200 | 1208 | 150 |
| get_font_size_info | 1208 | 1216 | 151 |

The 1104 byte and 1032 byte prefixes remain valid. Deprecated drawing slots return zero, and the C++ headers forward their deprecated wrappers to the current operations, so a 1.1.0 source still recompiles unchanged. [drawing migration](Overlays.md#compatibility) lists each replacement operation.

The previous 992 byte table remains a valid prefix through report_save_failure, and the 792 byte prefix remains valid through file_import_legacy. Use the returned struct_size and CRIMSON_API_HAS to check each capability before calling it.

The retired frame information query keeps its byte range so every later member offset stays identical. The slot remains callable and always returns 0, so a mod built against an earlier build keeps loading and simply receives no timing.

## Per-version variant map

Each page on the wiki labels its samples with the same three SDK headings. This table records which page documents which variant, so a mod written against another SDK revision can find the matching sample.

| Variant | Applies to | Documented in |
| --- | --- | --- |
| Latest C++ SDK (crimson::App, crimson::Setting, crimson::ModRunner) | New C++ mods built with the current headers | [Drawing layers](Overlays.md#registering-a-layer), [Fonts](Fonts.md#host-text-font-changes-and-fallback), [Text](Text.md#text-drawing), [Starter](Examples.md#recommended-starter-three-integration-styles-side-by-side) |
| Legacy 1.1.0 C++ SDK (crimson::Client, crimson::Mod, crimson::OwnedFont) | An existing 1.1.0 source, recompiled or already built | [Drawing layers](Overlays.md#registering-a-layer), [Fonts](Fonts.md#host-text-font-changes-and-fallback), [Text](Text.md#text-drawing), [Game font ownership](Examples.md#example-6-game-font-ownership) |
| C API (CrimsonModMenuApiV1 and CRIMSON_API_HAS) | Pure C mods, FFI bindings, and integrations that check each capability | [Drawing layers](Overlays.md#registering-a-layer), [Text](Text.md#text-drawing), [Fonts](Fonts.md#host-text-font-changes-and-fallback), [API index](Reference.md#function-table) |
| Backend label query | Diagnostic panels on any SDK revision | [Which backend draws my layer](Overlays.md#which-backend-draws-my-layer) |
| Layer state polling | Worker loops that skip work while a layer is disabled | [Querying layer state](Overlays.md#querying-layer-state) |
| Borrowed layer state | user_data that stays valid as long as the layer and its callbacks | [Registering a layer](Overlays.md#registering-a-layer) |
| Owned layer state (CrimsonCallbackLifetime, the set_overlay_layer_owned successor) | user_data with a thread safe retain and release pair | [Lifetime](Overlays.md#lifetime) |
| Direct2D render target in a render context | Reserved and always null on 1.8.0 | [Render callback](Overlays.md#render-callback), [Older text drawing calls](Text.md#retired-drawing-compatibility) |
| Text drawing through draw_text_utf8, draw_text_wide, draw_text_editor | A compiled binary that calls the retired slots | [Older text drawing calls](Text.md#retired-drawing-compatibility), [Compatibility](Overlays.md#compatibility) |
| Game font read through copy_game_font and game_font_revision | A compiled binary or an OwnedFont integration on an older host | [Fonts](Fonts.md#host-text-font-changes-and-fallback), [Borrowed and owned fonts](Fonts.md#font-information-lifetime) |
| Version 1 table prefix of 200 to 1264 bytes | A mod that must run on a host returning a shorter table | [Compatible table prefixes](#compatible-table-prefixes) |
| Named binary exports | A client that resolved exports instead of the negotiated table | [Entry points](Reference.md#entry-points) |

## Capability checks

An older host can return a shorter version 1 table. Check that the version is 1, struct_size fits the allocated destination, the size covers the base prefix and every advertised function pointer is nonnull. A member beyond struct_size is unavailable even if the destination contained an old pointer before the query. Zero initialization prevents stale values in that tail.

CRIMSON_API_HAS(api, member) checks the returned size and the member pointer before use. The C++ LoadApi helper performs validation and clears output on failure; Client::Connect reuses its result for every feature.

Use a fallback when an optional capability is absent: keep manual INI saving if host persistence is unavailable, skip optional notifications or sounds when their members are absent, and report missing essential capabilities clearly during initialization.

## Registration ABI

Use Windows x64 data layout and standard alignment. Set registration.abi_version to CRIMSON_MOD_SETTINGS_ABI_VERSION and registration.struct_size to sizeof(CrimsonModRegistration); the registration requires an exact structure size. Set reserved fields to zero.

## Loading and cleanup

The caller owns its copied table, and every function pointer is valid only while the host remains loaded. Coordinate worker calls, callbacks and cleanup with that lifetime. Stop calls before host unload and acquire a fresh table after reload. Use unregister_mod to end one mod's registration. CrimsonModMenu_Shutdown belongs to the host lifecycle and is not a mod cleanup operation.
