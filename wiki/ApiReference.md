# Per-function API Reference

Every public Crimson Mod Menu operation lives in one version 1 table. CrimsonModMenuApiV1 carries api_version, struct_size and 157 function slots, which is 1264 bytes on Windows x64. This page documents each slot once, in the order the members appear in the table, grouped into the areas listed in the [table of contents](#table-of-contents). Every section states the declared signature of the slot, the matching crimson:: helper, parameter limits, return and older-host behaviour, ownership rules, and short interface fragments where a wrapper exists.

Complete workflow examples in this Wiki use three SDK forms with the fixed headings Latest C++ SDK (Recommended), Legacy 1.1.0 C++ SDK and C API. The three forms express the same operation and failure semantics through the same CrimsonModMenuApiV1 function table. They all use API version 1 and registration ABI version 1. Product version 2.2.5 is separate and does not change either version. Signature blocks and short per-slot fragments on this page are interface reference notation, while the linked workflow pages provide the complete initialization, state, configuration, callback, error handling and cleanup examples.

## How to read a section

| Part of a section | What it tells you |
| --- | --- |
| Signature | The member exactly as declared in CrimsonModMenuApiV1, plus the typedef for slots typed through a named function pointer type |
| C++ wrapper | The crimson:: method or type that reaches the same slot, or "None" when only the table exposes it |
| Purpose | What the host does with the call |
| Parameters | Field meanings, valid ranges, and size or count caps |
| Returns | Value meanings, and what an older host that lacks the slot does |
| Ownership | Borrowed pointers, caller-owned buffers, handles and thread or callback scope |
| C fragment | A short function that reaches the slot through api->member with a CRIMSON_API_HAS guard |
| C++ fragment | The same work through the header-only SDK, where a wrapper exists |

## Conventions used by interface fragments and examples

- api points at a version 1 table that was already negotiated with CrimsonModMenu_GetApi and zero-initialized before the query. See [Versions](Versions.md#capability-checks).
- The mod author owns initialization, state management, configuration loading and saving, callback lifetime, error handling and cleanup. Check returned results and keep borrowed state alive for the full period described by each section.
- mod_id is the string passed in CrimsonModRegistration.mod_id. Examples use "example_mod".
- C examples compile as C11 or C17 after including the public header, crimson_mod_menu_api.h. They guard every optional member with CRIMSON_API_HAS, which checks the reported struct_size boundary and the pointer before the call. A slot beyond struct_size, or a null slot, is never called.
- A member missing from an older host cannot be called at all. The section for each slot says what the slot itself returns, and the C++ SDK helper additionally reports false, 0 or an empty value when the member is absent.
- Retired slots stay callable so previously compiled mods keep loading. They return 0 and log an error once per operation per process. See [drawing compatibility](Overlays.md#compatibility).
- C examples never allocate on the host side. Buffers, descriptor arrays and strings belong to the caller and only need to stay valid for the duration of the call, except where a section says the host copies them into its own storage.

## Summary

Rows follow the section order below; the # column is the slot position in the table, so the rows can also be read in table order.

| Area | # | Function | C++ wrapper | Purpose |
| --- | --- | --- | --- | --- |
| Mod registration and lifecycle | 1 | register_mod | Mod::Register, App::Start | Register a mod with its query and event callbacks |
| Mod registration and lifecycle | 2 | unregister_mod | Mod::Unregister, App::Stop | Remove a mod and everything the host holds for it |
| Mod registration and lifecycle | 54 | is_mod_enabled | Mod::IsEnabled, App::IsEnabled | Read the player's stored enable choice |
| Mod registration and lifecycle | 55 | set_enabled_listener | Mod::SetEnabledListener, App::OnEnabledChanged | Listen for player enable or disable changes |
| Mod registration and lifecycle | 125 | register_mod_owned | Mod::RegisterOwned, App::Start | Register a mod and receive an ownership handle |
| Mod registration and lifecycle | 126 | unregister_mod_owned | Mod::UnregisterOwned, App::Stop | End one owned registration |
| Settings and controls | 3 | set_binding_filter | Mod::SetBindingFilter, ItemBuilder::BindingFilter | Restrict what a keybind or gamepad bind can record |
| Settings and controls | 21 | set_item_callbacks | Mod::SetItemCallbacks, ItemBuilder::OnClick | Attach a button or activation handler to one item key |
| Settings and controls | 25 | set_tab_actions | Mod::SetTabActions, TabBuilder::Action | Publish up to four page actions for one tab |
| Settings and controls | 26 | set_tab_managed | Mod::SetTabManaged, TabBuilder::Managed | Let the mod own saving for one tab |
| Settings and controls | 27 | set_item_presentation | Mod::SetItemPresentation, ItemBuilder::Presentation | Reshape a row: action row, description below, icon slot |
| Settings and controls | 28 | set_item_icon | Mod::SetItemIcon, ItemBuilder::Icon | Attach RGBA8 icon pixels to one row |
| Settings and controls | 48 | set_item_tooltip | Mod::SetItemTooltip, ItemBuilder::Tooltip | Set the hover tooltip text of one row |
| Settings and controls | 50 | set_item_radial | Mod::SetItemRadial, ItemBuilder::Radial | Place one control in the menu, the wheel, or both |
| Settings and controls | 57 | set_item_radial_options | Mod::SetItemRadialOptions, ItemBuilder::RadialToggle | Configure wheel flags plus toggle or multi-state display |
| Settings and controls | 58 | set_item_radial_state | Mod::SetItemRadialState, App::UpdateRadialToggle | Push live wheel state, highlight or label |
| Settings and controls | 121 | set_mod_key_hints | Mod::SetKeyHints, App::SetKeyHints | Publish up to eight key hints for the third-level footer |
| Settings and controls | 122 | set_item_function_icon | Mod::SetItemFunctionIcon, App::SetItemFunctionIcon | Use a built-in menu glyph on one row |
| Values and layout | 4 | update_item | Mod::UpdateItem, App::SetBool, App::UpdateTable | Replace one loaded item descriptor |
| Values and layout | 12 | update_tab_content | Mod::SetTabContent | Replace a loaded tab's sections and items |
| Values and layout | 13 | set_section_visible | Mod::SetSectionVisible, App::SetSectionVisible | Show or hide one section of a loaded tab |
| Values and layout | 20 | refresh | Mod::Refresh, Client::RefreshMods, App::Refresh | Invalidate cached mod, tab or item content |
| Values and layout | 29 | set_table_cell_styles | Mod::SetTableCellStyles, App::SetTableCellStyles | Colour individual table cells |
| Values and layout | 59 | scroll_tab | Mod::ScrollTab, App::ScrollTab | Position or follow the scroll of one tab |
| Values and layout | 60 | get_tab_scroll | Mod::GetTabScroll, App::GetTabScroll | Read the last layout state of one tab |
| Text editors | 5 | create_text_editor | crimson::TextEditor constructor | Create an editable text field backed by a handle |
| Text editors | 6 | destroy_text_editor | crimson::TextEditor destructor, Reset | Release an editor handle |
| Text editors | 7 | default_text_editor_style | TextEditor::DefaultStyle | Fill an editor style with host defaults |
| Text editors | 8 | draw_text_editor | TextEditor::Draw with a render target | Retired stub; use draw_editor |
| Text editors | 9 | get_text_editor_text | TextEditor::GetText | Copy the current editor text |
| Text editors | 10 | set_text_editor_text | TextEditor::SetText | Replace the current editor text |
| Text editors | 11 | focus_text_editor | TextEditor::Focus | Request keyboard focus for an editor |
| Custom pages | 14 | open_custom_page | Mod::OpenPage, App::OpenPage | Open a third-level page drawn by the mod |
| Custom pages | 15 | close_custom_page | Mod::ClosePage, App::ClosePage | Close the mod's open custom page |
| Custom pages | 16 | get_visible_items | Mod::GetVisibleItems, App::GetVisibleItems | Read which rows are on screen and where |
| Custom pages | 53 | open_custom_page_ex | Mod::OpenPage with options, App::OpenControlsPage | Open a page with flags and a struct size |
| Custom pages | 127 | open_custom_page_owned | App::OpenPage with a retained token | Open a page and let the host hold one user-data reference |
| Custom pages | 138 | set_tab_custom_page | Mod::SetTabCustomPage, App::SetTabCustomPage | Bind or clear a custom canvas on a settings tab |
| Custom pages | 139 | set_mod_custom_page | Mod::SetModCustomPage, App::SetModCustomPage | Declare a third-level custom page as the mod entry view |
| Custom pages | 140 | draw_control | Mod::DrawControl, App::DrawControl | Draw a registered control inside a custom page or row rectangle |
| Custom pages | 141 | focus_control | Mod::FocusControl, App::FocusControl | Assign or clear shared host focus on an embedded control |
| Custom pages | 142 | get_theme_palette | Mod::GetThemePalette, App::GetThemePalette | Copy the active theme palette colors |
| Custom pages | 143 | draw_keyguide | Mod::DrawKeyguide, App::DrawKeyguide | Draw a keyguide icon or keyguide button inside a rectangle |
| Custom pages | 144 | draw_scrollbar | Mod::DrawScrollbar, App::DrawScrollbar | Draw a settings scrollbar with drag and wheel support |
| Custom pages | 145 | draw_tab_bar | Mod::DrawTabBar, App::DrawTabBar | Draw a tab bar with click and tab-switch support |
| Custom pages | 146 | draw_section_header | Mod::DrawSectionHeader, App::DrawSectionHeader | Draw a section header (plain or collapsible) |
| Custom pages | 147 | draw_panel_sheet | Mod::DrawPanelSheet, App::DrawPanelSheet | Draw a panel background sheet |
| Custom pages | 148 | begin_scroll_area | Mod::BeginScrollArea, App::BeginScrollArea | Begin a clipped scroll container with scrollbar |
| Custom pages | 149 | end_scroll_area | Mod::EndScrollArea, App::EndScrollArea | End a clipped scroll container |
| Appearance | 151 | get_font_size_info | Mod::GetFontSizeInfo, Mod::GetMinFontSize, Mod::ApplyMinFontSize | Query active minimum font size and game minimum font size |
| Overlays and drawing | 18 | draw_text_utf8 | Client::Text, Client::DrawOverlayText | Retired stub; use submit_draw_commands |
| Overlays and drawing | 19 | draw_text_wide | Client::Text, Client::DrawOverlayText | Retired stub; use submit_draw_commands |
| Overlays and drawing | 22 | set_overlay_layer | Mod::SetOverlay on an older host | Retired stub; use set_draw_layer |
| Overlays and drawing | 31 | overlay_state | Client::OverlayState | Query whether a registered layer is enabled |
| Overlays and drawing | 120 | get_overlay_backend | Client::GetOverlayBackend | Report the host's presentation backend |
| Overlays and drawing | 128 | set_overlay_layer_owned | None | Retired stub; pass the lifetime to set_draw_layer |
| Overlays and drawing | 129 | submit_draw_commands | Client::Submit, DrawList::Flush | Draw a batch of primitive commands during a callback |
| Overlays and drawing | 130 | draw_editor | TextEditor::Draw | Draw a text editor inside the current callback |
| Overlays and drawing | 132 | set_draw_layer | Client::SetLayer, App::SetOverlay | Add, update or remove a drawing layer |
| Overlays and drawing | 133 | measure_text | Client::MeasureText | Measure host text layout |
| Overlays and drawing | 134 | create_image | Client::CreateImage, ResidentImage | Register a resident image uploaded once and reused across frames |
| Overlays and drawing | 135 | destroy_image | ResidentImage::Release, destructor | Release a resident image registered by create_image |
| Overlays and drawing | 136 | get_output_color_info | Client.Api() | Read the output color space, HDR mode and paper white |
| Overlays and drawing | 150 | update_image | ResidentImage::Update, Client::UpdateImage | Update an existing resident image's pixels in place |
| Charts | 36 | set_item_chart | Mod::SetItemChart, ItemBuilder::Chart | Attach a chart to a LONG_TEXT row |
| Charts | 37 | push_chart_sample | Mod::PushChartSample, App::PushChartSample | Append one sample to a chart series |
| Toasts | 38 | show_toast | Mod::ShowToast, App::Toast | Show a notification that needs no input, replacing any active one |
| Toasts | 39 | cancel_toast | Mod::CancelToast, App::CancelToast | Remove one of the mod's Toasts immediately |
| Toasts | 46 | update_toast | Mod::UpdateToast, App::UpdateToast | Change text or timing of a live Toast |
| Toasts | 47 | dismiss_toast | Mod::DismissToast, App::DismissToast | Request the exit animation of a live Toast |
| Dialogs | 23 | show_dialog | Mod::ShowDialog, Mod::ShowMessage, App::ShowDialog | Show a yes and no dialog queue entry |
| Dialogs | 24 | close_dialog | Mod::CloseDialog, App::CloseDialog | Close a dialog the mod owns |
| Dialogs | 49 | show_knowledge_popup | Mod::ShowKnowledgePopup, App::ShowKnowledgePopup | Show the native knowledge panel with optional image |
| Dialogs | 51 | show_input_dialog | Mod::ShowInputDialog, App::ShowInputDialog | Prompt for one line of UTF-8 text |
| Dialogs | 52 | show_multiline_input_dialog | Mod::ShowMultilineInputDialog | Prompt for multiple lines of UTF-8 text |
| Fonts | 32 | copy_game_font | crimson::OwnedFont, Client::FontInfo | Retired stub; use get_font_info |
| Fonts | 33 | game_font_revision | Client::GameFontRevision (deprecated) | Retired stub; use get_font_info |
| Fonts | 131 | get_font_info | Client::FontInfo | Copy the game font family and its revision |
| Hotkeys | 40 | set_hotkey_listener | Mod::SetHotkeyListener, App::OnHotkey | Register, replace or remove one hotkey listener |
| Hotkeys | 41 | set_hotkey_enabled | Mod::SetHotkeyEnabled | Pause or resume one listener |
| Audio | 42 | audio_is_available | Client::IsAudioAvailable | Report whether UI playback is ready |
| Audio | 43 | play_ui_sound | Client::PlayUiSound | Play a catalogue sound by enum |
| Audio | 44 | play_ui_event | Client::PlayUiSound with a name | Play an embedded event by name |
| Audio | 45 | ui_sound_event_name | None | Map a catalogue index to its event name |
| Host persistence | 34 | enable_host_persistence | Mod::EnableHostPersistence, App::EnablePersistence | Let the host store this mod's settings |
| Host persistence | 35 | get_stored_value | Mod::GetStoredValue, Mod::GetStoredBool | Read one stored value at startup |
| Host persistence | 56 | set_discard_callback | Mod::SetDiscardCallback | Restore mod state when the player discards edits |
| Host persistence | 123 | report_save_failure | App reports this automatically | Tell the host a save write failed |
| Logging | 61 | configure_mod_log | Mod::ConfigureLog, App::EnableLogging | Set retention, minimum level and flags |
| Logging | 62 | log_mod_message | Mod::Log, App::LogInfo | Append one formatted entry |
| Logging | 63 | flush_mod_log | Mod::FlushLog | Flush queued entries to disk |
| Logging | 64 | copy_mod_log_path | Mod::GetLogPath | Copy the active log file path |
| Logging | 110 | read_mod_log | None | Read the tail of one rotated log |
| Logging | 111 | visit_mod_logs | None | Enumerate a mod's log files, newest first |
| Scanning and memory | 65 | scan_module_info | Client::ScanModuleInfo | Query module bounds, sections and exception data |
| Scanning and memory | 66 | scan_pattern | Client::ScanPattern, Client::ScanUniqueCode | Scan sections or ranges with a pattern |
| Scanning and memory | 67 | scan_resolve | Client::ScanResolve | Resolve references, branches, bounds and captures |
| Scanning and memory | 68 | scan_rtti_vtable | Client::ScanRttiVtable | Locate an MSVC RTTI vtable and slot |
| Scanning and memory | 108 | memory_is_readable | Client::IsMemoryReadable | Check that a range is committed and readable |
| Scanning and memory | 109 | memory_is_executable | Client::IsMemoryExecutable | Check that an address page is executable |
| Scanning and memory | 114 | memory_query | Client::QueryMemory | Query one committed region's bounds and access |
| Scanning and memory | 115 | memory_read | Client::ReadMemory | Copy committed memory without changing protection |
| Scanning and memory | 118 | scan_imports | None | Enumerate a module's imported symbols |
| Hooks | 69 | install_hook | Mod::InstallHook, App::InstallHook, ScopedHook | Install one inline or vtable-slot hook |
| Hooks | 70 | install_hooks | Mod::InstallHooks | Install a batch transactionally |
| Hooks | 71 | install_export_hook | Mod::InstallExportHook, App::InstallExportHook | Hook a resolved module export |
| Hooks | 72 | install_rtti_vtable_hook | Mod::InstallRttiVtableHook | Resolve a vtable slot by RTTI and hook it |
| Hooks | 73 | scan_and_install_hook | Mod::ScanAndInstallHook, App::ScanAndHook | Scan a pattern and hook the unique hit |
| Hooks | 74 | enable_hook | Mod::EnableHook, ScopedHook::Enable | Enable one managed hook |
| Hooks | 75 | disable_hook | Mod::DisableHook, ScopedHook::Disable | Disable one managed hook |
| Hooks | 76 | set_hooks_enabled | Mod::SetHooksEnabled | Enable or disable several hooks at once |
| Hooks | 77 | set_hook_priority | Mod::SetHookPriority, ScopedHook::SetPriority | Move a hook within its target chain |
| Hooks | 78 | remove_hook | Mod::RemoveHook, ScopedHook::Reset | Remove one managed hook |
| Hooks | 79 | remove_mod_hooks | Mod::RemoveAllHooks | Remove every hook owned by one mod |
| Hooks | 80 | get_hook_info | Client::GetHookInfo | Read metadata for one hook handle |
| Hooks | 81 | list_target_hooks | Client::ListTargetHooks | List the hooks chained on one target |
| Hooks | 82 | inspect_target_detour | Client::InspectTargetDetour | Decode a pre-existing entry jump |
| Hooks | 83 | list_mod_hooks | Client::ListModHooks | List hooks by mod, or all hooks |
| Hooks | 84 | get_hook_diagnostics | Client::GetHookDiagnostics | Read process-wide hook counters and last error |
| Hooks | 116 | windows_hook_install | None | Install a Win32 message or low-level input hook |
| Hooks | 117 | windows_hook_remove | None | Remove a hook created by windows_hook_install |
| Hooks | 119 | prepare_hook_memory | Client::PrepareHookMemory | Reserve trampoline space near one module |
| Host-managed files | 86 | get_mod_data_dir | Mod::DataDir, App::DataDir | Get the mod's data folder, created on demand |
| Host-managed files | 87 | get_mod_file_path | Mod::FilePath | Resolve a relative path inside the data folder |
| Host-managed files | 88 | file_open | crimson::ManagedFile, Mod::ReadModFile | Open a streaming file handle |
| Host-managed files | 89 | file_read | ManagedFile::Read | Read one chunk from a handle |
| Host-managed files | 90 | file_write | ManagedFile::Write | Write one chunk to a handle |
| Host-managed files | 91 | file_seek | ManagedFile::Seek | Move the handle position |
| Host-managed files | 92 | file_size | ManagedFile::Size | Report the handle's file size |
| Host-managed files | 93 | file_flush | ManagedFile::Flush, Mod::WriteModFile | Force buffered bytes to disk |
| Host-managed files | 94 | file_close | ManagedFile::Close | Release a file handle |
| Host-managed files | 95 | file_replace | Mod::WriteModFile internally | Atomically swap a temporary file onto its name |
| Host-managed files | 96 | file_delete | Mod::RemoveModFile, App::RemoveModFile | Delete one file in the data folder |
| Host-managed files | 97 | file_exists | Mod::FileExists, App::FileExists | Report whether a relative path exists |
| Host-managed files | 98 | file_import_legacy | Mod::ImportLegacyFile | Copy a legacy file into the data folder |
| Host-managed files | 99 | file_copy | Mod::CopyModFile | Copy one file inside the data folder |
| Host-managed files | 100 | ini_parse | crimson::IniDocument constructor | Parse INI bytes into a document handle |
| Host-managed files | 101 | ini_release | IniDocument::Reset, destructor | Release a document handle |
| Host-managed files | 102 | ini_get | IniDocument::Get | Read one value from a document |
| Host-managed files | 103 | ini_visit | None | Enumerate every key in a document |
| Host-managed files | 104 | ini_set | IniDocument::Set | Set or update one key, preserving comments |
| Host-managed files | 105 | ini_append | IniDocument::Append | Append raw INI text |
| Host-managed files | 106 | ini_copy_text | IniDocument::CopyText | Serialize a document back to UTF-8 |
| Host-managed files | 107 | ini_update | None | Transactional comment-preserving file update |
| Misc | 17 | is_menu_open | Client::IsMenuOpen | Report whether the menu is open |
| Misc | 30 | copy_active_language | Client::ActiveLanguage | Copy the resolved language code |
| Misc | 85 | get_overlay_frame_info | None | Retired slot that always returns 0 |
| Misc | 112 | read_key_down | Client::IsKeyDown | Sample physical keyboard state |
| Misc | 113 | read_gamepad | Client::ReadGamepad | Sample physical controller state |
| Misc | 124 | is_input_captured | None | Report whether the host is capturing game input |
| Misc | 137 | get_frame_counter | Client::GetFrameCounter | Monotonically increasing presented-frame counter for frame-number timing |

## Table of contents

1. [Mod registration and lifecycle](#1-mod-registration-and-lifecycle)
   [register_mod](#1-register_mod) · [unregister_mod](#2-unregister_mod) · [is_mod_enabled](#54-is_mod_enabled) · [set_enabled_listener](#55-set_enabled_listener) · [register_mod_owned](#125-register_mod_owned) · [unregister_mod_owned](#126-unregister_mod_owned)
2. [Settings and controls](#2-settings-and-controls)
   [set_binding_filter](#3-set_binding_filter) · [set_item_callbacks](#21-set_item_callbacks) · [set_tab_actions](#25-set_tab_actions) · [set_tab_managed](#26-set_tab_managed) · [set_item_presentation](#27-set_item_presentation) · [set_item_icon](#28-set_item_icon) · [set_item_tooltip](#48-set_item_tooltip) · [set_item_radial](#50-set_item_radial) · [set_item_radial_options](#57-set_item_radial_options) · [set_item_radial_state](#58-set_item_radial_state) · [set_mod_key_hints](#121-set_mod_key_hints) · [set_item_function_icon](#122-set_item_function_icon)
3. [Values and layout](#3-values-and-layout)
   [update_item](#4-update_item) · [update_tab_content](#12-update_tab_content) · [set_section_visible](#13-set_section_visible) · [refresh](#20-refresh) · [set_table_cell_styles](#29-set_table_cell_styles) · [scroll_tab](#59-scroll_tab) · [get_tab_scroll](#60-get_tab_scroll)
4. [Text editors](#4-text-editors)
   [create_text_editor](#5-create_text_editor) · [destroy_text_editor](#6-destroy_text_editor) · [default_text_editor_style](#7-default_text_editor_style) · [draw_text_editor](#8-draw_text_editor) · [get_text_editor_text](#9-get_text_editor_text) · [set_text_editor_text](#10-set_text_editor_text) · [focus_text_editor](#11-focus_text_editor)
5. [Custom pages](#5-custom-pages)
   [open_custom_page](#14-open_custom_page) · [close_custom_page](#15-close_custom_page) · [get_visible_items](#16-get_visible_items) · [open_custom_page_ex](#53-open_custom_page_ex) · [open_custom_page_owned](#127-open_custom_page_owned) · [set_tab_custom_page](#138-set_tab_custom_page) · [set_mod_custom_page](#139-set_mod_custom_page) · [draw_control](#140-draw_control) · [focus_control](#141-focus_control) · [get_theme_palette](#142-get_theme_palette) · [draw_keyguide](#143-draw_keyguide) · [draw_scrollbar](#144-draw_scrollbar) · [draw_tab_bar](#145-draw_tab_bar) · [draw_section_header](#146-draw_section_header) · [draw_panel_sheet](#147-draw_panel_sheet) · [begin_scroll_area](#148-begin_scroll_area) · [end_scroll_area](#149-end_scroll_area)
6. [Overlays and drawing](#6-overlays-and-drawing)
   [draw_text_utf8](#18-draw_text_utf8) · [draw_text_wide](#19-draw_text_wide) · [set_overlay_layer](#22-set_overlay_layer) · [overlay_state](#31-overlay_state) · [get_overlay_backend](#120-get_overlay_backend) · [set_overlay_layer_owned](#128-set_overlay_layer_owned) · [submit_draw_commands](#129-submit_draw_commands) · [draw_editor](#130-draw_editor) · [set_draw_layer](#132-set_draw_layer) · [measure_text](#133-measure_text) · [create_image](#134-create_image) · [destroy_image](#135-destroy_image) · [get_output_color_info](#136-get_output_color_info)
7. [Charts](#7-charts)
   [set_item_chart](#36-set_item_chart) · [push_chart_sample](#37-push_chart_sample)
8. [Toasts](#8-toasts)
   [show_toast](#38-show_toast) · [cancel_toast](#39-cancel_toast) · [update_toast](#46-update_toast) · [dismiss_toast](#47-dismiss_toast)
9. [Dialogs](#9-dialogs)
   [show_dialog](#23-show_dialog) · [close_dialog](#24-close_dialog) · [show_knowledge_popup](#49-show_knowledge_popup) · [show_input_dialog](#51-show_input_dialog) · [show_multiline_input_dialog](#52-show_multiline_input_dialog)
10. [Fonts](#10-fonts)
    [copy_game_font](#32-copy_game_font) · [game_font_revision](#33-game_font_revision) · [get_font_info](#131-get_font_info)
11. [Hotkeys](#11-hotkeys)
    [set_hotkey_listener](#40-set_hotkey_listener) · [set_hotkey_enabled](#41-set_hotkey_enabled)
12. [Audio](#12-audio)
    [audio_is_available](#42-audio_is_available) · [play_ui_sound](#43-play_ui_sound) · [play_ui_event](#44-play_ui_event) · [ui_sound_event_name](#45-ui_sound_event_name)
13. [Host persistence](#13-host-persistence)
    [enable_host_persistence](#34-enable_host_persistence) · [get_stored_value](#35-get_stored_value) · [set_discard_callback](#56-set_discard_callback) · [report_save_failure](#123-report_save_failure)
14. [Logging](#14-logging)
    [configure_mod_log](#61-configure_mod_log) · [log_mod_message](#62-log_mod_message) · [flush_mod_log](#63-flush_mod_log) · [copy_mod_log_path](#64-copy_mod_log_path) · [read_mod_log](#110-read_mod_log) · [visit_mod_logs](#111-visit_mod_logs)
15. [Scanning and memory](#15-scanning-and-memory)
    [scan_module_info](#65-scan_module_info) · [scan_pattern](#66-scan_pattern) · [scan_resolve](#67-scan_resolve) · [scan_rtti_vtable](#68-scan_rtti_vtable) · [memory_is_readable](#108-memory_is_readable) · [memory_is_executable](#109-memory_is_executable) · [memory_query](#114-memory_query) · [memory_read](#115-memory_read) · [scan_imports](#118-scan_imports)
16. [Hooks](#16-hooks)
    [install_hook](#69-install_hook) · [install_hooks](#70-install_hooks) · [install_export_hook](#71-install_export_hook) · [install_rtti_vtable_hook](#72-install_rtti_vtable_hook) · [scan_and_install_hook](#73-scan_and_install_hook) · [enable_hook](#74-enable_hook) · [disable_hook](#75-disable_hook) · [set_hooks_enabled](#76-set_hooks_enabled) · [set_hook_priority](#77-set_hook_priority) · [remove_hook](#78-remove_hook) · [remove_mod_hooks](#79-remove_mod_hooks) · [get_hook_info](#80-get_hook_info) · [list_target_hooks](#81-list_target_hooks) · [inspect_target_detour](#82-inspect_target_detour) · [list_mod_hooks](#83-list_mod_hooks) · [get_hook_diagnostics](#84-get_hook_diagnostics) · [windows_hook_install](#116-windows_hook_install) · [windows_hook_remove](#117-windows_hook_remove) · [prepare_hook_memory](#119-prepare_hook_memory)
17. [Host-managed files and INI documents](#17-host-managed-files-and-ini-documents)
    [get_mod_data_dir](#86-get_mod_data_dir) · [get_mod_file_path](#87-get_mod_file_path) · [file_open](#88-file_open) · [file_read](#89-file_read) · [file_write](#90-file_write) · [file_seek](#91-file_seek) · [file_size](#92-file_size) · [file_flush](#93-file_flush) · [file_close](#94-file_close) · [file_replace](#95-file_replace) · [file_delete](#96-file_delete) · [file_exists](#97-file_exists) · [file_import_legacy](#98-file_import_legacy) · [file_copy](#99-file_copy) · [ini_parse](#100-ini_parse) · [ini_release](#101-ini_release) · [ini_get](#102-ini_get) · [ini_visit](#103-ini_visit) · [ini_set](#104-ini_set) · [ini_append](#105-ini_append) · [ini_copy_text](#106-ini_copy_text) · [ini_update](#107-ini_update)
18. [Misc](#18-misc)
    [is_menu_open](#17-is_menu_open) · [copy_active_language](#30-copy_active_language) · [get_overlay_frame_info](#85-get_overlay_frame_info) · [read_key_down](#112-read_key_down) · [read_gamepad](#113-read_gamepad) · [is_input_captured](#124-is_input_captured) · [get_frame_counter](#137-get_frame_counter)

Areas are ordered by their first slot. Inside an area, slots keep their table order. [Reference](Reference.md) lists the same members in a single sortable table, and [Versions](Versions.md#compatible-table-prefixes) gives the byte offset of every appended slot.

## 1. Mod registration and lifecycle

This area holds the four registration slots at both ends of the table plus the player enable switch. register_mod and unregister_mod sit in the original 200 byte prefix, so every version 1 host has them; register_mod_owned, unregister_mod_owned, is_mod_enabled and set_enabled_listener were appended and need a CRIMSON_API_HAS check. See [Registration](Registration.md) and [Enabling mods](Enabling-Mods.md).

### 1. register_mod

```c
int (*register_mod)(const CrimsonModRegistration* reg);
```

C++ wrapper: crimson::Mod::Register(CrimsonModRegistration), crimson::App::Start(HMODULE)

Purpose: Adds the mod to the host list with its identity and callbacks. Settings are not preloaded: the host calls get_mod_info, get_tabs and get_tab_content later, when the menu needs them.

Parameters: one CrimsonModRegistration. abi_version must equal CRIMSON_MOD_SETTINGS_ABI_VERSION (1), struct_size must be exactly sizeof(CrimsonModRegistration), and every reserved byte must be zero. mod_id is unique and stable and is the key for every later call; fallback_name, mod_version and mod_author are shown in the player list. has_homepage set to 1 publishes the optional homepage tab from get_homepage. user_data is passed back to every callback. get_mod_info, get_tabs and get_tab_content are the query callbacks and the remaining members are the optional event callbacks. crimson::Mod::Register fills abi_version, struct_size and mod_id for you.

Returns: 1 when the mod is registered, 0 otherwise (invalid or duplicate mod_id, wrong ABI version, wrong structure size, host refusing new registrations). This slot is inside the mandatory 200 byte prefix, so a version 1 host always provides it.

Ownership: the host deep-copies every string and the structure before returning, so the registration and its strings may be local. Keep callback functions and user_data alive until unregistration succeeds and any callback that requested it has returned.

Example (C):

```c
static int Info(const char* lang, CrimsonModInfo* out, void* user) { (void)lang; (void)user; out->mod_name = "Example Mod"; return 1; }
static int Tabs(const char* lang, CrimsonModTabList* out, void* user) { (void)lang; (void)user; out->tabs = NULL; out->tab_count = 0; return 1; }
static int Content(const char* tab, const char* lang, CrimsonModTabContent* out, void* user) { (void)tab; (void)lang; (void)user; out->sections = NULL; out->section_count = 0; return 1; }

static int RegisterExample(CrimsonModMenuApiV1* api) {
    CrimsonModRegistration reg = {0};
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.struct_size = sizeof(reg);
    reg.mod_id = "example_mod";
    reg.fallback_name = "Example Mod";
    reg.mod_version = "1.0.0";
    reg.mod_author = "you";
    reg.get_mod_info = &Info;
    reg.get_tabs = &Tabs;
    reg.get_tab_content = &Content;
    if (!CRIMSON_API_HAS(*api, register_mod)) return 0;
    return api->register_mod(&reg);
}
```

Example (C++):

```cpp
crimson::Client client;
crimson::Mod mod(client, "example_mod");

bool RegisterExample() {
    if (!client.Connect()) return false;
    CrimsonModRegistration reg{};
    reg.fallback_name = "Example Mod";
    reg.mod_version = "1.0.0";
    reg.get_tabs = &Tabs;              // same callbacks as the C example
    reg.get_tab_content = &Content;
    return mod.Register(reg);          // ABI version, struct_size and mod_id are filled in
}
```

See also: [Registration identity](Registration.md#identity), [Registration lifetime and threads](Registration.md#lifetime--threads), [Tabs and sections](Settings.md#tabs--sections), [Quickstart](Quickstart.md).

### 2. unregister_mod

```c
int (*unregister_mod)(const char* mod_id);
```

C++ wrapper: crimson::Mod::Unregister(), crimson::App::Stop()

Purpose: Ends one registration and releases everything the host holds for that mod_id: hotkeys, overlay layers, dialogs, Toasts, managed hooks and managed log handles.

Parameters: mod_id, the string used at registration. It is not optional; a null or empty ID is rejected.

The function returns 1 after removing the registration. An empty or unknown ID, a registration that requires an owner handle, or a failed hook removal returns 0. Keep the callback context alive on failure.

Successful removal closes the registration to queued callbacks and waits for callbacks on other threads. A callback that unregisters its own mod must keep its state alive until it finishes. Stop workers that use the table and finish unloading outside callbacks as described in [Safety](Safety.md#loader-callbacks--shutdown-coordination).

Example (C):

```c
static int ShutdownExample(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, unregister_mod)) return 0;
    return api->unregister_mod("example_mod");   /* 1 when the registration existed */
}
```

Example (C++):

```cpp
void ShutdownExample() {
    mod.RemoveAllHooks();   // optional: Mod::Unregister already removes managed hooks
    mod.Unregister();
}
```

See also: [Registration lifetime and threads](Registration.md#lifetime--threads), [Cleanup and safety](Hooks-and-Scanning.md#cleanup--safety), [Stopping a mod](Callback-Timeouts.md).

### 54. is_mod_enabled

```c
CrimsonModMenuIsModEnabledFn is_mod_enabled;
// typedef int (*CrimsonModMenuIsModEnabledFn)(const char* mod_id);
```

C++ wrapper: crimson::Mod::IsEnabled(), crimson::App::IsEnabled()

Purpose: Reports the player's stored enable choice for a mod. The host keeps that choice in its configuration, so a mod can ask before it registers.

Parameters: mod_id. An ID that is not registered yet still reports the stored choice, which lets a mod decide whether to install gameplay features at load time.

Returns: 1 for enabled, 0 for disabled, -1 for an invalid argument. An older host without the slot exposes a null pointer, so the call cannot be made; crimson::Mod::IsEnabled then reports an enabled mod, matching an older SDK that had no switch.

Ownership: the ID is read only for the duration of the call and nothing is retained. Safe on any thread while the host is loaded.

Example (C):

```c
static int ShouldInstallFeatures(const CrimsonModMenuApiV1* api) {
    if (!api) return 1;
    if (!CRIMSON_API_HAS(*api, is_mod_enabled)) return 1;   /* older host: treat as enabled */
    const int state = api->is_mod_enabled("example_mod");
    return state != 0;                                     /* -1 and 1 both install */
}
```

Example (C++):

```cpp
if (mod.IsEnabled()) {
    InstallGameplayHooks();   // false only when the player disabled the mod
}
```

See also: [Checking initial enabled state](Enabling-Mods.md#checking-initial-enabled-state), [What the host stops](Enabling-Mods.md#what-the-host-stops).

### 55. set_enabled_listener

```c
CrimsonModMenuSetEnabledListenerFn set_enabled_listener;
// typedef int (*CrimsonModMenuSetEnabledListenerFn)(const char* mod_id, CrimsonModEnabledChangedFn on_changed,
//                                                   void* user_data, uint32_t flags);
// typedef void (*CrimsonModEnabledChangedFn)(void* user_data, int enabled);
```

C++ wrapper: crimson::Mod::SetEnabledListener(fn, user_data, flags), crimson::App::OnEnabledChanged(callback, flags)

Purpose: Installs the callback that runs when the player switches the mod on or off. flags always carries the restart policy: CRIMSON_MOD_ENABLE_DEFAULT (0) or CRIMSON_MOD_ENABLE_REQUIRES_RESTART (1).

Parameters: mod_id must already be registered. A null on_changed clears the listener. flags must be 0 or CRIMSON_MOD_ENABLE_REQUIRES_RESTART; unknown flag bits are rejected. With CRIMSON_MOD_ENABLE_REQUIRES_RESTART the host only stores the choice and never calls the listener, because the change applies after a restart.

Returns: 1 on success, 0 when the mod does not exist, the ID is invalid or a flag is unknown. An older host without the slot returns nothing at all, and the wrapper reports false.

Ownership: user_data is passed back to on_changed unchanged. The callback runs on the host render thread outside registry locks and under the callback watchdog, so keep it short and never wait there; see [Callback Timeouts](Callback-Timeouts.md).

Example (C):

```c
static void OnEnabledChanged(void* user, int enabled) {
    *(int*)user = enabled;                     /* store the new state for worker threads */
}

static int WatchEnableState(CrimsonModMenuApiV1* api, int* state_out) {
    if (!CRIMSON_API_HAS(*api, set_enabled_listener)) return 0;
    return api->set_enabled_listener("example_mod", &OnEnabledChanged, state_out, CRIMSON_MOD_ENABLE_DEFAULT);
}
```

Example (C++):

```cpp
app.OnEnabledChanged([](bool enabled) { g_active.store(enabled); });
```

See also: [Runtime change listener and restart policy](Enabling-Mods.md#runtime-change-listener--restart-policy), [Callback timeouts](Callback-Timeouts.md).

### 125. register_mod_owned

```c
uint64_t (*register_mod_owned)(const CrimsonModRegistration* reg, uint64_t owner);
```

C++ wrapper: crimson::Mod::RegisterOwned(registration, owner), crimson::App::Start (used internally when the host supports it)

Purpose: Registers a mod exactly like register_mod but returns an ownership handle instead of a boolean, so several registrations can be tracked and one of them can be ended later without touching the others.

Parameters: the same CrimsonModRegistration rules as register_mod (exact struct_size, ABI version 1, zero reserved bytes). Pass owner as 0 to create a new registration; pass a previously returned handle to update that registration.

Returns: a non-zero owner handle on success and 0 on failure. An older host without the slot exposes a null pointer and the wrapper returns 0, so keep a register_mod path as the fallback.

Ownership: the handle belongs to the caller; the host keeps its own record next to the mod_id. A handle is only meaningful for the registration that created it.

Example (C):

```c
static uint64_t RegisterOwnedExample(CrimsonModMenuApiV1* api, uint64_t existing_owner) {
    if (!CRIMSON_API_HAS(*api, register_mod_owned)) return 0;
    CrimsonModRegistration reg = {0};
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.struct_size = sizeof(reg);
    reg.mod_id = "example_mod";
    reg.fallback_name = "Example Mod";
    return api->register_mod_owned(&reg, existing_owner);   /* 0 creates, non-zero updates */
}
```

Example (C++):

```cpp
const uint64_t owner = mod.RegisterOwned(reg);   // 0 on failure or unsupported host
```

See also: [Registration ownership](Registration.md#registration-ownership), [Capability checks](Versions.md#capability-checks).

### 126. unregister_mod_owned

```c
int (*unregister_mod_owned)(const char* mod_id, uint64_t owner);
```

C++ wrapper: crimson::Mod::UnregisterOwned(owner), crimson::App::Stop

Purpose: Ends one owned registration. It behaves like unregister_mod but also verifies the owner handle, so a stale handle cannot tear down a newer registration of the same mod_id.

Parameters: mod_id and the handle returned by register_mod_owned. A zero handle is always rejected, matching the host implementation.

Returns: 1 when the owned registration was removed, 0 when the handle does not match, the ID is invalid, or the host lacks the slot.

Ownership: no state is kept after a successful call; the handle becomes invalid. The same unload and callback-draining rules as unregister_mod apply.

Example (C):

```c
static int UnregisterOwnedExample(const CrimsonModMenuApiV1* api, uint64_t owner) {
    if (!api || !owner || !CRIMSON_API_HAS(*api, unregister_mod_owned)) return 0;
    return api->unregister_mod_owned("example_mod", owner);
}
```

Example (C++):

```cpp
if (owner) mod.UnregisterOwned(owner);
```

See also: [Registration ownership](Registration.md#registration-ownership).

## 2. Settings and controls

These slots describe controls and their metadata. They copy the strings they need, so descriptor arrays and labels may be locals. Item keys are only meaningful once the matching tab content was returned by get_tab_content; several operations also accept a key before the tab loads, which each section states. See [Settings](Settings.md), [Controls](Controls.md) and [Actions and Layout](Actions-and-Layout.md).

### 3. set_binding_filter

```c
int (*set_binding_filter)(const char* mod_id, const char* tab_key, const char* item_key, const CrimsonBindingFilter* filter);
```

C++ wrapper: crimson::Mod::SetBindingFilter(tab, item, filter), ItemBuilder::BindingFilter(...)

Purpose: Restricts what a KEYBIND or GAMEPAD_BIND control may record, by category bits and by explicit allow and deny lists.

Parameters: CrimsonBindingFilter with struct_size set, a categories mask of CrimsonBindingCategory bits (CRIMSON_BIND_KEYBOARD is 0x3f, CRIMSON_BIND_ALL is 0xff), and optional allow_codes and deny_codes arrays with their counts. Keyboard and mouse arrays use Win32 virtual key codes. Gamepad arrays use individual bits from CRIMSON_GAMEPAD_BINDING_MASK, including trigger bits 16 and 17 and CRIMSON_GAMEPAD_TOUCHPAD at bit 18. Every member of a controller chord must pass the category, allow and deny checks. Deny entries win over allow entries, and an empty allow list means anything the categories permit. A null filter removes an earlier restriction. Keyboard chords are filtered by their main key; Esc, Delete and Back stay reserved for capture. A null or empty tab_key makes the filter an item policy that applies across tabs.

Returns: 1 when the filter is stored or removed, and 0 for an invalid mod, tab or item identity, an unknown mod, a malformed descriptor, unsupported category bits, a count above 256, or a positive count with a null array. This slot sits inside the mandatory 200 byte prefix, so every version 1 host provides it.

Ownership: both code lists are copied before the call returns, so local arrays are fine.

Example (C):

```c
static int RestrictShortcut(CrimsonModMenuApiV1* api) {
    static const uint32_t reserved[] = { VK_F5 };            /* keep the menu toggle free */
    CrimsonBindingFilter filter = { sizeof(filter), CRIMSON_BIND_FUNCTION, NULL, 0, reserved, 1 };
    if (!CRIMSON_API_HAS(*api, set_binding_filter)) return 0;
    return api->set_binding_filter("example_mod", "tab_general", "General.DemoHotkey", &filter);
}
```

Example (C++):

```cpp
static const uint32_t reserved[] = { VK_F5 };
CrimsonBindingFilter filter{sizeof(filter), CRIMSON_BIND_FUNCTION, nullptr, 0, reserved, 1};
mod.SetBindingFilter("tab_general", "General.DemoHotkey", &filter);
```

See also: [Category filtering](Bindings.md#category-filtering), [Allow and deny code lists](Bindings.md#allow--deny-code-lists), [Removing and scoping filters](Bindings.md#removing--scoping-filters).

### 21. set_item_callbacks

```c
int (*set_item_callbacks)(const char* mod_id, const char* item_key, const CrimsonItemCallbacks* callbacks);
```

C++ wrapper: crimson::Mod::SetItemCallbacks(item, callbacks), ItemBuilder::OnClick(...)

Purpose: Attaches a click handler and an activation handler to one item key, independently of the registration's shared callbacks and with its own user pointers.

Parameters: CrimsonItemCallbacks with on_button plus button_user_data and on_activated plus activated_user_data. Both handlers are optional. A null callbacks pointer removes both. The registration callback signatures differ: these receive mod_id, item_key and mod_id, tab_key, item_key respectively.

Returns: 1 when stored, 0 for an unknown mod or item key. Inside the base prefix on every version 1 host.

Ownership: the descriptor is copied; the function pointers and user data must stay valid while they are installed, and the callbacks run on the render thread.

Example (C):

```c
static void OnResetClicked(const char* mod_id, const char* item_key, void* user) {
    (void)mod_id; (void)item_key; *(int*)user += 1;
}

static int BindResetButton(CrimsonModMenuApiV1* api, int* counter) {
    CrimsonItemCallbacks callbacks = { &OnResetClicked, counter, NULL, NULL };
    if (!CRIMSON_API_HAS(*api, set_item_callbacks)) return 0;
    return api->set_item_callbacks("example_mod", "General.ResetAll", &callbacks);
}
```

Example (C++):

```cpp
CrimsonItemCallbacks callbacks{&OnResetClicked, &counter, nullptr, nullptr};
mod.SetItemCallbacks("General.ResetAll", &callbacks);
```

See also: [Event callbacks and independent item handlers](Registration.md#event-callbacks--independent-item-handlers), [Button](Controls.md#button-4).

### 25. set_tab_actions

```c
CrimsonModMenuSetTabActionsFn set_tab_actions;
// typedef int (*CrimsonModMenuSetTabActionsFn)(const char*, const char*, const CrimsonTabAction*, uint32_t);
```

C++ wrapper: crimson::Mod::SetTabActions(tab, actions, count), TabBuilder::Action(...)

Purpose: Publishes up to four page actions for one tab. Pressing an action calls the registration's on_button_clicked with the action key.

Parameters: mod_id, tab_key, an array of CrimsonTabAction and a count of at most four. Each action has key, label, keyboard_vk, gamepad_button and an enabled flag; give at least one input. Labels are copied, so a count of 0 clears the list. A null array with a positive count is rejected. An action fires on_button_clicked. The controller shortcut accepts one face, shoulder, stick press, Start, Back or CRIMSON_GAMEPAD_TOUCHPAD button. Directions, triggers, multiple bits and reserved bits are rejected.

Returns: 1 when stored or cleared, and 0 for an invalid mod or tab identity, an unknown mod, more than four entries, a null array with a positive count, a malformed action, a duplicate key or binding, or a reserved input. A rejected call preserves the previous list. Older hosts without the slot have no page actions, so the wrapper returns false and the tab simply shows none.

Ownership: the host copies the keys and labels before returning; the array may be local.

Example (C):

```c
static int PublishActions(CrimsonModMenuApiV1* api) {
    CrimsonTabAction actions[1] = {0};
    actions[0].key = "refresh";
    actions[0].label = "Refresh";
    actions[0].keyboard_vk = 'R';
    actions[0].gamepad_button = 0x4000;   /* XINPUT_GAMEPAD_Y */
    actions[0].enabled = 1;
    if (!CRIMSON_API_HAS(*api, set_tab_actions)) return 0;
    return api->set_tab_actions("example_mod", "tab_general", actions, 1);
}
```

Example (C++):

```cpp
const CrimsonTabAction actions[] = { {"refresh", "Refresh", 'R', 0x4000, 1} };
mod.SetTabActions("tab_general", actions, 1);
```

See also: [Page actions](Actions-and-Layout.md#page-actions), [Button click callback](Registration.md#event-callbacks--independent-item-handlers).

### 26. set_tab_managed

```c
CrimsonModMenuSetTabManagedFn set_tab_managed;
// typedef int (*CrimsonModMenuSetTabManagedFn)(const char*, const char*, int);
```

C++ wrapper: crimson::Mod::SetTabManaged(tab, managed), TabBuilder::Managed(bool)

Purpose: Marks one tab as owned by the mod. The host then keeps those values out of its dirty state and out of on_save_config snapshots, because the mod saves and confirms them itself.

Parameters: mod_id, tab_key and a managed flag, non-zero for mod-managed. A managed tab does not participate in discard-to-saved restoration.

Returns: 1 when stored, 0 for a null mod or tab or an unknown mod. On a host without the slot the wrapper returns false and the tab stays host-managed.

Ownership: only the strings are read, and they are copied. The flag lives until the mod unregisters or sets it again.

Example (C):

```c
static int MakeTabManaged(CrimsonModMenuApiV1* api) {
    if (!CRIMSON_API_HAS(*api, set_tab_managed)) return 0;
    return api->set_tab_managed("example_mod", "tab_gallery", 1);
}
```

Example (C++):

```cpp
app.Tab("Gallery", "Gallery").Managed(true)
   .Section("Items", "Items")
   .Toggle("Show", "Show grid", true);
```

See also: [Tabs managed by the mod](Actions-and-Layout.md#tabs-managed-by-the-mod), [Saving and host persistence](Settings.md#saving--host-persistence).

### 27. set_item_presentation

```c
CrimsonModMenuSetItemPresentationFn set_item_presentation;
// typedef int (*CrimsonModMenuSetItemPresentationFn)(const char*, const char*, const char*, uint32_t);
```

C++ wrapper: crimson::Mod::SetItemPresentation(tab, item, flags), ItemBuilder::Presentation(flags)

Purpose: Reshapes one row's layout without changing its value or the registration layout: a full-width action row, a description below the title, or a reserved icon column.

Parameters: mod_id, tab_key, item_key and a mask of CrimsonItemPresentation: CRIMSON_PRESENTATION_ACTION_ROW (1), CRIMSON_PRESENTATION_DESCRIPTION_BELOW (2) and CRIMSON_PRESENTATION_RESERVE_ICON_SPACE (4). CRIMSON_PRESENTATION_DEFAULT (0) restores the normal row.

Returns: 1 when stored, 0 for a null argument or an unknown mod. Hosts without the slot render the default row, and the wrapper reports false.

Ownership: keys are copied. The flags survive content refreshes, so republish them when you replace a tab's items if the host rebuilds them.

Example (C):

```c
static int StyleActionRow(CrimsonModMenuApiV1* api) {
    if (!CRIMSON_API_HAS(*api, set_item_presentation)) return 0;
    return api->set_item_presentation("example_mod", "tab_general", "General.ResetAll",
                                      CRIMSON_PRESENTATION_ACTION_ROW | CRIMSON_PRESENTATION_DESCRIPTION_BELOW);
}
```

Example (C++):

```cpp
app.Tab("Main", "Main").Section("Core", "Core")
   .Button("ResetAll", "Reset everything", "Reset", [] { /* ... */ })
   .Presentation(CRIMSON_PRESENTATION_ACTION_ROW | CRIMSON_PRESENTATION_DESCRIPTION_BELOW);
```

See also: [Wide action rows and descriptions](Actions-and-Layout.md#wide-action-rows--descriptions), [Leading row icons](Actions-and-Layout.md#leading-row-icons).

### 28. set_item_icon

```c
CrimsonModMenuSetItemIconFn set_item_icon;
// typedef int (*CrimsonModMenuSetItemIconFn)(const char*, const char*, const char*, const CrimsonItemIcon*);
```

C++ wrapper: crimson::Mod::SetItemIcon(tab, item, icon), ItemBuilder::Icon(...)

Purpose: Attaches an RGBA8 icon to an ordinary setting row, or clears it.

Parameters: CrimsonItemIcon with struct_size equal to sizeof(CrimsonItemIcon), width and height each 1 to 256, stride_bytes at least width * 4, byte_count covering the last row, and pixels_rgba8 pointing at top-down, straight (non-premultiplied) pixels. A null descriptor clears the icon.

Returns: 1 when stored, 0 for a null argument, an unknown mod or a descriptor that fails the bounds above. Older hosts draw the row without an icon; the wrapper reports false.

Ownership: the host copies the pixels before returning, so the pixel buffer, its struct_size-checked descriptor and any local array may be released immediately.

Example (C):

```c
static int AttachIcon(CrimsonModMenuApiV1* api, const uint8_t* rgba, uint32_t w, uint32_t h) {
    CrimsonItemIcon icon = {0};
    icon.struct_size = sizeof(icon);
    icon.width = w; icon.height = h; icon.stride_bytes = w * 4;
    icon.pixels_rgba8 = rgba; icon.byte_count = (uint64_t)w * 4 * h;
    if (!CRIMSON_API_HAS(*api, set_item_icon)) return 0;
    return api->set_item_icon("example_mod", "tab_general", "General.DemoEnabled", &icon);
}
```

Example (C++):

```cpp
CrimsonItemIcon icon{sizeof(icon), 32, 32, 128, pixels, 32ull * 128};
mod.SetItemIcon("tab_general", "General.DemoEnabled", &icon);
mod.SetItemIcon("tab_general", "General.DemoEnabled", nullptr);   // clear
```

See also: [Leading row icons](Actions-and-Layout.md#leading-row-icons), [set_item_function_icon](#122-set_item_function_icon).

### 48. set_item_tooltip

```c
CrimsonModMenuSetItemTooltipFn set_item_tooltip;
// typedef int (*CrimsonModMenuSetItemTooltipFn)(const char*, const char*, const char*, const char*);
```

C++ wrapper: crimson::Mod::SetItemTooltip(tab, item, text), ItemBuilder::Tooltip(...), ItemBuilder::LocalizedTooltip(...)

Purpose: Sets the hover tooltip of one setting row. Tooltips are longer than the row's description and are shown by the host in its own tooltip surface.

Parameters: mod_id, tab_key, item_key and UTF-8 text of at most CRIMSON_ITEM_TOOLTIP_MAX_BYTES (1024) bytes. A null pointer or empty string clears the tooltip. Each mod may keep at most CRIMSON_ITEM_TOOLTIP_MAX_COUNT (4096) tooltips.

Returns: 1 when stored, 0 for a null argument, oversized text or an unknown mod. On a host without the slot the row has no tooltip and the wrapper reports false.

Ownership: the text is copied before returning. Tooltips survive content refreshes and language switches, so republish them in the new language when the menu language changes.

Example (C):

```c
static int SetDemoTooltip(CrimsonModMenuApiV1* api, const char* text) {
    if (!CRIMSON_API_HAS(*api, set_item_tooltip)) return 0;
    return api->set_item_tooltip("example_mod", "tab_general", "General.DemoEnabled", text);
}
```

Example (C++):

```cpp
app.Tab("Main", "Main").Section("Core", "Core")
   .Toggle("DemoEnabled", "Show demo overlay", true)
   .Tooltip("Shows a demo info panel on the game screen.");
```

See also: [Setting and clearing a tooltip](Tooltips.md#setting--clearing-a-tooltip), [Languages and dynamic updates](Tooltips.md#languages--dynamic-updates).

### 50. set_item_radial

```c
CrimsonModMenuSetItemRadialFn set_item_radial;
// typedef int (*CrimsonModMenuSetItemRadialFn)(const char*, const char*, const char*, uint32_t);
```

C++ wrapper: crimson::Mod::SetItemRadial(tab, item, flags), ItemBuilder::Radial(flags)

Purpose: Declares where one control appears: in the menu only, in the radial quick menu only, in both, or pinned first in the wheel.

Parameters: a mask of CrimsonItemRadialFlags: CRIMSON_RADIAL_HIDE (1, menu only), CRIMSON_RADIAL_PIN (2), CRIMSON_RADIAL_ONLY (4, wheel only). CRIMSON_RADIAL_DEFAULT (0) restores the default of menu plus wheel. HIDE and ONLY are mutually exclusive; controls that the wheel cannot host keep their menu entry. Flags may be set before the item loads and survive content refreshes.

Returns: 1 when stored, 0 for a null argument, invalid flag bits, or an older host that does not know the requested flag. Use set_item_radial_options for the newer, structured form.

Ownership: keys are copied before returning.

Example (C):

```c
static int ConfigurePlacement(CrimsonModMenuApiV1* api) {
    if (!CRIMSON_API_HAS(*api, set_item_radial)) return 0;
    if (!api->set_item_radial("example_mod", "tab_general", "General.Preset", CRIMSON_RADIAL_ONLY)) return 0;
    return api->set_item_radial("example_mod", "tab_general", "General.ResetAll", CRIMSON_RADIAL_HIDE);
}
```

Example (C++):

```cpp
app.Tab("Main", "Main").Section("Core", "Core")
   .Toggle("Enabled", "Enabled", true).Radial(CRIMSON_RADIAL_DEFAULT)
   .Button("ResetAll", "Reset", "Reset", [] { /* ... */ }).Radial(CRIMSON_RADIAL_HIDE);
```

See also: [Placement flags for mod authors](Radial-Menu.md#placement-flags-for-mod-authors), [Eligible controls](Radial-Menu.md#eligible-controls).

### 57. set_item_radial_options

```c
CrimsonModMenuSetItemRadialOptionsFn set_item_radial_options;
// typedef int (*CrimsonModMenuSetItemRadialOptionsFn)(const char* mod_id, const char* tab_key,
//     const char* item_key, const CrimsonRadialItemOptions* options);
```

C++ wrapper: crimson::Mod::SetItemRadialOptions(tab, item, options), SetItemRadialToggle(...), SetItemRadialMultiState(...), ItemBuilder::RadialToggle(...), ItemBuilder::RadialMultiState(...)

Purpose: The structured form of set_item_radial. It sets placement flags and converts a button or keybind control into an ON/OFF switch or a multi-state switch on the wheel.

Parameters: CrimsonRadialItemOptions with struct_size, flags (see slot 50), state_mode (CRIMSON_RADIAL_STATE_NONE, TOGGLE or MULTI), states and state_count, active_state and is_active. MULTI needs at least one state label; TOGGLE accepts 0 or 2 labels that override the off and on text. active_state is 0..state_count-1 for MULTI and 0 or non-zero for TOGGLE. is_active is -1 for automatic highlight, 0 for off and 1 for on. A null options pointer resets the item to its defaults.

Returns: 1 when stored, 0 for a null argument, inconsistent state counts or an unknown mod. Hosts without the slot keep the previous placement and the wrapper reports false.

Ownership: the option structure and the state labels are copied before returning.

Example (C):

```c
static int MakeWheelToggle(CrimsonModMenuApiV1* api) {
    CrimsonRadialItemOptions opts = {0};
    opts.struct_size = sizeof(opts);
    opts.flags = CRIMSON_RADIAL_DEFAULT;
    opts.state_mode = CRIMSON_RADIAL_STATE_TOGGLE;
    opts.active_state = 1;      /* the toggle starts on */
    opts.is_active = -1;        /* highlight follows active_state */
    if (!CRIMSON_API_HAS(*api, set_item_radial_options)) return 0;
    return api->set_item_radial_options("example_mod", "tab_general", "General.DemoEnabled", &opts);
}
```

Example (C++):

```cpp
mod.SetItemRadialToggle("tab_general", "General.DemoEnabled", true, CRIMSON_RADIAL_DEFAULT, "Off", "On");
```

See also: [Stateful buttons and live updates](Radial-Menu.md#stateful-buttons--live-updates), [Saving](Radial-Menu.md#saving).

### 58. set_item_radial_state

```c
CrimsonModMenuSetItemRadialStateFn set_item_radial_state;
// typedef int (*CrimsonModMenuSetItemRadialStateFn)(const char* mod_id, const char* tab_key,
//     const char* item_key, const CrimsonRadialItemState* state);
```

C++ wrapper: crimson::Mod::SetItemRadialState(tab, item, state), SetItemRadialToggleState(...), SetItemRadialMultiStateIndex(...), App::UpdateRadialToggle(...), App::UpdateRadialMultiState(...)

Purpose: Pushes the runtime state of a wheel item: which state is active, an optional highlight override and an optional status label. It never rebuilds tabs and may be called from any thread.

Parameters: CrimsonRadialItemState with struct_size, active_state, is_active (-1 automatic, 0 off, 1 on) and an optional status_text that replaces the state label for one update; a null status_text keeps the configured labels.

Returns: 1 when accepted, 0 for a null argument, an unknown item or an unknown mod. On a host without the slot the wheel keeps the last state it rendered.

Ownership: status_text is copied before returning, so a stack buffer is fine. The call is thread-safe and is the preferred way to mirror gameplay state such as "recording" into the wheel.

Example (C):

```c
static int PushWheelState(CrimsonModMenuApiV1* api, int32_t state_index, const char* label) {
    CrimsonRadialItemState state = {0};
    state.struct_size = sizeof(state);
    state.active_state = state_index;
    state.is_active = -1;
    state.status_text = label;
    if (!CRIMSON_API_HAS(*api, set_item_radial_state)) return 0;
    return api->set_item_radial_state("example_mod", "tab_general", "General.Mode", &state);
}
```

Example (C++):

```cpp
mod.SetItemRadialMultiStateIndex("tab_general", "General.Mode", 2, -1, "Boost");
```

See also: [Stateful buttons and live updates](Radial-Menu.md#stateful-buttons--live-updates), [Concurrent state](Safety.md#concurrent-state).

### 121. set_mod_key_hints

```c
CrimsonModMenuSetKeyHintsFn set_mod_key_hints;
// typedef int (*CrimsonModMenuSetKeyHintsFn)(const char*, const CrimsonKeyHint*, uint32_t);
```

C++ wrapper: crimson::Mod::SetKeyHints(std::vector<KeyHint>), Mod::ClearKeyHints(), App::SetKeyHints(...)

Purpose: Publishes the key hints the host draws in the footer of this mod's own third-level page, in publication order, followed by one native Back guide for the current input device.

Parameters: mod_id, an array of CrimsonKeyHint and a count of at most CRIMSON_KEY_HINT_MAX_COUNT (8). Each hint has a stable unique key, a localized label of 1 to CRIMSON_KEY_HINT_MAX_LABEL_BYTES (256) bytes and at least one of keyboard_vk or gamepad_button. Keyboard hints accept one virtual key code or up to four codes packed with CRIMSON_KEY_HINT_PACK_VK2, CRIMSON_KEY_HINT_PACK_VK3 or CRIMSON_KEY_HINT_PACK_VK4; the first packed byte must be nonzero. Gamepad hints can combine individual button bits from CRIMSON_GAMEPAD_BINDING_MASK, including CRIMSON_GAMEPAD_TOUCHPAD. Up to four supported icons appear in [binding order](Bindings.md#playstation-buttons), and unsupported bits are omitted from the drawing. A repeated identifier or binding is rejected. A zero count clears every hint. A null array with a positive count is rejected and preserves the previous list.

Returns: 1 when published or cleared, and 0 for an invalid mod identity, an unknown mod, too many hints, a null array with a positive count, an invalid key or label, a missing input, a zero first keyboard byte, or a duplicate key or binding. A rejected call preserves the previous list. Hosts without the slot show only the native Back guide, and the wrapper reports false.

Ownership: the labels and keys are copied before returning. Hints are omitted while the mod is disabled and are removed when the mod unregisters.

Example (C):

```c
static int PublishHints(CrimsonModMenuApiV1* api) {
    CrimsonKeyHint hints[2] = {0};
    hints[0].key = "move";  hints[0].label = "Move";  hints[0].keyboard_vk = VK_UP;   hints[0].gamepad_button = 0x0001;
    hints[1].key = "pick";  hints[1].label = "Pick";  hints[1].keyboard_vk = VK_RETURN; hints[1].gamepad_button = 0x1000;
    if (!CRIMSON_API_HAS(*api, set_mod_key_hints)) return 0;
    return api->set_mod_key_hints("example_mod", hints, 2);
}
```

Example (C++):

```cpp
std::vector<crimson::KeyHint> hints = {
    {"move", "Move", VK_UP, 0x0001},
    {"pick", "Pick", VK_RETURN, 0x1000},
};
mod.SetKeyHints(hints);
```

See also: [Key hints](Actions-and-Layout.md#key-hints), [Transparent third-level pages](Pages.md#transparent-third-level-pages).

### 122. set_item_function_icon

```c
int (*set_item_function_icon)(const char* mod_id, const char* tab_key, const char* item_key, CrimsonFunctionIcon icon);
```

C++ wrapper: crimson::Mod::SetItemFunctionIcon(tab, item, icon), App::SetItemFunctionIcon(tab, item, icon)

Purpose: Uses one of the menu's built-in glyphs on a row instead of a custom image. CRIMSON_FUNCTION_ICON_NONE (0) clears the icon.

Parameters: mod_id, tab_key, item_key and a CrimsonFunctionIcon value: NONE, BACK, FORWARD, CONFIRM, CANCEL, FILE, KEYBOARD or CLEAR.

Returns: 1 when stored, 0 for a null argument or an unknown mod. Hosts without the slot draw no icon, and the wrapper reports false.

Ownership: only strings are read, and they are copied. The glyph itself belongs to the host, so there is nothing to release.

Example (C):

```c
static int MarkFileRow(CrimsonModMenuApiV1* api) {
    if (!CRIMSON_API_HAS(*api, set_item_function_icon)) return 0;
    return api->set_item_function_icon("example_mod", "tab_general", "General.ExportPath", CRIMSON_FUNCTION_ICON_FILE);
}
```

Example (C++):

```cpp
// App::SetItemFunctionIcon keeps the C enum, so one built-in glyph per row.
app.SetItemFunctionIcon("tab_general", "General.ExportPath", CRIMSON_FUNCTION_ICON_FILE);
```

See also: [Leading row icons](Actions-and-Layout.md#leading-row-icons), [set_item_icon](#28-set_item_icon).

## 3. Values and layout

These slots change what a loaded tab shows: values inside items, whole tab bodies, section visibility, cache invalidation, table cell colours and scroll position. Every one of them acts on a tab that the host already asked for through get_tab_content, and every one is inside the original 200 byte prefix except scroll_tab and get_tab_scroll. See [Updates](Updates.md).

### 4. update_item

```c
int (*update_item)(const char* mod_id, const char* tab_key, const char* item_key, const CrimsonModSettingItem* new_item);
```

C++ wrapper: crimson::Mod::UpdateItem(tab, item, target_key), App::SetBool, App::SetInt, App::SetFloat, App::SetString, App::SetColor, App::UpdateProgressBar, App::UpdateStatusBadge, App::UpdateTable

Purpose: Replaces one item descriptor in a loaded tab, which is how a mod pushes a new value, a new title or new table rows without rebuilding the tab.

Parameters: mod_id, tab_key, the key of the item to replace and a complete CrimsonModSettingItem. The new descriptor keeps its key, title, description, control_type, default_value, current_value, constraints, read_only, hidden and the restart flag. Item caps are per tab: CRIMSON_TAB_MAX_ITEMS (16384) items, and a table row cap of CRIMSON_TABLE_MAX_ROWS (16384) with at most CRIMSON_TABLE_MAX_COLUMNS (8) columns. crimson::Mod::UpdateItem uses new_item.key unless a target_key is passed.

Returns: 1 when the item was replaced, 0 when the tab or item is not loaded, an argument is null or a cap is exceeded. Every version 1 host provides this slot.

Ownership: the descriptor and the strings and arrays inside it (options, table headers, table cells, format and placeholder strings) must stay valid only for the call; the host takes what it needs before returning. Republish after a refresh rather than keeping a pointer to your own storage.

Example (C):

```c
static int SetDemoTitle(CrimsonModMenuApiV1* api, CrimsonModSettingItem* live_item) {
    live_item->title = "Demo overlay enabled (updated)";
    live_item->current_value.type = CRIMSON_VALUE_BOOL;
    live_item->current_value.bool_val = 1;
    if (!CRIMSON_API_HAS(*api, update_item)) return 0;
    return api->update_item("example_mod", "tab_general", "General.DemoEnabled", live_item);
}
```

Example (C++):

```cpp
app.SetBool("tab_general", "General.DemoEnabled", true);        // writes the value and refreshes the row
mod.UpdateItem("tab_general", crimson::Toggle("General.DemoEnabled", "Demo overlay enabled", true, "New description"));
```

See also: [update_item](Updates.md#update_item), [Table](Controls.md#table-21), [Settings that require a restart](Settings.md#settings-that-require-a-restart).

### 12. update_tab_content

```c
int (*update_tab_content)(const char* mod_id, const char* tab_key, const CrimsonModTabContent* new_content);
```

C++ wrapper: crimson::Mod::SetTabContent(tab, content)

Purpose: Replaces the complete section and item list of a tab that the host already knows, which is how a mod swaps a generated list of rows in one call.

Parameters: mod_id, tab_key and a CrimsonModTabContent with sections and section_count. A populated descriptor replaces the tab's content; a null descriptor invalidates the loaded content so the host queries get_tab_content again. If the tab list has not exposed the tab yet, the request is accepted but the next normal query still supplies the content, so keep the authoritative list in mod state.

Returns: 1 when accepted, 0 for a null mod or tab key, or an unknown mod. Every version 1 host provides this slot.

Ownership: the header documents deep copying for the host's own callbacks, not for this push call. Keep the sections, items and their strings valid until the call returns, and prefer static storage when you republish after every change.

Example (C):

```c
static int ReplaceTab(CrimsonModMenuApiV1* api, const CrimsonModTabContent* content) {
    if (!CRIMSON_API_HAS(*api, update_tab_content)) return 0;
    return api->update_tab_content("example_mod", "tab_status", content);
}
```

Example (C++):

```cpp
mod.SetTabContent("tab_status", &content);   // or nullptr to force a fresh get_tab_content query
```

See also: [update_tab_content](Updates.md#update_tab_content), [Tabs and sections](Settings.md#tabs--sections).

### 13. set_section_visible

```c
int (*set_section_visible)(const char* mod_id, const char* tab_key, const char* section_key, int visible);
```

C++ wrapper: crimson::Mod::SetSectionVisible(tab, section, visible), App::SetSectionVisible(tab, section, visible)

Purpose: Shows or hides one section of an already loaded tab, for example to reveal advanced rows when a toggle is on.

Parameters: mod_id, tab_key, section_key and visible (non-zero shows, zero hides). A null or empty tab_key applies the change to matching section keys across the mod's loaded tabs.

Returns: 1 when a loaded section was updated, 0 when nothing matched or the mod is unknown. Every version 1 host provides this slot.

Ownership: keys are copied. The visibility applies to loaded content only, so set it again after you rebuild the tab.

Example (C):

```c
static int RevealAdvanced(CrimsonModMenuApiV1* api, int show) {
    if (!CRIMSON_API_HAS(*api, set_section_visible)) return 0;
    return api->set_section_visible("example_mod", "tab_general", "sec_advanced", show);
}
```

Example (C++):

```cpp
app.SetSectionVisible("tab_general", "sec_advanced", g_show_advanced.load());
```

See also: [set_section_visible](Updates.md#set_section_visible), [Change events](Settings.md#change-events).

### 20. refresh

```c
int (*refresh)(const char* mod_id, const char* tab_key, CrimsonRefreshScope scope);
```

C++ wrapper: crimson::Mod::Refresh(tab, scope), crimson::Client::RefreshMods(), App::Refresh(tab)

Purpose: Invalidates cached content so the host asks the mod again the next time it needs that content. Nothing is re-queried inside the call.

Parameters: a CrimsonRefreshScope: CRIMSON_REFRESH_MOD_LIST (0) rebuilds the whole mod list and requires both IDs to be empty, CRIMSON_REFRESH_MOD (1) refreshes all tabs of mod_id and requires an empty tab_key, CRIMSON_REFRESH_TABS (2) re-queries the tab list and requires an empty tab_key, and CRIMSON_REFRESH_TAB (3) refreshes one tab and requires a non-empty tab_key. crimson::Mod::Refresh promotes a tab argument with the default scope to CRIMSON_REFRESH_TAB.

Returns: 1 when the cache was invalidated, 0 for a scope and argument combination the host rejects or an unknown mod. Every version 1 host provides this slot.

Ownership: nothing is retained; only strings are read for the call.

Example (C):

```c
static int RefreshOneTab(CrimsonModMenuApiV1* api) {
    if (!CRIMSON_API_HAS(*api, refresh)) return 0;
    return api->refresh("example_mod", "tab_general", CRIMSON_REFRESH_TAB);
}
```

Example (C++):

```cpp
mod.Refresh("tab_general");     // CRIMSON_REFRESH_TAB
client.RefreshMods();           // CRIMSON_REFRESH_MOD_LIST, no mod id
```

See also: [refresh](Updates.md#refresh), [Choosing an operation](Updates.md#choosing-an-operation).

### 29. set_table_cell_styles

```c
CrimsonModMenuSetTableCellStylesFn set_table_cell_styles;
// typedef int (*CrimsonModMenuSetTableCellStylesFn)(const char* mod_id, const char* tab_key,
//     const char* item_key, const CrimsonTableCellStyle* styles, uint32_t count);
```

C++ wrapper: crimson::Mod::SetTableCellStyles(tab, item, styles, count), App::SetTableCellStyles(...), ItemBuilder::CellStyles(...)

Purpose: Colours individual cells of a CRIMSON_CONTROL_TABLE row by zero-based row and column index.

Parameters: CrimsonTableCellStyle entries with row, column and text_color. Coordinates must fit the public table limits; positions outside the current table are ignored and the last duplicate coordinate wins. A colour with alpha 0 keeps the theme text colour. A count of 0 clears the style list.

Returns: 1 when stored, 0 for a null argument or an unknown mod. Hosts without the slot render the plain table and the wrapper reports false.

Ownership: the style array is copied. Styles may be set before the tab loads, survive refreshes and are released when the mod unregisters.

Example (C):

```c
static int ColourErrorCell(CrimsonModMenuApiV1* api) {
    CrimsonTableCellStyle style = {0};
    style.row = 0; style.column = 1;
    style.text_color.r = 209; style.text_color.g = 77; style.text_color.b = 69; style.text_color.a = 255;
    if (!CRIMSON_API_HAS(*api, set_table_cell_styles)) return 0;
    return api->set_table_cell_styles("example_mod", "tab_status", "Status.Table", &style, 1);
}
```

Example (C++):

```cpp
CrimsonTableCellStyle styles[] = { {0, 1, {209, 77, 69, 255}} };
mod.SetTableCellStyles("tab_status", "Status.Table", styles, 1);
app.SetTableCellStyles("tab_status", "Status.Table", {});   // clear
```

See also: [Table](Controls.md#table-21), [Table](Controls.md#table-21).

### 59. scroll_tab

```c
CrimsonModMenuScrollTabFn scroll_tab;
// typedef int (*CrimsonModMenuScrollTabFn)(const char* mod_id, const char* tab_key, CrimsonTabScrollMode mode, float offset);
```

C++ wrapper: crimson::Mod::ScrollTab(tab, mode, offset), App::ScrollTab(tab, mode, offset)

Purpose: Positions a long tab's scroll offset or makes it follow new content, so a log or metric list can stay pinned to the bottom.

Parameters: CrimsonTabScrollMode: CRIMSON_SCROLL_OFFSET (0) with a finite non-negative offset in menu design units, CRIMSON_SCROLL_BOTTOM (1) to jump to the end, CRIMSON_SCROLL_FOLLOW_BOTTOM (2) to follow new content from the first display or while already at the bottom, and CRIMSON_SCROLL_STOP_FOLLOWING (3) to keep the current position. Modes other than OFFSET ignore offset. Scrolling upward pauses following and returning to the bottom resumes it. The last positioning request for a tab wins.

Returns: 1 when the request is accepted, 0 for an invalid mode, a non-finite or negative offset with OFFSET, an unknown mod or an unknown tab. Workers and callbacks may call it; a hidden tab applies the request on its next display. Hosts without the slot leave scrolling to the player, and the wrapper reports false.

Ownership: nothing is retained. Unregistering the mod clears any pending request.

Example (C):

```c
static int PinLogToBottom(CrimsonModMenuApiV1* api) {
    if (!CRIMSON_API_HAS(*api, scroll_tab)) return 0;
    return api->scroll_tab("example_mod", "tab_log", CRIMSON_SCROLL_FOLLOW_BOTTOM, 0.0f);
}
```

Example (C++):

```cpp
app.ScrollTab("tab_log", CRIMSON_SCROLL_FOLLOW_BOTTOM);
app.ScrollTab("tab_log", CRIMSON_SCROLL_OFFSET, 120.0f);
```

See also: [Scroll helpers](Updates.md#scroll-helpers), [get_tab_scroll](#60-get_tab_scroll).

### 60. get_tab_scroll

```c
CrimsonModMenuGetTabScrollFn get_tab_scroll;
// typedef int (*CrimsonModMenuGetTabScrollFn)(const char* mod_id, const char* tab_key, CrimsonTabScrollState* state);
```

C++ wrapper: crimson::Mod::GetTabScroll(tab, state), App::GetTabScroll(tab, state)

Purpose: Returns the most recent layout state of one tab: its scroll offset, maximum offset, viewport height in rows, and whether it is visible, at the bottom or following content.

Parameters: a writable CrimsonTabScrollState whose struct_size the caller must set before the call. The host fills offset, maximum, viewport, visible, at_bottom, following and initialized.

Returns: 1 with the latest state, 0 for a null argument, a missing struct_size, an unknown mod or a tab that has never been laid out. Hosts without the slot cannot answer, and the wrapper reports false.

Ownership: the caller owns the structure; the host copies values into it and keeps no pointer.

Example (C):

```c
static int ReadLogScroll(CrimsonModMenuApiV1* api, float* out_offset) {
    CrimsonTabScrollState state = {0};
    state.struct_size = sizeof(state);
    if (!CRIMSON_API_HAS(*api, get_tab_scroll)) return 0;
    if (!api->get_tab_scroll("example_mod", "tab_log", &state)) return 0;
    *out_offset = state.offset;
    return state.at_bottom ? 2 : 1;
}
```

Example (C++):

```cpp
CrimsonTabScrollState state{};
if (mod.GetTabScroll("tab_log", state) && state.at_bottom) {
    // the player is reading the newest lines
}
```

See also: [Scroll helpers](Updates.md#scroll-helpers), [scroll_tab](#59-scroll_tab).

## 4. Text editors

Editor handles are host objects. Create, draw, read and destroy them on the render thread while the host is loaded, normally inside a custom page or custom row callback. Values and lifecycle match [Text and Editors](Text.md#editor-operations--lifecycle); the render requirement is described in [Safety](Safety.md#render-thread-requirements).

### 5. create_text_editor

```c
CrimsonTextEditorHandle (*create_text_editor)(const char* initial_utf8, uint32_t max_bytes, int multiline);
```

C++ wrapper: crimson::TextEditor(const Client&, const char* initial, uint32_t max_bytes, bool multiline)

Purpose: Creates an editable field backed by a handle: initial text, a UTF-8 byte budget and single-line or multiline behaviour. The host supplies selection, clipboard, undo, IME composition and scrolling.

Parameters: initial_utf8 (null means empty), max_bytes as the UTF-8 byte cap for the input, and multiline (0 for single-line where Enter or Tab confirms, non-zero for multiline where Ctrl+Enter confirms). The C++ crimson::TextEditor default is 4096 bytes and single-line. The header does not publish a maximum for max_bytes; the input-dialog limits (128, 4096, up to 131072) do not apply to editors, so treat any large value with care on an older host.

Returns: a non-zero CrimsonTextEditorHandle, or 0 when creation fails. Every version 1 host provides this slot.

Ownership: the handle is yours; release it with destroy_text_editor. The initial text is copied. Handles are not refcounted, so never destroy one twice or share it between threads.

Example (C):

```c
static CrimsonTextEditorHandle OpenNote(CrimsonModMenuApiV1* api) {
    if (!CRIMSON_API_HAS(*api, create_text_editor)) return 0;
    return api->create_text_editor("First note", 2048, 1);   /* multiline */
}
```

Example (C++):

```cpp
crimson::TextEditor editor(client, "First note", 2048, true);   // owns and frees its handle
```

See also: [Editor operations and lifecycle](Text.md#editor-operations--lifecycle), [Editing features](Text.md#editing-features).

### 6. destroy_text_editor

```c
void (*destroy_text_editor)(CrimsonTextEditorHandle editor);
```

C++ wrapper: crimson::TextEditor::~TextEditor(), crimson::TextEditor::Reset()

Purpose: Releases an editor handle and everything the host keeps for it.

Parameters: the handle returned by create_text_editor. A zero handle is ignored, so clearing a stored handle after the call is safe.

Returns: nothing. Every version 1 host provides this slot.

Ownership: after the call the handle is invalid and must not be drawn or read again. Destroy editors before the host unloads and outside the same callback that is still drawing them; the SDK's TextEditor destructor does this for you.

Example (C):

```c
static void CloseNote(CrimsonModMenuApiV1* api, CrimsonTextEditorHandle* editor) {
    if (!api || !editor || !*editor) return;
    if (CRIMSON_API_HAS(*api, destroy_text_editor)) api->destroy_text_editor(*editor);
    *editor = 0;
}
```

Example (C++):

```cpp
editor.Reset();          // frees the handle now, the object stays reusable only after re-creation
// or simply let the crimson::TextEditor leave scope
```

See also: [Editor operations and lifecycle](Text.md#editor-operations--lifecycle), [Persistence and COM ownership](Safety.md#persistence--com-ownership).

### 7. default_text_editor_style

```c
void (*default_text_editor_style)(CrimsonTextEditorStyle* style);
```

C++ wrapper: crimson::TextEditor::DefaultStyle(const Client&)

Purpose: Fills a style structure with the host defaults so a mod can override only the fields it cares about.

Parameters: a writable CrimsonTextEditorStyle. The defaults are font family null (follow the game font), font_size 24, padding 12, border_width 1, text 200,200,200,255, background 53,53,53,255, border 83,83,83,255, selection 241,148,8,89 and caret 241,148,8,255.

Returns: nothing. Every version 1 host provides this slot. The host does not allocate anything, so there is nothing to release.

Ownership: the caller owns the structure. font_family points at caller memory and must outlive the draw call that uses the style.

Example (C):

```c
static int DrawWithDefaultStyle(CrimsonModMenuApiV1* api, CrimsonTextEditorHandle editor) {
    CrimsonTextEditorStyle style = {0};
    if (!CRIMSON_API_HAS(*api, default_text_editor_style) || !CRIMSON_API_HAS(*api, draw_editor)) return 0;
    api->default_text_editor_style(&style);
    style.font_size = 20.0f;
    return api->draw_editor(editor, 40.0f, 120.0f, 360.0f, 44.0f, &style);
}
```

Example (C++):

```cpp
CrimsonTextEditorStyle style = crimson::TextEditor::DefaultStyle(client);
style.font_size = 20.0f;
```

See also: [Editor operations and lifecycle](Text.md#editor-operations--lifecycle).

### 8. draw_text_editor

```c
CRIMSON_RETIRED_DRAW("Use draw_editor")
uint32_t (*draw_text_editor)(CrimsonTextEditorHandle editor, void* d2d1_render_target, float x, float y, float width, float height, const CrimsonTextEditorStyle* style);
```

C++ wrapper: the current crimson::TextEditor::Draw overload without a target uses draw_editor. The retired table slot remains an empty stub.

Purpose: Retired. The slot stays callable so a previously compiled mod keeps loading; it always returns 0 and logs one error per operation per process.

Parameters: editor, a legacy render target pointer, a rectangle and an optional style. The legacy pointer is always null in current callback contexts and is ignored by this retired slot.

Returns: always 0, on every host. Use draw_editor (slot 130), which draws inside a render callback and returns a CrimsonTextEditorResult bitmask.

Ownership: nothing is drawn and nothing is retained. The editor handle stays valid; only the drawing is refused.

Example (C):

```c
static uint32_t DrawRetired(CrimsonModMenuApiV1* api, CrimsonTextEditorHandle editor) {
    if (!api || !CRIMSON_API_HAS(*api, draw_text_editor)) return 0;
    return api->draw_text_editor(editor, NULL, 40.0f, 120.0f, 360.0f, 44.0f, NULL);   /* always 0 */
}
```

Example (C++):

```cpp
// Deprecated spelling still in an old source: the wrapper ignores the target and draws through draw_editor.
editor.Draw(nullptr, 40.0f, 120.0f, 360.0f, 44.0f, &style);
// Current spelling:
editor.Draw(40.0f, 120.0f, 360.0f, 44.0f, &style);
```

See also: [drawing compatibility](Overlays.md#compatibility), [draw_editor](#130-draw_editor).

### 9. get_text_editor_text

```c
uint32_t (*get_text_editor_text)(CrimsonTextEditorHandle editor, char* buffer, uint32_t capacity);
```

C++ wrapper: crimson::TextEditor::GetText()

Purpose: Copies the editor's current text as UTF-8, using the usual two-pass pattern: ask for the size with a null buffer, allocate, then copy.

Parameters: the editor handle, an optional output buffer and its capacity in bytes. Call with buffer null and capacity 0 to learn the required size.

Returns: the required byte count including the terminating zero, or 0 for an invalid handle or a failed copy. The sample pattern is to retry the call with a buffer of exactly that size and compare the result with the size that was asked for. Every version 1 host provides this slot, so no older-host fallback is needed.

Ownership: the buffer is the caller's. The host keeps no pointer to it and retains no copy of the text.

Example (C):

```c
static uint32_t ReadEditorText(const CrimsonModMenuApiV1* api, CrimsonTextEditorHandle editor, char* out, uint32_t cap) {
    if (!api || !CRIMSON_API_HAS(*api, get_text_editor_text)) return 0;
    const uint32_t required = api->get_text_editor_text(editor, NULL, 0);
    if (!required || !out || cap < required) return required;
    return api->get_text_editor_text(editor, out, required) == required ? required : 0;
}
```

Example (C++):

```cpp
const std::string text = editor.GetText();   // empty string when the handle is 0 or the copy fails
```

See also: [Editor operations and lifecycle](Text.md#editor-operations--lifecycle).

### 10. set_text_editor_text

```c
int (*set_text_editor_text)(CrimsonTextEditorHandle editor, const char* text_utf8);
```

C++ wrapper: crimson::TextEditor::SetText(const char*)

Purpose: Replaces the whole editor text, for example when a preset or a reset-to-defaults action fills the field.

Parameters: the editor handle and UTF-8 text, which is subject to the max_bytes budget given at creation. A null pointer is not a documented way to clear the field; pass an empty string.

Returns: 1 when the text was accepted, 0 for an invalid handle, text over the byte budget, or a failed copy. Every version 1 host provides this slot.

Ownership: the text is copied; the caller's buffer can be a local. The editor keeps the text until it changes or the editor is destroyed.

Example (C):

```c
static int ResetNote(CrimsonModMenuApiV1* api, CrimsonTextEditorHandle editor) {
    if (!api || !CRIMSON_API_HAS(*api, set_text_editor_text)) return 0;
    return api->set_text_editor_text(editor, "");
}
```

Example (C++):

```cpp
editor.SetText("Restored default note");
```

See also: [Editing features](Text.md#editing-features), [Restoring defaults and discarding changes](Settings.md#restoring-defaults--discarding-changes).

### 11. focus_text_editor

```c
int (*focus_text_editor)(CrimsonTextEditorHandle editor);
```

C++ wrapper: crimson::TextEditor::Focus()

Purpose: Requests keyboard and IME focus for an editor, typically right after creating it on a page that was opened for editing.

Parameters: the editor handle. Focus only makes sense while the editor is being drawn in a custom page or row on the render thread.

Returns: 1 when the focus request was accepted, 0 for an invalid handle or a host state that refuses focus. Every version 1 host provides this slot.

Ownership: nothing is retained; the host tracks focus itself and drops it when the page closes.

Example (C):

```c
static int OpenFocusedEditor(CrimsonModMenuApiV1* api) {
    if (!CRIMSON_API_HAS(*api, create_text_editor) || !CRIMSON_API_HAS(*api, focus_text_editor)) return 0;
    CrimsonTextEditorHandle editor = api->create_text_editor("", 256, 0);
    if (!editor) return 0;
    return api->focus_text_editor(editor);
}
```

Example (C++):

```cpp
auto editor = std::make_unique<crimson::TextEditor>(app.Client(), "", 256, false);
editor->Focus();
```

See also: [Editor operations and lifecycle](Text.md#editor-operations--lifecycle), [Page callbacks and render context](Pages.md#page-callbacks--render-context).

## 5. Custom pages

A third-level page covers the whole menu area and belongs to one mod at a time. The host owns navigation, input isolation and the Back guide; the mod draws with submit_draw_commands inside the render callback and receives normalized input events. Coordinates are virtual 1920 by 1080 units. See [Pages](Pages.md).

### 14. open_custom_page

```c
int (*open_custom_page)(const char* mod_id, const char* page_id, const CrimsonModCustomPageCallbacks* callbacks, void* user_data);
```

C++ wrapper: crimson::Mod::OpenPage(page, callbacks, user), App::OpenPage(page_id, render, ...)

Purpose: Opens a third-level page drawn entirely by the mod, with enter, render, input and exit callbacks.

Parameters: mod_id, a stable page_id, a CrimsonModCustomPageCallbacks with on_enter, on_render(const CrimsonCustomRenderContext*), on_input(const CrimsonCustomInputEvent*) returning non-zero when the event was consumed, and on_exit, plus a user_data pointer handed to every callback. The render context carries the draw region, mouse position, focus and hover flags, the input device (0 keyboard and mouse, 1 gamepad) and the current language code.

Returns: 1 when the page opened, 0 for a null argument, an unknown mod or another page of the mod already being open. Every version 1 host provides this slot, so page support is not the older-host risk; the page flags in slot 53 are.

Ownership: user_data is borrowed and must live for as long as the page is open, including the exit callback and any queued render that is already in flight. Close the page before releasing that state, or use open_custom_page_owned so the host holds a reference.

Example (C):

```c
static void PageEnter(const char* page_id, void* user) { (void)page_id; (void)user; }
static void PageRender(const char* page_id, const CrimsonCustomRenderContext* ctx, void* user) { (void)page_id; (void)ctx; (void)user; }
static int  PageInput(const char* page_id, const CrimsonCustomInputEvent* ev, void* user) { (void)page_id; (void)ev; (void)user; return 0; }
static void PageExit(const char* page_id, void* user) { (void)page_id; (void)user; }

static int OpenInfoPage(CrimsonModMenuApiV1* api, void* state) {
    CrimsonModCustomPageCallbacks callbacks = { &PageEnter, &PageRender, &PageInput, &PageExit };
    if (!CRIMSON_API_HAS(*api, open_custom_page)) return 0;
    return api->open_custom_page("example_mod", "info_page", &callbacks, state);
}
```

Example (C++):

```cpp
mod.OpenPage("info_page", callbacks, &state);                       // CrimsonModCustomPageCallbacks
app.OpenPage("info_page", [](const CrimsonCustomRenderContext& ctx) { /* draw */ });
```

See also: [open_custom_page](Pages.md#open_custom_page), [Page callbacks and render context](Pages.md#page-callbacks--render-context), [Input events](Pages.md#input-events).

### 15. close_custom_page

```c
int (*close_custom_page)(const char* mod_id);
```

C++ wrapper: crimson::Mod::ClosePage(), App::ClosePage()

Purpose: Closes the page the mod currently has open and returns the player to the menu. The host calls on_exit first.

Parameters: mod_id only, because one mod owns at most one open page.

Returns: 1 when a page was closed, 0 when the mod had no page open or the ID is unknown. Every version 1 host provides this slot.

Ownership: after the call no further page callback for that page starts. Release page state after the call returns, or rely on the lifetime reference you passed to open_custom_page_owned.

Example (C):

```c
static int CloseInfoPage(CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, close_custom_page)) return 0;
    return api->close_custom_page("example_mod");
}
```

Example (C++):

```cpp
app.ClosePage();   // on_exit runs, then the menu regains focus
```

See also: [Page callbacks and render context](Pages.md#page-callbacks--render-context), [Lifetime](Overlays.md#lifetime).

### 16. get_visible_items

```c
int (*get_visible_items)(const char* mod_id, CrimsonVisibleItemInfo* out_items, uint32_t max_count, uint32_t* out_total_count);
```

C++ wrapper: crimson::Mod::GetVisibleItems(items, capacity, total), App::GetVisibleItems()

Purpose: Reports which of the mod's settings are currently on screen and where, so a mod can align its own overlay with a row or react to hover and focus.

Parameters: mod_id, an optional output array of CrimsonVisibleItemInfo, its capacity, and an optional total count. Each entry has tab_key, item_key, top, bottom (virtual 1080p coordinates), is_focused and is_hovered. Pass a null array with capacity 0 to learn the count first.

Returns: 1 when the query succeeded (even when nothing is visible), 0 for an unknown mod or a null out_total_count when the host needs it. Every version 1 host provides this slot.

Ownership: tab_key and item_key point at read-only strings owned by the menu. They stay valid after the call returns, across frames and on any thread, until that mod_id is unregistered. The coordinates and flags are a copy of the frame that was queried, so read them again next frame.

Example (C):

```c
static int FindRowTop(CrimsonModMenuApiV1* api, float* out_top) {
    CrimsonVisibleItemInfo items[16];
    uint32_t total = 0;
    if (!CRIMSON_API_HAS(*api, get_visible_items)) return 0;
    if (!api->get_visible_items("example_mod", items, 16, &total) || total == 0) return 0;
    for (uint32_t i = 0; i < total && i < 16; ++i) {
        if (items[i].is_focused) { *out_top = items[i].top; return 1; }
    }
    return 0;
}
```

Example (C++):

```cpp
for (const CrimsonVisibleItemInfo& row : app.GetVisibleItems()) {
    if (row.is_hovered) ShowHintFor(row.item_key, row.top, row.bottom);
}
```

See also: [Visible settings](Pages.md#visible-settings), [Callback data lifetime](Safety.md#callback-data-lifetime).

### 53. open_custom_page_ex

```c
int (*open_custom_page_ex)(const char* mod_id, const char* page_id, const CrimsonCustomPageOptions* options);
```

C++ wrapper: crimson::Mod::OpenPage(page, options), App::OpenControlsPage(tab_key)

Purpose: The structured form of open_custom_page. It adds page flags: a normal page, a transparent page without the host backdrop, a host-controlled page that fills the third level with an existing tab's controls, a base-frame layout without the top tab bar, or a fullscreen canvas matching third-level pages.

Parameters: CrimsonCustomPageOptions with struct_size equal to sizeof(CrimsonCustomPageOptions), flags (CRIMSON_PAGE_DEFAULT, CRIMSON_PAGE_TRANSPARENT, CRIMSON_PAGE_HOST_CONTROLS, CRIMSON_PAGE_NO_TABBAR, CRIMSON_PAGE_FULLSCREEN), the same callbacks set and user_data. With CRIMSON_PAGE_HOST_CONTROLS the page_id is the key of a tab the mod registered, and the host draws and handles its controls, so the callbacks may be left empty. CRIMSON_PAGE_NO_TABBAR keeps the base frame (version label, decorative rules, and bottom keyguide) while removing the top tab bar and expanding the default canvas top; CRIMSON_PAGE_FULLSCREEN expands the canvas across the main 1920 by 1080 safe area while keeping the bottom keyguide and Esc back navigation.

Returns: 1 when the page opened, 0 for a null argument, a wrong struct_size, a missing tab for HOST_CONTROLS, or an unknown mod. Hosts without the slot can still be used through open_custom_page.

Ownership: the option structure is read only for the call, while user_data stays borrowed for the page's lifetime exactly as in open_custom_page.

Example (C):

```c
static int OpenTransparentPage(CrimsonModMenuApiV1* api, const CrimsonModCustomPageCallbacks* callbacks, void* state) {
    CrimsonCustomPageOptions options = {0};
    options.struct_size = sizeof(options);
    options.flags = CRIMSON_PAGE_TRANSPARENT;
    options.callbacks = *callbacks;
    options.user_data = state;
    if (!CRIMSON_API_HAS(*api, open_custom_page_ex)) return 0;
    return api->open_custom_page_ex("example_mod", "hud_page", &options);
}
```

Example (C++):

```cpp
app.OpenControlsPage("tab_general");   // CRIMSON_PAGE_HOST_CONTROLS with an existing tab
```

See also: [Transparent third-level pages](Pages.md#transparent-third-level-pages), [Third level pages with menu controls](Pages.md#third-level-pages-with-menu-controls).

### 127. open_custom_page_owned

```c
int (*open_custom_page_owned)(const char* mod_id, const char* page_id, const CrimsonCustomPageOptions* options,
                              const CrimsonCallbackLifetime* lifetime);
```

C++ wrapper: crimson::App::OpenPage(...) (uses this slot when the host provides it)

Purpose: Opens a page like open_custom_page_ex and additionally hands the page's user_data to a retain and release pair, so the host can keep the state alive until the last queued callback that refers to it has finished.

Parameters: the same options as open_custom_page_ex plus a CrimsonCallbackLifetime of two function pointers, retain(void*) and release(void*). Both must be thread-safe. The host takes exactly one reference when it accepts the page and drops it after the final snapshot or queued callback.

Returns: 1 when the page opened, 0 on failure; a failed call takes no reference, so the state is still yours to release. Hosts without the slot fall back to open_custom_page_ex inside the SDK wrapper.

Ownership: keep your own reference until the call returns; afterwards you may drop it at any time and the host guarantees the state survives its outstanding callbacks. This is the safe alternative to keeping page state alive by hand.

Example (C):

```c
static void Retain(void* user) { (*(long*)user)++; }
static void Release(void* user) { (void)user; }   /* real code frees on the last release */

static int OpenOwnedPage(CrimsonModMenuApiV1* api, const CrimsonCustomPageOptions* options, void* state, long* refs) {
    CrimsonCallbackLifetime lifetime = { &Retain, &Release };
    if (!CRIMSON_API_HAS(*api, open_custom_page_owned)) return 0;
    (void)refs;
    return api->open_custom_page_owned("example_mod", "owned_page", options, &lifetime);
}
```

Example (C++):

```cpp
// App::OpenPage picks open_custom_page_owned when the host advertises it and keeps the token alive.
app.OpenPage("owned_page", render_cb, input_cb, enter_cb, exit_cb);
```

See also: [Lifetime](Overlays.md#lifetime), [Callback data lifetime](Safety.md#callback-data-lifetime).

### 138. set_tab_custom_page

```c
int (*set_tab_custom_page)(const char* mod_id, const char* tab_key, const CrimsonCustomPageOptions* options);
```

C++ wrapper: crimson::Mod::SetTabCustomPage(...), crimson::App::SetTabCustomPage(...), and crimson::App::ClearTabCustomPage(...)

Purpose: Binds a custom canvas to a specific settings tab in the second-level settings view while keeping the top tab bar visible and interactive. Switching to that tab runs on_enter and renders the custom canvas below the tab bar; switching away to another tab, returning to the mod list, or closing the menu runs on_exit.

Parameters: mod_id is the registered mod identifier; tab_key is the target tab key; options is an optional CrimsonCustomPageOptions pointer with struct_size set to sizeof(CrimsonCustomPageOptions) and flags set to CRIMSON_PAGE_DEFAULT or CRIMSON_PAGE_TRANSPARENT. Passing null for options removes the binding and restores the tab to a standard host settings list.

Returns: 1 when accepted, 0 when mod_id or tab_key is invalid, the mod is not registered, struct_size mismatches, or flags contains unsupported bits (such as CRIMSON_PAGE_HOST_CONTROLS).

Ownership: user_data is borrowed for as long as the binding is active and its callbacks may run. Clear the binding with null options or unregister the mod before freeing user_data. Bindings survive refresh and language changes until cleared or unregistered.

Example (C):

```c
static void OnVisualsTabRender(const char* page_id, const CrimsonCustomRenderContext* ctx, void* user) {
    (void)page_id;
    const CrimsonModMenuApiV1* api = (const CrimsonModMenuApiV1*)user;
    if (api && CRIMSON_API_HAS(*api, draw_control)) {
        api->draw_control("example_mod", "general", "EnableEffect",
                          ctx->left + 20.0f, ctx->top + 20.0f, ctx->left + 620.0f, ctx->top + 73.0f, NULL);
    }
}

static int BindCustomTab(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, set_tab_custom_page)) return 0;
    CrimsonCustomPageOptions opts = {0};
    opts.struct_size = sizeof(opts);
    opts.flags = CRIMSON_PAGE_DEFAULT;
    opts.callbacks.on_render = OnVisualsTabRender;
    opts.user_data = (void*)api;
    return api->set_tab_custom_page("example_mod", "visuals", &opts);
}
```

Example (C++):

```cpp
app.SetTabCustomPage(
    "visuals",
    [&app](const CrimsonCustomRenderContext& ctx) {
        app.DrawControl("general", "EnableEffect", ctx.left + 20.0f, ctx.top + 20.0f, ctx.left + 620.0f, ctx.top + 73.0f);
    });
```

See also: [Custom settings tabs and mod entry pages](Pages.md#custom-settings-tabs-and-mod-entry-pages).

### 139. set_mod_custom_page

```c
int (*set_mod_custom_page)(const char* mod_id, const char* page_id, const CrimsonCustomPageOptions* options);
```

C++ wrapper: crimson::Mod::SetModCustomPage(...), crimson::App::SetModCustomPage(...), and crimson::App::ClearModCustomPage(...)

Purpose: Declares that opening the mod from the first-level mod list enters a third-level custom page directly instead of opening the second-level tab bar. Pressing Back (Esc or controller B) closes the third-level page and returns straight to the mod list without flashing an intermediate tab view. If the mod is disabled in the mod list, opening it is blocked with the standard enable prompt.

Parameters: mod_id is the registered mod identifier; page_id is the non-empty page identifier passed to on_enter, on_render, on_input, and on_exit (ignored when options is null); options is an optional CrimsonCustomPageOptions pointer with struct_size set to sizeof(CrimsonCustomPageOptions) and flags set to CRIMSON_PAGE_DEFAULT or CRIMSON_PAGE_TRANSPARENT. Passing null for options clears the binding and restores the default two-level settings view.

Returns: 1 when accepted, 0 when mod_id is invalid or unregistered, page_id is empty with non-null options, struct_size mismatches, or flags is unsupported.

Ownership: user_data is borrowed while the binding is active and while the page is open. Clear the binding or unregister the mod before destroying user_data.

Example (C):

```c
static int BindModEntryPage(const CrimsonModMenuApiV1* api, const CrimsonModCustomPageCallbacks* cb, void* user) {
    if (!api || !cb || !CRIMSON_API_HAS(*api, set_mod_custom_page)) return 0;
    CrimsonCustomPageOptions opts = {0};
    opts.struct_size = sizeof(opts);
    opts.flags = CRIMSON_PAGE_DEFAULT;
    opts.callbacks = *cb;
    opts.user_data = user;
    return api->set_mod_custom_page("example_mod", "mod_home", &opts);
}
```

Example (C++):

```cpp
app.SetModCustomPage(
    "mod_home",
    [&app](const CrimsonCustomRenderContext& ctx) {
        app.DrawControl("general", "EnableEffect", ctx.left + 20.0f, ctx.top + 20.0f, ctx.left + 620.0f, ctx.top + 73.0f);
    });
```

See also: [Custom settings tabs and mod entry pages](Pages.md#custom-settings-tabs-and-mod-entry-pages).

### 140. draw_control

```c
uint32_t (*draw_control)(const char* mod_id, const char* tab_key, const char* item_key,
                         float left, float top, float right, float bottom,
                         const CrimsonControlDrawOptions* options);
```

C++ wrapper: crimson::Mod::DrawControl(...) and crimson::App::DrawControl(...)

Purpose: Renders any registered single-row setting item inside a custom page, custom tab, or custom row rectangle (in virtual 1920 by 1080 coordinates) using Crimson Mod Menu's control visuals and input handling. If the target tab has not yet been visited in the menu, its descriptors are loaded lazily on demand. Clicking, dragging sliders, keyboard or controller stepping, keybind capture, inline or multiline text editing, dropdown pickers, file browsers, and confirmation modals are handled by the host and render above the page without being clipped by the control rectangle.

Parameters: mod_id, tab_key, and item_key identify the registered setting item; left, top, right, and bottom define the rectangle in virtual 1920 by 1080 coordinates; options is an optional CrimsonControlDrawOptions pointer (pass null for default row plate, title, and control layout).

Returns: a CrimsonControlDrawState bitmask combining CRIMSON_CONTROL_STATE_HOVERED, CRIMSON_CONTROL_STATE_FOCUSED, CRIMSON_CONTROL_STATE_CHANGED, CRIMSON_CONTROL_STATE_ACTIVATED, CRIMSON_CONTROL_STATE_POPUP_OPEN, and directional exit flags CRIMSON_CONTROL_STATE_EXIT_UP, CRIMSON_CONTROL_STATE_EXIT_DOWN, CRIMSON_CONTROL_STATE_EXIT_LEFT, and CRIMSON_CONTROL_STATE_EXIT_RIGHT. Returns 0 when called outside an active render callback, when the rectangle is degenerate, or when the item cannot be resolved.

Ownership: must be called synchronously on the render thread inside on_render of a custom page, custom tab, or custom row. No pointers are retained after the call returns.

Example (C):

```c
static void RenderEmbeddedControls(const CrimsonModMenuApiV1* api, const CrimsonCustomRenderContext* ctx) {
    if (!api || !CRIMSON_API_HAS(*api, draw_control)) return;
    CrimsonControlDrawOptions opts = {0};
    opts.struct_size = sizeof(opts);
    opts.flags = CRIMSON_CONTROL_DRAW_DEFAULT;

    const uint32_t toggleState = api->draw_control(
        "example_mod", "general", "EnableEffect",
        ctx->left + 20.0f, ctx->top + 20.0f, ctx->left + 620.0f, ctx->top + 73.0f, &opts);
    if ((toggleState & CRIMSON_CONTROL_STATE_EXIT_DOWN) && CRIMSON_API_HAS(*api, focus_control)) {
        api->focus_control("example_mod", "general", "Intensity");
    }

    const uint32_t sliderState = api->draw_control(
        "example_mod", "general", "Intensity",
        ctx->left + 20.0f, ctx->top + 84.0f, ctx->left + 620.0f, ctx->top + 137.0f, &opts);
    if ((sliderState & CRIMSON_CONTROL_STATE_EXIT_UP) && CRIMSON_API_HAS(*api, focus_control)) {
        api->focus_control("example_mod", "general", "EnableEffect");
    }
}
```

Example (C++):

```cpp
const uint32_t state = app.DrawControl(
    "general", "Intensity",
    ctx.left + 20.0f, ctx.top + 20.0f, ctx.left + 620.0f, ctx.top + 73.0f);
if (state & CRIMSON_CONTROL_STATE_CHANGED) {
    // React immediately or read updated setting state.
}
```

See also: [Embedding controls and theme palette](Pages.md#embedding-controls-and-theme-palette).

### 141. focus_control

```c
int (*focus_control)(const char* mod_id, const char* tab_key, const char* item_key);
```

C++ wrapper: crimson::Mod::FocusControl(...) and crimson::App::FocusControl(...)

Purpose: Assigns shared host focus to an embedded control so keyboard and controller navigation (Left, Right, Activate) targets that control directly, or clears embedded focus when item_key is null or empty. When the player presses a direction that the focused control does not consume (such as Up or Down on a slider, or Left or Right on a button), the next draw_control call reports the corresponding CRIMSON_CONTROL_STATE_EXIT_* flag so the page can call focus_control on the neighboring control.

Parameters: mod_id, tab_key, and item_key identify the target control; pass null or an empty string for item_key to clear embedded focus.

Returns: 1 when focus was updated or cleared, 0 when the target item cannot be found.

Ownership: value-only state update; no caller pointers are retained.

Example (C):

```c
static void MoveFocusToApply(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, focus_control)) return;
    api->focus_control("example_mod", "general", "ApplyButton");
}
```

Example (C++):

```cpp
app.FocusControl("general", "ApplyButton");
```

See also: [Embedding controls and theme palette](Pages.md#embedding-controls-and-theme-palette).

### 142. get_theme_palette

```c
int (*get_theme_palette)(CrimsonThemePalette* out_palette);
```

C++ wrapper: crimson::Mod::GetThemePalette(...) and crimson::App::GetThemePalette(...)

Purpose: Copies Crimson Mod Menu's active theme colors into out_palette so custom-drawn headers, cards, dividers, gauges, and status labels match the game-settings palette.

Parameters: out_palette must be non-null with out_palette->struct_size initialized to sizeof(CrimsonThemePalette).

Returns: 1 when filled, 0 when out_palette is null or struct_size is smaller than sizeof(CrimsonThemePalette).

Ownership: fills caller-owned storage synchronously; callable from any thread.

Example (C):

```c
static CrimsonColorRGBA GetAccentGold(const CrimsonModMenuApiV1* api) {
    CrimsonThemePalette pal = {0};
    pal.struct_size = sizeof(pal);
    if (api && CRIMSON_API_HAS(*api, get_theme_palette) && api->get_theme_palette(&pal)) {
        return pal.gold;
    }
    return (CrimsonColorRGBA){249, 213, 152, 255};
}
```

Example (C++):

```cpp
CrimsonThemePalette palette{};
if (app.GetThemePalette(palette)) {
    // Use palette.white, palette.gold, palette.panel_bg, palette.status_ok, etc.
}
```

See also: [Custom Pages and Rows](Pages.md).

### 143. draw_keyguide

```c
uint32_t (*draw_keyguide)(float left, float top, float right, float bottom,
                          const CrimsonKeyguideDrawOptions* options);
```

C++ wrapper: crimson::Mod::DrawKeyguide(...) and crimson::App::DrawKeyguide(...)

Purpose: Draws a standalone keyguide icon (when label is null or empty) or a full keyguide button with icon, label, hover highlight, and optional hold progress ring inside a custom page, custom tab, or custom row rectangle. Packed keyboard virtual keys and gamepad masks switch automatically with the active input device. The gamepad_button mask displays up to four [controller icons](Pages.md) in binding order. Bit 18 selects the PlayStation touchpad icon independently of the Back symbol.

Parameters: left, top, right and bottom define the rectangle in virtual 1920 by 1080 coordinates. options is a CrimsonKeyguideDrawOptions pointer with struct_size initialized to sizeof(CrimsonKeyguideDrawOptions). The label is borrowed for the call. keyboard_vk accepts one virtual key code or a packed key group. gamepad_button accepts supported bits from CRIMSON_GAMEPAD_BINDING_MASK, including CRIMSON_GAMEPAD_TOUCHPAD at bit 18. Up to four supported icons are drawn in binding order, and unsupported bits are omitted.

Returns: a CrimsonControlDrawState bitmask combining CRIMSON_CONTROL_STATE_HOVERED, CRIMSON_CONTROL_STATE_FOCUSED and CRIMSON_CONTROL_STATE_ACTIVATED. Returns 0 outside an active render callback, for a null or too-short descriptor, on invalid bounds, when no valid key icon matches the active device, or after visual-only drawing without an interactive hit region.

Ownership: must be called synchronously on the render thread inside on_render. No caller pointers are retained after the call returns.

Example (C):

```c
static void RenderKeyguideC(const CrimsonModMenuApiV1* api, const CrimsonCustomRenderContext* ctx) {
    if (!api || !CRIMSON_API_HAS(*api, draw_keyguide)) return;
    CrimsonKeyguideDrawOptions opts = {0};
    opts.struct_size = sizeof(opts);
    opts.label = "Confirm";
    opts.keyboard_vk = 'F';
    opts.gamepad_button = 0x1000u;
    const uint32_t state = api->draw_keyguide(ctx->left + 20.0f, ctx->top + 20.0f, ctx->left + 240.0f, ctx->top + 60.0f, &opts);
    if (state & CRIMSON_CONTROL_STATE_ACTIVATED) { /* clicked */ }
}
```

Example (C++):

```cpp
CrimsonKeyguideDrawOptions opts{};
opts.struct_size = sizeof(opts);
opts.label = "Confirm";
opts.keyboard_vk = 'F';
opts.gamepad_button = 0x1000u;
const uint32_t state = app.DrawKeyguide(ctx.left + 20.0f, ctx.top + 20.0f, ctx.left + 240.0f, ctx.top + 60.0f, opts);
```

See also: [Keyguide icon & keyguide button](Pages.md#keyguide-icon--keyguide-button-draw_keyguide).

### 144. draw_scrollbar

```c
uint32_t (*draw_scrollbar)(float left, float top, float right, float bottom,
                           const CrimsonScrollbarDrawOptions* options, float* out_new_offset);
```

C++ wrapper: crimson::Mod::DrawScrollbar(...) and crimson::App::DrawScrollbar(...)

Purpose: Draws the 13px settings scrollbar track and noise thumb inside the given rectangle, handling thumb dragging, track clicks, and mouse wheel scrolling.

Parameters: bounds in virtual 1920 by 1080 coordinates, options with struct_size set to sizeof(CrimsonScrollbarDrawOptions), and an optional out_new_offset pointer.

Returns: CRIMSON_CONTROL_STATE_HOVERED and CRIMSON_CONTROL_STATE_CHANGED when scrolled; 0 when content fits inside viewport_height.

Ownership: synchronous render-thread call; no pointers retained.

Example (C):

```c
CrimsonScrollbarDrawOptions sb = {0};
sb.struct_size = sizeof(sb);
sb.offset = offset;
sb.content_height = 800.0f;
sb.viewport_height = 300.0f;
api->draw_scrollbar(ctx->left, ctx->top, ctx->right, ctx->bottom, &sb, &offset);
```

Example (C++):

```cpp
app.DrawScrollbar(ctx.left, ctx.top, ctx.right, ctx.bottom, sb, &offset);
```

### 145. draw_tab_bar

```c
uint32_t (*draw_tab_bar)(float left, float top, float right, float bottom,
                         const CrimsonTabBarDrawOptions* options, uint32_t* out_new_index);
```

C++ wrapper: crimson::Mod::DrawTabBar(...) and crimson::App::DrawTabBar(...)

Purpose: Draws a game tab bar using the host's tab header glow, underline, and text animation, supporting mouse clicks and PrevTab or NextTab actions.

Parameters: bounds in virtual coordinates, options with struct_size set to sizeof(CrimsonTabBarDrawOptions), titles array, tab_count, active_index, and optional out_new_index.

Returns: CRIMSON_CONTROL_STATE_HOVERED and CRIMSON_CONTROL_STATE_CHANGED when active_index changes.

Ownership: titles strings are read synchronously during the call; no pointers retained.

Example (C):

```c
const char* tabs[] = {"General", "Advanced"};
CrimsonTabBarDrawOptions tb = {0};
tb.struct_size = sizeof(tb);
tb.titles = tabs;
tb.tab_count = 2;
tb.active_index = active;
api->draw_tab_bar(ctx->left, ctx->top, ctx->right, ctx->top + 42.0f, &tb, &active);
```

Example (C++):

```cpp
app.DrawTabBar(ctx.left, ctx.top, ctx.right, ctx.top + 42.0f, tb, &active);
```

### 146. draw_section_header

```c
uint32_t (*draw_section_header)(float left, float top, float right, float bottom,
                                const CrimsonSectionHeaderDrawOptions* options);
```

C++ wrapper: crimson::Mod::DrawSectionHeader(...) and crimson::App::DrawSectionHeader(...)

Purpose: Draws a section header with L-shaped decorative fade lines or a collapsible header with chevron and row plate.

Parameters: bounds in virtual coordinates and options with struct_size set to sizeof(CrimsonSectionHeaderDrawOptions).

Returns: CRIMSON_CONTROL_STATE_HOVERED, FOCUSED, and ACTIVATED for collapsible headers.

Ownership: synchronous render-thread call; no pointers retained.

Example (C):

```c
CrimsonSectionHeaderDrawOptions sec = {0};
sec.struct_size = sizeof(sec);
sec.title = "Options";
sec.flags = CRIMSON_SECTION_HEADER_COLLAPSIBLE | CRIMSON_SECTION_HEADER_EXPANDED;
api->draw_section_header(ctx->left, ctx->top, ctx->right, ctx->top + 46.0f, &sec);
```

Example (C++):

```cpp
app.DrawSectionHeader(ctx.left, ctx.top, ctx.right, ctx.top + 46.0f, sec);
```

### 147. draw_panel_sheet

```c
int (*draw_panel_sheet)(float left, float top, float right, float bottom, float opacity);
```

C++ wrapper: crimson::Mod::DrawPanelSheet(...) and crimson::App::DrawPanelSheet(...)

Purpose: Draws the ink sheet background plate inside the given virtual coordinates.

Parameters: bounds in virtual coordinates and opacity in (0, 1] (non-positive defaults to 0.95).

Returns: 1 when drawn, 0 outside an active render callback or on degenerate bounds.

Ownership: synchronous render-thread call; no pointers retained.

Example (C):

```c
api->draw_panel_sheet(ctx->left, ctx->top, ctx->right, ctx->bottom, 0.95f);
```

Example (C++):

```cpp
app.DrawPanelSheet(ctx.left, ctx.top, ctx.right, ctx.bottom, 0.95f);
```

See also: [Custom Pages and Rows](Pages.md).

### 148. begin_scroll_area

```c
int (*begin_scroll_area)(float left, float top, float right, float bottom,
                         const CrimsonScrollbarDrawOptions* options, float* out_new_offset);
```

C++ wrapper: crimson::Mod::BeginScrollArea(...) and crimson::App::BeginScrollArea(...)

Purpose: Begins a clipped scroll container that draws the scrollbar, handles mouse wheel and thumb drag, and automatically scrolls focused embedded widgets into view during keyboard and gamepad navigation. Always pair a successful call with end_scroll_area.

Parameters: viewport bounds in virtual coordinates, CrimsonScrollbarDrawOptions pointer, and optional out_new_offset pointer.

Returns: 1 when the clip was pushed, 0 outside an active render callback, on invalid options, or on degenerate bounds.

Ownership: synchronous render-thread call; no pointers retained.

Example (C):

```c
if (CRIMSON_API_HAS(*api, begin_scroll_area) &&
    api->begin_scroll_area(x, y, x + w, y + h, &sb, &scrollOffset)) {
    api->draw_control("my_mod", "tab_main", "Feature.Toggle", x, y - scrollOffset, x + w - 16.0f, y - scrollOffset + 53.0f, NULL);
    api->end_scroll_area();
}
```

Example (C++):

```cpp
if (app.BeginScrollArea(x, y, x + w, y + h, sb, &scrollOffset)) {
    app.DrawControl("tab_main", "Feature.Toggle", x, y - scrollOffset, x + w - 16.0f, y - scrollOffset + 53.0f);
    app.EndScrollArea();
}
```

See also: [Custom Pages and Rows](Pages.md).

### 149. end_scroll_area

```c
void (*end_scroll_area)(void);
```

C++ wrapper: crimson::Mod::EndScrollArea() and crimson::App::EndScrollArea()

Purpose: Ends the scroll container clip started by begin_scroll_area.

Parameters: none.

Returns: none.

Ownership: synchronous render-thread call.

Example (C):

```c
api->end_scroll_area();
```

Example (C++):

```cpp
app.EndScrollArea();
```

See also: [Custom Pages and Rows](Pages.md).

## 6. Overlays and drawing

Drawing is command based. A registered layer, custom page or custom row receives a render callback and submits primitives with submit_draw_commands; the host owns the device and consumes the batch synchronously. Four slots in this area are retired compatibility stubs that always return 0. See [Drawing layers](Overlays.md) and [drawing compatibility](Overlays.md#compatibility).

### 18. draw_text_utf8

```c
CRIMSON_RETIRED_DRAW("Use submit_draw_commands")
int (*draw_text_utf8)(void* d2d1_render_target, const char* text_utf8, float x, float y, float width, float height, const CrimsonDrawTextParams* params);
```

C++ wrapper: crimson::Client::Text(...) submits a command. Legacy direct drawing overloads remain compatibility entry points.

Purpose: Retired direct-to-render-target text drawing. The slot stays callable for previously compiled mods and always returns 0 while logging one clear error once.

Parameters: a legacy render target pointer, UTF-8 text, a rectangle and optional CrimsonDrawTextParams. Current callback contexts provide a null target; this retired slot performs no drawing.

Returns: always 0. Use submit_draw_commands (slot 129) with a CRIMSON_DRAW_TEXT_UTF8 command, which crimson::Client::Text builds for you.

Ownership: nothing is drawn and nothing is retained.

Example (C):

```c
static int DrawTextRetired(CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, draw_text_utf8)) return 0;
    return api->draw_text_utf8(NULL, "HUD", 40.0f, 40.0f, 200.0f, 32.0f, NULL);   /* always 0 */
}
```

Example (C++):

```cpp
// Deprecated 1.1.0 spellings still compile and now submit a command instead.
client.DrawOverlayText(nullptr, "HUD", 40.0f, 40.0f, 200.0f, 32.0f);
client.Text("HUD", 40.0f, 40.0f, 200.0f, 32.0f);   // current form
```

See also: [Text drawing](Text.md#text-drawing), [Submitting commands](Overlays.md#submitting-commands).

### 19. draw_text_wide

```c
CRIMSON_RETIRED_DRAW("Use submit_draw_commands")
int (*draw_text_wide)(void* d2d1_render_target, const wchar_t* text_wide, float x, float y, float width, float height, const CrimsonDrawTextParams* params);
```

C++ wrapper: crimson::Client::Text(...) with a wchar_t* argument, deprecated Client::DrawOverlayText(...)

Purpose: Retired wide-character twin of slot 18. Callable, always returns 0, logs once per process.

Parameters: the old render target, wide text, a rectangle and optional text parameters. The target is ignored by modern layers.

Returns: always 0. Submit a CRIMSON_DRAW_TEXT_WIDE command with submit_draw_commands instead.

Ownership: nothing is drawn or retained.

Example (C):

```c
static int DrawWideRetired(CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, draw_text_wide)) return 0;
    return api->draw_text_wide(NULL, L"HUD", 40.0f, 40.0f, 200.0f, 32.0f, NULL);   /* always 0 */
}
```

Example (C++):

```cpp
client.Text(L"HU\u0044", 40.0f, 40.0f, 200.0f, 32.0f);   // wide overload submits CRIMSON_DRAW_TEXT_WIDE
```

See also: [Text drawing](Text.md#text-drawing), [Older text drawing calls](Text.md#retired-drawing-compatibility).

### 22. set_overlay_layer

```c
CRIMSON_RETIRED_DRAW("Use set_draw_layer")
int (*set_overlay_layer)(const char* mod_id, const char* layer_id, const CrimsonOverlayLayer* layer);
```

C++ wrapper: crimson::Mod::SetOverlay(layer, config) on an older host only

Purpose: Retired layer registration. Callable, always returns 0, logs once per process.

Parameters: mod_id, layer_id and an optional CrimsonOverlayLayer. On a current host the descriptor is wrapped in a CrimsonDrawLayer and sent to set_draw_layer by the SDK, so old sources keep working while direct table calls do not.

Returns: always 0. Register layers with set_draw_layer (slot 132), which also carries the native Present callback and the callback lifetime.

Ownership: nothing is registered, so no callback is retained.

Example (C):

```c
static int RegisterLayerRetired(CrimsonModMenuApiV1* api) {
    CrimsonOverlayLayer layer = {0};
    layer.fields = CRIMSON_OVERLAY_ALL;
    layer.display_name = "HUD";
    if (!api || !CRIMSON_API_HAS(*api, set_overlay_layer)) return 0;
    return api->set_overlay_layer("example_mod", "hud", &layer);   /* always 0 */
}
```

Example (C++):

```cpp
// Old source, unchanged: Mod::SetOverlay forwards to set_draw_layer on a current host.
CrimsonOverlayLayer layer{CRIMSON_OVERLAY_ALL, "HUD", &RenderHud, &state, 10, 1};
mod.SetOverlay("hud", &layer);
```

See also: [Registering a layer](Overlays.md#registering-a-layer), [set_draw_layer](#132-set_draw_layer).

### 31. overlay_state

```c
CrimsonModMenuOverlayStateFn overlay_state;
// typedef int (*CrimsonModMenuOverlayStateFn)(const char* mod_id, const char* layer_id);
```

C++ wrapper: crimson::Client::OverlayState(mod_id, layer_id)

Purpose: Reports whether a registered layer exists and whether the player has it enabled, so a worker loop can skip prepared work while the layer is hidden.

Parameters: mod_id and layer_id as registered.

Returns: 0 for an absent layer, 1 for a disabled layer, 2 for an enabled layer. Hosts without the slot cannot answer and the wrapper returns 0, which reads as "absent".

Ownership: strings are read only. The query is safe on worker threads and does not change any state.

Example (C):

```c
static int ShouldPrepareHud(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, overlay_state)) return 0;
    return api->overlay_state("example_mod", "hud") == 2;
}
```

Example (C++):

```cpp
const bool visible = client.OverlayState("example_mod", "hud") == 2;
```

See also: [Querying layer state](Overlays.md#querying-layer-state), [Concurrent state](Safety.md#concurrent-state).

### 120. get_overlay_backend

```c
CrimsonOverlayBackend (*get_overlay_backend)(void);
```

C++ wrapper: crimson::Client::GetOverlayBackend()

Purpose: Reports which host output backend is presenting registered layers in this run, for diagnostics or for deciding whether a native Present callback is available.

The Present value includes [UI Hook](Rendering.md). In that mode callbacks require an eligible application frame. The backend value alone cannot confirm that the host submitted a visible layer.

Parameters: none.

Crimson Mod Menu 2.2.5 returns CRIMSON_OVERLAY_BACKEND_PRESENT (1) for UI Hook and CRIMSON_OVERLAY_BACKEND_UNKNOWN (0) before selection or after release. Older hosts may also return CRIMSON_OVERLAY_BACKEND_DIRECT_COMPOSITION (2). Hosts without the slot report UNKNOWN through the wrapper.

Ownership: a plain enum copy; nothing is retained. Callable from any thread while the host is loaded.

Example (C):

```c
static const char* BackendLabel(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, get_overlay_backend)) return "Unavailable";
    switch (api->get_overlay_backend()) {
        case CRIMSON_OVERLAY_BACKEND_PRESENT: return "Present";
        case CRIMSON_OVERLAY_BACKEND_DIRECT_COMPOSITION: return "DirectComposition";
        default: return "Unknown";
    }
}
```

Example (C++):

```cpp
const CrimsonOverlayBackend backend = client.GetOverlayBackend();
```

See also: [Which backend draws my layer?](Overlays.md#which-backend-draws-my-layer), [get_overlay_frame_info](#85-get_overlay_frame_info).

### 128. set_overlay_layer_owned

```c
CRIMSON_RETIRED_DRAW("Use set_draw_layer")
int (*set_overlay_layer_owned)(const char* mod_id, const char* layer_id, const CrimsonOverlayLayer* layer,
                               const CrimsonCallbackLifetime* lifetime);
```

C++ wrapper: None (an old crimson::Mod::SetOverlay overload used it)

Purpose: Retired owned layer registration. Callable, always returns 0, logs once per process.

Parameters: mod_id, layer_id, an optional CrimsonOverlayLayer and a CrimsonCallbackLifetime. Pass the lifetime inside CrimsonDrawLayer on a current host instead.

Returns: always 0. Use set_draw_layer (slot 132) with CrimsonDrawLayer.lifetime set.

Ownership: the retain and release pair is never called, because nothing is registered.

Example (C):

```c
static int RegisterOwnedRetired(CrimsonModMenuApiV1* api, const CrimsonCallbackLifetime* lifetime) {
    if (!api || !CRIMSON_API_HAS(*api, set_overlay_layer_owned)) return 0;
    return api->set_overlay_layer_owned("example_mod", "hud", NULL, lifetime);   /* always 0 */
}
```

Example (C++):

```cpp
CrimsonDrawLayer config{sizeof(config), layer, nullptr, &lifetime};
client.SetLayer("example_mod", "hud", config);   // the supported owned form
```

See also: [Lifetime](Overlays.md#lifetime), [drawing compatibility](Overlays.md#compatibility).

### 129. submit_draw_commands

```c
int (*submit_draw_commands)(const CrimsonDrawCommand* commands, uint32_t count);
```

C++ wrapper: crimson::Client::Submit(const CrimsonDrawCommand*, uint32_t), Client::Submit(DrawList&), crimson::DrawList

Purpose. Draw a batch in a command layer, custom row or custom page callback. Commands include text, paths, shapes, gradients, images and applicable drawing states. The GPU command batch applies the seven documented blend modes and axis, radial and conic gradients with clamp, repeat or mirror tiling. GPU command batches support clip, affine transform, opacity, filtered layers and named offscreen surfaces. Game-frame sampling requires an eligible Present path. Use draw_editor for an interactive editor in a custom page or row.

Pass an array of zero initialized CrimsonDrawCommand entries and a count from 1 through CRIMSON_DRAW_MAX_COMMANDS. Use the current SDK and a matching drawing host for this array. Use physical pixels in an overlay and the callback's virtual coordinates in a custom row or page.

The host consumes commands in order. A return of 1 means the batch was accepted. A return of 0 can indicate an invalid command, unavailable operation or a call outside a draw callback. Some execution failures can occur after earlier commands drew. A drawing slot can be available even when an individual effect is unavailable. Check [command kinds and scopes](Overlays.md#submitting-commands) for the supported operations.

Ownership: every pointer in the batch - text, text parameters, pixels - is borrowed for the duration of the call only. Nothing may be released before the call returns and nothing is retained after it.

Example (C):

```c
static void DrawHud(const char* layer_id, const CrimsonOverlayRenderContext* ctx, void* user) {
    const CrimsonModMenuApiV1* api = (const CrimsonModMenuApiV1*)user;
    CrimsonDrawCommand command = {0};
    (void)layer_id;
    if (!ctx || !api || ctx->menu_open || !CRIMSON_API_HAS(*api, submit_draw_commands)) return;
    command.kind = CRIMSON_DRAW_FILL_RECT;
    command.left = 36.0f; command.top = 36.0f; command.right = 296.0f; command.bottom = 78.0f;
    command.color.r = 20; command.color.g = 20; command.color.b = 20; command.color.a = 190;
    api->submit_draw_commands(&command, 1);
}
```

Example (C), two-stop gradient:

```c
CrimsonDrawCommand fade = {0};
fade.kind = CRIMSON_DRAW_FILL_RECT_GRADIENT;
fade.left = 36.0f; fade.top = 84.0f; fade.right = 296.0f; fade.bottom = 116.0f;
fade.color.r = 249; fade.color.g = 213; fade.color.b = 152; fade.color.a = 160;   /* first stop */
fade.color_secondary.r = 249; fade.color_secondary.g = 213; fade.color_secondary.b = 152;   /* second stop */
fade.gradient_vertical = 1.0f;   /* 0 fades left to right */
api->submit_draw_commands(&fade, 1);   // returns 0 on a host older than the kind
```

Example (C++):

```cpp
crimson::DrawList batch;
batch.Rect({36, 36}, {296, 78}, {{20, 20, 20, 190}}, 4);
batch.Gradient({36, 84}, {296, 116}, {249, 213, 152, 160}, {249, 213, 152, 0});
batch.Text({48, 40}, {284, 74}, "HUD Active");
client.Submit(batch);   // clears the list after submission
```

See also: [Submitting commands](Overlays.md#submitting-commands), [C++ drawing batches](Overlays.md#c-drawing-batches), [Curves and textured meshes](Overlays.md#curves-and-textured-meshes).

#### Text style parameters (CrimsonDrawTextParams)

Text commands (CRIMSON_DRAW_TEXT_UTF8 / CRIMSON_DRAW_TEXT_WIDE) take an optional text_style pointer to a CrimsonDrawTextParams. The structure is versioned by its first field: **always set struct_size to sizeof(CrimsonDrawTextParams)** before filling the rest. The host guards every field read by struct_size and the field offset (the CRIMSON_TEXT_PARAMS_HAS(params, member) macro mirrors this check), so a shorter block simply lacks the tail fields.

Earlier hosts and mods used a 40-byte layout with no struct_size and font_size at offset 0 (CRIMSON_DRAW_TEXT_PARAMS_LEGACY_BYTES). A current host still accepts those blocks: it probes the first 32-bit word and treats a value inside a plausible struct-size window as the versioned layout, anything else as the legacy layout (a legacy block's first word is the font_size float bit pattern, which no sane font size lands inside the window). Legacy callers keep their exact old behavior and the new tail fields read as zero, so old binaries keep working unchanged. The one rule for new code: fill struct_size, otherwise the host cannot tell your block apart from a legacy one and reads font_size from the wrong offset. The C++ wrapper does this for you: crimson::TextStyle fills struct_size in Apply, and Client::Text(text, x, y, w, h, style) takes a TextStyle directly.

Fields, in order: struct_size, font_size (<=0 defaults to 18), color (NULL defaults to pure white), shadowed (1 enables the 2px #181818 native shadow; a null params pointer defaults the shadow to on), text_alignment (0 leading, 1 center, 2 trailing), paragraph_alignment (0 near, 1 center, 2 far), custom_font_family (NULL binds the extracted game font), then the tail fields below.

- bold (uint32_t): when non-zero, glyphs are rasterized with synthetic bold — the host expands the FreeType outline by about 1/24 em before rendering. Advances and reported metrics are unchanged, so layout and measure_text results are identical to non-bold text; bitmap-only faces without an outline stay as they are.
- stroke_width (float): vector stroke width in logical pixels, scaled to device pixels by the active draw transform and rounded up to a whole-pixel dilation radius (minimum 1px, capped at 16 device pixels). When > 0, the text is stroked with stroke_color **in addition to** the fill — the stroke is emitted under the fill glyphs. <= 0 or a non-finite value disables the stroke. The stroke reuses the host's max-coverage dilation kernel (the same kernel the game's own 1px keyguide stroke uses), generalized to the requested radius.
- stroke_color (CrimsonColorRGBA): the stroke color, read only when stroke_width > 0.
- reserved (uint32_t): alignment padding that keeps no_wrap past the previous structure size; always leave it zero.
- no_wrap (uint32_t): wrapping mode. 0 (the default) wraps text inside the given width, preserving the behavior every earlier host had; non-zero disables word wrapping (NoWrap) — text that exceeds the width stays on a single line and is clipped instead of folding onto multiple lines. Status labels, info cards and similar one-line readouts should set this to 1. measure_text honors the same mode, so measurement and drawing never disagree. Older hosts ignore the field behind the struct_size guard and keep wrapping.

measure_text (slot 133) accepts the same block; bold and stroke do not change the reported layout metrics, while no_wrap changes them exactly as it changes drawing (a no-wrap measure reports the single-line width, which can exceed max_width). Example (C++):

```cpp
crimson::TextStyle style;
style.fontSize = 18.0f;
style.bold = true;
style.strokeWidth = 1.5f;
style.strokeColor = CrimsonColorRGBA{0, 0, 0, 255};
style.noWrap = true; // single-line label: clip instead of wrapping
client.Text(L"HUD", 40.0f, 40.0f, 200.0f, 32.0f, style);
```

### 130. draw_editor

```c
uint32_t (*draw_editor)(CrimsonTextEditorHandle editor, float x, float y, float width, float height, const CrimsonTextEditorStyle* style);
```

C++ wrapper: crimson::TextEditor::Draw(float x, float y, float w, float h, const style*)

Purpose: Draws and processes a text editor inside the current render callback, returning what happened to the field this frame.

Parameters: the editor handle, a rectangle in virtual menu coordinates and an optional style. A null style uses the host defaults. Use menu design units, since editors live inside menu content rather than the game overlay.

Returns: a bitmask of CrimsonTextEditorResult: CRIMSON_EDITOR_CHANGED (1), CRIMSON_EDITOR_COMMITTED (2), CRIMSON_EDITOR_CANCELLED (4) and CRIMSON_EDITOR_FOCUSED (8); 0 when nothing was drawn or the call is outside a drawing callback. Hosts without the slot draw nothing and the wrapper returns 0.

Ownership: the editor handle stays valid and yours; the style and any font_family in it are borrowed for the call.

Example (C):

```c
static uint32_t DrawNoteEditor(const CrimsonModMenuApiV1* api, CrimsonTextEditorHandle editor) {
    if (!api || !CRIMSON_API_HAS(*api, draw_editor)) return 0;
    const uint32_t flags = api->draw_editor(editor, 60.0f, 120.0f, 400.0f, 48.0f, NULL);
    if (flags & CRIMSON_EDITOR_COMMITTED) { /* read the text and close the page */ }
    return flags;
}
```

Example (C++):

```cpp
const uint32_t flags = editor.Draw(ctx.left + 24.0f, ctx.top + 64.0f, 360.0f, 44.0f);
if (flags & CRIMSON_EDITOR_CANCELLED) app.ClosePage();
```

See also: [Editor operations and lifecycle](Text.md#editor-operations--lifecycle), [Render thread requirements](Safety.md#render-thread-requirements).

### 132. set_draw_layer

```c
int (*set_draw_layer)(const char* mod_id, const char* layer_id, const CrimsonDrawLayer* config);
```

C++ wrapper: crimson::Client::SetLayer(mod, id, layer), Client::RemoveLayer(mod, id), Mod::SetOverlay(layer, config), App::SetOverlay(...), App::SetOverlayEnabled(...), App::RemoveOverlay(...)

Purpose: Adds, updates or removes a drawing layer. A command layer submits primitives from its on_render; a native layer supplies a present callback for the host Present backend.

Parameters: mod_id, a stable layer_id and a CrimsonDrawLayer with struct_size equal to sizeof(CrimsonDrawLayer), an embedded CrimsonOverlayLayer (fields, display_name, on_render, user_data, z_order, enabled), an optional present callback and an optional CrimsonCallbackLifetime. Use CRIMSON_OVERLAY_CONTENT for a new layer so player preferences survive; CRIMSON_OVERLAY_ORDER and CRIMSON_OVERLAY_ENABLED alone update one property; CRIMSON_OVERLAY_ALL sets everything. CRIMSON_OVERLAY_PRE_FG is accepted alongside CRIMSON_OVERLAY_CONTENT for ABI compatibility and has no separate effect because UI Hook already records into the game UI frame. When fields contains CRIMSON_OVERLAY_CONTENT, supply on_render, present, or both. Without CONTENT, present and lifetime must both be absent, so a partial update cannot change the callback. A null config removes the layer.

Returns: 1 when stored or removed, 0 for a null mod or ID, a short struct_size, neither callback with CONTENT, present or lifetime without CONTENT, or an unknown mod. Hosts without the slot leave layers unavailable, and the SDK falls back to the retired set_overlay_layer only for old sources.

Ownership: with lifetime set, the host takes one reference before accepting the layer and releases it after the last snapshot or queued callback; keep your own reference until the call returns. Without lifetime, keep user_data alive until you remove the layer and every in-flight callback has finished. Never wait for removal inside a draw callback.

Example (C):

```c
static void RenderHud(const char* layer_id, const CrimsonOverlayRenderContext* ctx, void* user);

static int RegisterHud(const CrimsonModMenuApiV1* api, void* state) {
    CrimsonDrawLayer config = {0};
    if (!api || !CRIMSON_API_HAS(*api, set_draw_layer)) return 0;
    config.struct_size = sizeof(config);
    config.layer.fields = CRIMSON_OVERLAY_ALL;
    config.layer.display_name = "Session HUD";
    config.layer.on_render = &RenderHud;
    config.layer.user_data = state;
    config.layer.z_order = 10;
    config.layer.enabled = 1;
    return api->set_draw_layer("example_mod", "hud", &config);
}
```

Example (C++):

```cpp
CrimsonDrawLayer config{sizeof(config)};
config.layer.fields = CRIMSON_OVERLAY_CONTENT;
config.layer.display_name = "Session HUD";
config.layer.on_render = &RenderHud;
config.layer.user_data = &state;
client.SetLayer("example_mod", "hud", config);
client.RemoveLayer("example_mod", "hud");
```

See also: [Registering a layer](Overlays.md#registering-a-layer), [Lifetime](Overlays.md#lifetime), [Which backend draws my layer?](Overlays.md#which-backend-draws-my-layer).

### 133. measure_text

```c
int (*measure_text)(const char* utf8, const wchar_t* wide, const CrimsonDrawTextParams* params,
                    float max_width, float max_height, CrimsonTextMetrics* out);
```

Measure the host layout inside or outside a draw callback. Set just one text pointer. params may be null. A nonpositive width or height leaves that axis unconstrained. Initialize out->struct_size to sizeof(CrimsonTextMetrics). A successful call writes the width, height and line count. Check CRIMSON_API_HAS before using the slot. Text and style are borrowed until the call returns.

```c
CrimsonTextMetrics metrics = {0};
metrics.struct_size = sizeof(metrics);
if (CRIMSON_API_HAS(*api, measure_text)) {
    api->measure_text("Demo active", NULL, NULL, 280.0f, 0.0f, &metrics);
}
```

The matching C++ overloads are Client::MeasureText for UTF-8 and wide text. See [text measurement](Fonts.md#measuring-text).

### 134. create_image

```c
uint64_t (*create_image)(const uint8_t* pixels, uint32_t width, uint32_t height, uint32_t stride,
                         uint32_t byte_count);
```

C++ wrapper: crimson::Client::CreateImage(pixels, width, height, stride, byte_count), which returns a crimson::ResidentImage; the ResidentImage constructor, Release() and destructor reach the same two slots.

Purpose: Registers a resident image. The pixels are uploaded here and nowhere else; the returned identity is then drawn once per frame by a CRIMSON_DRAW_IMAGE command submitted through submit_draw_commands, and that command carries no pixels. CRIMSON_DRAW_BGRA instead re-sends the full pixel block on every submission, so artwork that is redrawn every frame, such as row materials, should be registered once here.

Parameters: pixels points at premultiplied BGRA8 rows, width and height are non-zero, stride is at least width * 4, and byte_count covers every row (stride * height must fit within byte_count). The resident image atlas is a texture array of independent 2048 by 2048 BGRA8 slices (16 MiB each) separate from the glyph atlas. It starts with one slice and adds a slice whenever the current slice no longer fits a new registration, so numerous registrations keep succeeding as mods accumulate. A single image fits within one slice, so width and height each stay within 2048 pixels, and an image larger than that fails registration.

Returns: a non-zero image identity on success and 0 on failure (invalid arguments, an image larger than one slice, an atlas that reached its slice cap, or an older host without the slot). An older host exposes a null pointer, so the call cannot be made; crimson::Client::CreateImage then returns an invalid ResidentImage whose Id() is 0.

Ownership: the host copies the pixels before returning, so the caller may free its buffer when the call returns. The identity stays valid across frames until destroy_image; register a given image once rather than every frame, keep the identity for the session and release it on unload.

Example (C):

```c
static uint64_t RegisterBadge(const CrimsonModMenuApiV1* api, const uint8_t* pixels,
                              uint32_t width, uint32_t height) {
    if (!api || !pixels || !width || !height) return 0;
    if (!CRIMSON_API_HAS(*api, create_image)) return 0;
    return api->create_image(pixels, width, height, width * 4u, width * height * 4u);
}
```

Example (C++):

```cpp
crimson::ResidentImage badge = client.CreateImage(pixels.data(), width, height, width * 4u, width * height * 4u);
if (badge.Valid()) {
    batch.Image({200, 400}, {360, 460}, badge);   // CRIMSON_DRAW_IMAGE: no pixels re-sent
}
```

See also: [Images](Drawing-API.md#6-images), [submit_draw_commands](#129-submit_draw_commands), [destroy_image](#135-destroy_image).

### 135. destroy_image

```c
void (*destroy_image)(uint64_t image_id);
```

C++ wrapper: crimson::ResidentImage::Release() and the crimson::ResidentImage destructor.

Purpose: Releases a resident image registered by create_image and frees its space in the host's image atlas.

Parameters: image_id, the identity returned by create_image. An unknown or already released identity is ignored, so releasing twice is safe.

Returns: nothing. An older host without the slot exposes a null pointer and the call cannot be made; the C++ wrapper simply skips the release.

Ownership: the identity is invalid once the call returns. A batch that still draws a released identity with CRIMSON_DRAW_IMAGE makes submit_draw_commands return 0, so stop drawing the image before releasing it.

Example (C):

```c
static void ReleaseBadge(const CrimsonModMenuApiV1* api, uint64_t image_id) {
    if (api && image_id && CRIMSON_API_HAS(*api, destroy_image)) api->destroy_image(image_id);
}
```

Example (C++):

```cpp
badge.Release();   // optional: the destructor also releases, and a repeated Release is a no-op
```

See also: [Images](Drawing-API.md#6-images), [create_image](#134-create_image), [update_image](#150-update_image).

### 150. update_image

```c
int (*update_image)(uint64_t image_id, const uint8_t* pixels, uint32_t width, uint32_t height,
                    uint32_t stride, uint32_t byte_count);
```

C++ wrapper: crimson::ResidentImage::Update and crimson::Client::UpdateImage.

Purpose: Updates the premultiplied BGRA8 pixels of an existing resident image in place without allocating a new atlas slot. The host overwrites the existing atlas region and uploads only the dirty rectangle on frames where the image changed.

Parameters: image_id from create_image; pixels, width, height, stride and byte_count with the same rules as create_image, where width and height must match the dimensions given at creation.

Returns: 1 on success, or 0 if the identity is unknown, dimensions do not match, pointers or byte bounds are invalid, or the host lacks the slot.

<!-- sdk-tabs:start -->
#### Latest C++ SDK (Recommended)

```cpp
// Update a 640x360 resident image in place when a new frame is ready.
const uint32_t stride = 640u * 4u;
if (!previewImage.Update(framePixels.data(), 640u, 360u, stride, stride * 360u)) {
    // Handle failure or re-create the resident image if dimensions changed.
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
// Legacy 1.1.0 callers check the slot directly on the API v1 table.
const uint32_t stride = 640u * 4u;
if (CRIMSON_API_HAS(*api, update_image)) {
    api->update_image(imageId, framePixels.data(), 640u, 360u, stride, stride * 360u);
}
```

#### C API

```c
static int UpdatePreview(const CrimsonModMenuApiV1* api, uint64_t image_id,
                         const uint8_t* pixels, uint32_t width, uint32_t height) {
    uint32_t stride = width * 4u;
    if (!api || !image_id || !CRIMSON_API_HAS(*api, update_image)) return 0;
    return api->update_image(image_id, pixels, width, height, stride, stride * height);
}
```
<!-- sdk-tabs:end -->

See also: [Images](Drawing-API.md#6-images), [create_image](#134-create_image), [destroy_image](#135-destroy_image).

### 136. get_output_color_info

Use this query to choose how to handle output colors. All three examples use the same CrimsonModMenuApiV1 table with API v1 and registration ABI v1. Connect the client or acquire the table at startup, then check the slot before calling it. An older host may omit the slot.

Pass a writable CrimsonOutputColorInfo with struct_size set to sizeof(CrimsonOutputColorInfo). A null pointer or a smaller structure returns 0. A return value of 1 means the host filled the structure synchronously. The caller owns the copied values and can query again after a display or HDR change.

| Field | Meaning |
| --- | --- |
| hdr_mode | 0 for SDR, 1 for linear scRGB with FP16, 2 for HDR10 with PQ encoding |
| paper_white_nits | Luminance of the SDR reference white in nits |
| color_space | DXGI_COLOR_SPACE_TYPE value, or 0xFFFFFFFF when the presentation backend has no known color space |

An unknown color space is a successful query. Keep the current color policy in that case and retry on a later frame. These helpers leave the previous result intact on failure. The query requires no registration callback, persistent configuration or resource cleanup. Stop querying before disconnecting the client.

<!-- sdk-tabs:start -->
#### Latest C++ SDK (Recommended)

```cpp
#include "crimson_mod_menu.hpp"

bool ReadOutput(const crimson::v1::Client& client, CrimsonOutputColorInfo& result) {
    const auto& api = client.Api();
    CrimsonOutputColorInfo next{};
    next.struct_size = sizeof(next);
    if (!CRIMSON_API_HAS(api, get_output_color_info) || !api.get_output_color_info(&next))
        return false;
    result = next;
    return true;
}
```

#### Legacy 1.1.0 C++ SDK

```cpp
#include "crimson_mod_menu.hpp"

bool ReadOutput(const CrimsonModMenuApiV1* api, CrimsonOutputColorInfo& result) {
    CrimsonOutputColorInfo next{};
    next.struct_size = sizeof(next);
    if (!api || !CRIMSON_API_HAS(*api, get_output_color_info) || !api->get_output_color_info(&next))
        return false;
    result = next;
    return true;
}
```

#### C API

```c
#include "crimson_mod_menu_api.h"

int ReadOutput(const CrimsonModMenuApiV1* api, CrimsonOutputColorInfo* result) {
    CrimsonOutputColorInfo next = {0};
    next.struct_size = sizeof(next);
    if (!result || !api || !CRIMSON_API_HAS(*api, get_output_color_info) ||
        !api->get_output_color_info(&next)) return 0;
    *result = next;
    return 1;
}
```
<!-- sdk-tabs:end -->

### 151. get_font_size_info

```c
int (*get_font_size_info)(CrimsonFontSizeInfo* out_info);
```

C++ wrapper: crimson::Mod::GetFontSizeInfo, crimson::Mod::GetMinFontSize, crimson::Mod::ApplyMinFontSize, crimson::App::GetFontSizeInfo, crimson::App::GetMinFontSize, and crimson::App::ApplyMinFontSize.

Purpose: Queries the active minimum font size in pixels and the game minimum font size setting read from the game option XML. When Follow Game Font Size is enabled, min_font_size equals game_min_font_size (range 15 through 24, default 15). When Follow Game Font Size is disabled, min_font_size reflects the manual Minimum Font Size slider (15 through 24). Crimson Mod Menu raises any UI font size smaller than min_font_size up to min_font_size while leaving larger sizes unchanged.

Parameters: out_info must be non-null with out_info->struct_size initialized to sizeof(CrimsonFontSizeInfo).

Returns: 1 when filled, or 0 when out_info is null, struct_size is smaller than sizeof(CrimsonFontSizeInfo), or the host lacks the slot.

Ownership: fills caller-owned storage synchronously; callable from any thread.

<!-- sdk-tabs:start -->
#### Latest C++ SDK (Recommended)

```cpp
CrimsonFontSizeInfo fontSize{};
if (app.GetFontSizeInfo(fontSize)) {
    const float adjusted = app.ApplyMinFontSize(17.0f);
}
// Or read the active minimum font size directly (falls back to 15 on older hosts).
const int minPx = app.GetMinFontSize();
```

#### Legacy 1.1.0 C++ SDK

```cpp
CrimsonFontSizeInfo fontSize{};
fontSize.struct_size = sizeof(fontSize);
int minPx = 15;
if (api && CRIMSON_API_HAS(*api, get_font_size_info) && api->get_font_size_info(&fontSize)) {
    minPx = fontSize.min_font_size;
}
```

#### C API

```c
static float ApplyHostMinFontSize(const CrimsonModMenuApiV1* api, float base_size) {
    CrimsonFontSizeInfo info = {0};
    info.struct_size = sizeof(info);
    if (api && CRIMSON_API_HAS(*api, get_font_size_info) && api->get_font_size_info(&info)) {
        const float min_size = (float)info.min_font_size;
        return base_size >= min_size ? base_size : min_size;
    }
    return base_size;
}
```
<!-- sdk-tabs:end -->

## 7. Charts

Charts attach to a CRIMSON_CONTROL_LONG_TEXT row that is already registered. The host draws the chart in place of the row body and keeps the ring buffers, so a mod streams samples instead of rebuilding rows. On a host without these slots the row still shows its title and description text. See [Charts](Charts.md).

### 36. set_item_chart

```c
CrimsonModMenuSetItemChartFn set_item_chart;
// typedef int (*CrimsonModMenuSetItemChartFn)(const char* mod_id, const char* tab_key, const char* item_key, const CrimsonChart* chart);
```

C++ wrapper: crimson::Mod::SetItemChart(tab, item, chart), ItemBuilder::Chart(...)

Purpose: Creates or replaces the chart drawn on one LONG_TEXT row: line, area or bar series with fixed or auto-scaled bounds.

Parameters: CrimsonChart with struct_size equal to sizeof(CrimsonChart), kind (CRIMSON_CHART_LINE, CRIMSON_CHART_AREA, CRIMSON_CHART_BARS), flags (CRIMSON_CHART_FIXED_Y_MIN 1, CRIMSON_CHART_FIXED_Y_MAX 2, CRIMSON_CHART_SPLIT_SERIES 4 for one column per series), height_rows 1 to CRIMSON_CHART_MAX_HEIGHT_ROWS (8, with 0 meaning 3), y_min, y_max, value_format that is empty or holds exactly one %f/%g conversion such as "%.1f ms", and a series array of at most CRIMSON_CHART_MAX_SERIES (4) entries with series_count. Each CrimsonChartSeries has label, values from oldest to newest, value_count, a ring capacity of 1 to CRIMSON_CHART_MAX_POINTS (512) where 0 means max(CRIMSON_CHART_DEFAULT_POINTS, value_count), and a color whose alpha 0 selects the theme palette. A mod may keep at most CRIMSON_CHART_MAX_PER_MOD (256) charts. A null chart removes it.

Returns: 1 when the chart was stored, 0 for a null argument, a wrong struct_size, an over-limit series or point count, a malformed value_format, a target row that is not a loaded LONG_TEXT item, or an unknown mod. Hosts without the slot show the row text and the wrapper reports false.

Ownership: the host copies all input - labels, values and colours - before returning, so the series array and sample buffers may be local. Non-finite samples are stored as gaps and skipped when drawing and scaling. Samples pushed later belong to the host's copy, not to your array.

Example (C):

```c
static int AttachFrameChart(CrimsonModMenuApiV1* api, const float* samples, uint32_t count) {
    CrimsonChartSeries series = {0};
    CrimsonChart chart = {0};
    series.label = "Frame";
    series.values = samples;
    series.value_count = count;
    series.capacity = 120;               /* ring buffer keeps the newest 120 samples */
    chart.struct_size = sizeof(chart);
    chart.kind = CRIMSON_CHART_LINE;
    chart.flags = CRIMSON_CHART_FIXED_Y_MIN;
    chart.height_rows = 3;
    chart.y_min = 0.0f;
    chart.value_format = "%.1f ms";
    chart.series = &series;
    chart.series_count = 1;
    if (!CRIMSON_API_HAS(*api, set_item_chart)) return 0;
    return api->set_item_chart("example_mod", "tab_general", "General.PerfChart", &chart);
}
```

Example (C++):

```cpp
static const float kFrame[] = {16.2f, 16.6f, 15.8f};
const CrimsonChartSeries series[] = { {"Frame", kFrame, 3, 32, {}, 0} };
const CrimsonChart chart{sizeof(chart), CRIMSON_CHART_LINE, CRIMSON_CHART_FIXED_Y_MIN, 3, 0.0f, 0.0f,
                         "%.1f ms", series, 1, 0};
mod.SetItemChart("tab_general", "General.PerfChart", &chart);
```

See also: [The placeholder row](Charts.md#the-placeholder-row), [Configuring and replacing charts](Charts.md#configuring--replacing-charts), [Independent plots in one row](Charts.md#independent-plots-in-one-row).

### 37. push_chart_sample

```c
CrimsonModMenuPushChartSampleFn push_chart_sample;
// typedef int (*CrimsonModMenuPushChartSampleFn)(const char* mod_id, const char* tab_key, const char* item_key, uint32_t series_index, float value);
```

C++ wrapper: crimson::Mod::PushChartSample(tab, item, series, value), App::PushChartSample(...)

Purpose: Appends one sample to an already configured chart series, overwriting the oldest value once the ring buffer is full. It triggers no page rebuild, so a worker can call it at high frequency.

Parameters: mod_id, tab_key, item_key, a zero-based series_index below the chart's series_count, and a float sample. A non-finite value is stored as a gap.

Returns: 1 when the sample was appended, 0 for a null argument, an unknown item, a series index outside the configured chart, or an unknown mod. On a host without the slot there is no chart to append to, and the wrapper reports false.

Ownership: nothing is retained but the value itself; the call is safe from any thread, including inside host callbacks. Samples live in the host's ring buffer until they age out or the chart is replaced.

Example (C):

```c
static int PushFrameTime(const CrimsonModMenuApiV1* api, float frame_ms) {
    if (!api || !CRIMSON_API_HAS(*api, push_chart_sample)) return 0;
    return api->push_chart_sample("example_mod", "tab_general", "General.PerfChart", 0, frame_ms);
}
```

Example (C++):

```cpp
// Call once per frame from any thread; the host appends to its own ring buffer.
mod.PushChartSample("tab_general", "General.PerfChart", 0, LastFrameMilliseconds());
```

See also: [Streaming samples](Charts.md#streaming-samples), [Appearance](Charts.md#appearance).

## 8. Toasts

Toasts are host-drawn notifications that capture no input and stay visible while the menu is closed. Crimson Mod Menu uses overwrite mode: each new Toast immediately cancels and replaces any active notification, so only the newest one is kept, and timing starts at first render. Two style groups share one structure: CRIMSON_TOAST_SHORT shows a single line, CRIMSON_TOAST_PANEL and CRIMSON_TOAST_EVENT accept a title, subtitle and multiline body. See [Toasts](Toasts.md).

### 38. show_toast

```c
CrimsonModMenuShowToastFn show_toast;
// typedef CrimsonToastHandle (*CrimsonModMenuShowToastFn)(const char* mod_id, const CrimsonToast* toast);
```

C++ wrapper: crimson::Mod::ShowToast(const CrimsonToast&), Mod::ShowToast(message, title, style, duration_ms, subtitle), App::Toast(...)

Purpose: Shows one notification immediately, cancelling and replacing any active or pending notification. A Toast carries no icon and keeps the game's native title colour.

Parameters: CrimsonToast with struct_size set to exactly sizeof(CrimsonToast) (or the legacy CRIMSON_TOAST_BYTES_V1, 40, which omits subtitle), style, title, message, duration_ms (fully displayed phase, 1 to 60000), fade_in_ms and fade_out_ms (0 to 60000, 0 completes that phase immediately), and reserved set to 0. UTF-8 text caps are CRIMSON_TOAST_MAX_TEXT_BYTES (1024) for message, CRIMSON_TOAST_MAX_TITLE_BYTES (256) for title and CRIMSON_TOAST_MAX_SUBTITLE_BYTES (256) for subtitle. SHORT uses only message and requires an empty title and subtitle; subtitle applies to PANEL and EVENT only. Overwrite mode keeps only the newest notification globally, so a newer submission from any mod invalidates the previous handle; the legacy CRIMSON_TOAST_MAX_PER_MOD (8) and CRIMSON_TOAST_MAX_TOTAL (32) constants are retained for source compatibility but not enforced. CrimsonToastDefaults() fills the common case: 3000 ms hold with 500 ms transitions.

Returns: a non-zero CrimsonToastHandle on success, 0 for invalid arguments, notifications disabled in configuration, an unregistered mod, handle exhaustion, or an older host without the slot. Call it from ordinary threads and never from DllMain.

Ownership: every string is copied before the call returns. The handle identifies the Toast for update_toast, dismiss_toast and cancel_toast; a newer show_toast from any mod invalidates the previous handle, and unregistering or re-registering the mod clears all of its Toasts, so drop stored handles at those points.

Example (C):

```c
static CrimsonToastHandle NotifySaved(CrimsonModMenuApiV1* api) {
    CrimsonToast toast = CrimsonToastDefaults();
    toast.style = CRIMSON_TOAST_SHORT;
    toast.message = "Settings saved";
    if (!CRIMSON_API_HAS(*api, show_toast)) return 0;
    return api->show_toast("example_mod", &toast);
}
```

Example (C++):

```cpp
const CrimsonToastHandle handle = mod.ShowToast("Settings saved");                 // SHORT
const CrimsonToastHandle panel = mod.ShowToast("Demo triggered", "Demo", UINT32_MAX, 4000);
```

See also: [Styles and timing](Toasts.md#styles--timing), [Operations and updates](Toasts.md#operations--updates).

### 39. cancel_toast

```c
CrimsonModMenuCancelToastFn cancel_toast;
// typedef int (*CrimsonModMenuCancelToastFn)(const char* mod_id, CrimsonToastHandle handle);
```

C++ wrapper: crimson::Mod::CancelToast(handle), App::CancelToast(handle)

Purpose: Removes one of the mod's own Toasts immediately, without an exit animation. Use it when the situation a Toast describes no longer applies.

Parameters: mod_id and the handle returned by show_toast. Only the owning mod may cancel a handle.

Returns: 1 when the Toast was removed, 0 when the handle is unknown, belongs to another mod, or the host lacks the slot.

Ownership: the handle becomes invalid after a successful call. No string or pointer is retained.

Example (C):

```c
static int CancelSavedToast(const CrimsonModMenuApiV1* api, CrimsonToastHandle handle) {
    if (!api || !handle || !CRIMSON_API_HAS(*api, cancel_toast)) return 0;
    return api->cancel_toast("example_mod", handle);
}
```

Example (C++):

```cpp
mod.CancelToast(handle);
```

See also: [Operations and updates](Toasts.md#operations--updates), [dismiss_toast](#47-dismiss_toast).

### 46. update_toast

```c
int (*update_toast)(const char* mod_id, CrimsonToastHandle toast, const CrimsonToast* options);
```

C++ wrapper: crimson::Mod::UpdateToast(handle, toast), App::UpdateToast(handle, toast)

Purpose: Replaces the text or timing of a Toast that is still live, for example to show progress on the active notification. Ownership of the handle is verified before anything changes.

Parameters: mod_id, the handle and a complete CrimsonToast that follows the same struct_size, text-cap and style rules as show_toast.

Returns: 1 when the update was accepted, 0 for a null argument, a foreign or expired handle, an invalid descriptor, or an older host without the slot.

Ownership: text and options are copied before returning; the handle stays valid and may later be dismissed or cancelled.

Example (C):

```c
static int UpdateProgressToast(const CrimsonModMenuApiV1* api, CrimsonToastHandle handle, const char* text) {
    CrimsonToast toast = CrimsonToastDefaults();
    toast.style = CRIMSON_TOAST_SHORT;
    toast.message = text;
    if (!api || !handle || !CRIMSON_API_HAS(*api, update_toast)) return 0;
    return api->update_toast("example_mod", handle, &toast);
}
```

Example (C++):

```cpp
CrimsonToast toast = CrimsonToastDefaults();
toast.style = CRIMSON_TOAST_PANEL;
toast.title = "Scanning";
toast.message = "42%";
mod.UpdateToast(handle, toast);
```

See also: [Operations and updates](Toasts.md#operations--updates).

### 47. dismiss_toast

```c
int (*dismiss_toast)(const char* mod_id, CrimsonToastHandle toast);
```

C++ wrapper: crimson::Mod::DismissToast(handle), App::DismissToast(handle)

Purpose: Requests the normal exit animation for a live Toast, so it disappears the way a finished notification does.

Parameters: mod_id and the handle. Ownership is verified, so a foreign handle is refused.

Returns: 1 when dismissal was requested, 0 for a null or foreign handle, or an older host without the slot.

Ownership: the handle ends after the exit animation; keep no further references to it.

Example (C):

```c
static int DismissWhenDone(const CrimsonModMenuApiV1* api, CrimsonToastHandle handle) {
    if (!api || !handle || !CRIMSON_API_HAS(*api, dismiss_toast)) return 0;
    return api->dismiss_toast("example_mod", handle);
}
```

Example (C++):

```cpp
mod.DismissToast(handle);
```

See also: [Operations and updates](Toasts.md#operations--updates), [Lifetime and thread responsibilities](Toasts.md#lifetime--thread-responsibilities).

## 9. Dialogs

Dialogs and knowledge popups are independent of the menu: they stay usable while the menu is closed, they queue, and their result callbacks run once on the render thread. The host keeps up to 64 outstanding requests and pending results across show_dialog, knowledge popups and input prompts. See [Dialogs](Dialogs.md).

### 23. show_dialog

```c
CrimsonDialogHandle (*show_dialog)(const char* mod_id, const CrimsonDialogOptions* options);
```

C++ wrapper: crimson::Mod::ShowDialog(options), Mod::ShowMessage(...), App::ShowDialog(title, message, ...)

Purpose: Queues a native yes and no dialog with optional custom labels and optional long-press timings.

Parameters: CrimsonDialogOptions with title, message (required), optional yes_text and no_text, yes_hold_ms and no_hold_ms where 0 means a normal click and a positive value requires holding that action for the given milliseconds, on_result and user_data. Esc and controller B follow the no-button duration. Strings are copied on submission.

Returns: a non-zero CrimsonDialogHandle when accepted; 0 for an invalid owner, an empty message, a full queue (64 requests) or an older host without the slot. Every version 1 host provides this slot, since it is part of the base prefix.

Ownership: the descriptor and its strings are copied at submission. The result callback runs once on the render thread with CRIMSON_DIALOG_YES, CRIMSON_DIALOG_NO or CRIMSON_DIALOG_CANCELLED; keep it brief and never unload the mod inside it.

Example (C):

```c
static void OnResult(CrimsonDialogHandle dialog, CrimsonDialogResult result, void* user) {
    (void)dialog; *(int*)user = (int)result;
}

static CrimsonDialogHandle Confirm(CrimsonModMenuApiV1* api, int* last_result) {
    CrimsonDialogOptions options = {0};
    options.title = "Reset settings?";
    options.message = "This restores every default value.";
    options.yes_text = "Reset";
    options.no_hold_ms = 1000;                 /* hold to decline */
    options.on_result = &OnResult;
    options.user_data = last_result;
    if (!CRIMSON_API_HAS(*api, show_dialog)) return 0;
    return api->show_dialog("example_mod", &options);
}
```

Example (C++):

```cpp
const CrimsonDialogHandle handle = mod.ShowMessage("Reset settings?", "This restores every default value.",
                                                   "Reset", nullptr, &OnResult, &last_result, 0, 1000);
```

See also: [show_dialog](Dialogs.md#show_dialog), [Hold behavior and results](Dialogs.md#hold-behavior--results).

### 24. close_dialog

```c
int (*close_dialog)(const char* mod_id, CrimsonDialogHandle dialog);
```

C++ wrapper: crimson::Mod::CloseDialog(dialog), App::CloseDialog(dialog)

Purpose: Cancels one of the mod's queued or visible dialogs, for example when the operation it belongs to timed out.

Parameters: mod_id and the handle from show_dialog, a knowledge popup or an input prompt. Only the owning mod may close a handle.

Returns: 1 when an outstanding request belonging to that owner was cancelled, 0 for a foreign or unknown handle. Cancellation queues CRIMSON_DIALOG_CANCELLED for render thread delivery. Every version 1 host provides this slot.

Ownership: the result callback still runs once with the cancelled result, so keep callback state alive until it has fired. Removing the mod clears its dialog requests and queued results.

Example (C):

```c
static int CancelOnTimeout(CrimsonModMenuApiV1* api, CrimsonDialogHandle handle) {
    if (!api || !handle || !CRIMSON_API_HAS(*api, close_dialog)) return 0;
    return api->close_dialog("example_mod", handle);
}
```

Example (C++):

```cpp
if (handle != 0) mod.CloseDialog(handle);
```

See also: [close_dialog](Dialogs.md#close_dialog), [Choosing a dialog API](Dialogs.md#choosing-a-dialog-api).

### 49. show_knowledge_popup

```c
CrimsonModMenuShowKnowledgePopupFn show_knowledge_popup;
// typedef CrimsonDialogHandle (*CrimsonModMenuShowKnowledgePopupFn)(const char* mod_id, const CrimsonKnowledgePopup* popup);
```

C++ wrapper: crimson::Mod::ShowKnowledgePopup(popup), App::ShowKnowledgePopup(category, title, message, ...)

Purpose: Shows the game's native knowledge panel: an optional large image, a category caption, a gold title and a beige body, with a single dismissal guide.

Parameters: CrimsonKnowledgePopup with struct_size equal to sizeof(CrimsonKnowledgePopup), required title and message, optional category and close_text, an optional CrimsonKnowledgePopupImage and the result callback. The image descriptor needs struct_size equal to sizeof(CrimsonKnowledgePopupImage), width and height each 1 to CRIMSON_KNOWLEDGE_IMAGE_MAX_EDGE (512), stride_bytes at least width * 4, byte_count covering the last row and top-down straight RGBA8 pixels. It shares the dialog queue, so it also counts against the 64 outstanding requests.

Returns: a non-zero CrimsonDialogHandle when accepted, 0 for a missing title or message, a bad image descriptor, a full queue, an unknown mod or a host without the slot.

Ownership: the popup and its strings are read during the call only, while the image pixels are copied before returning, so the pixel buffer may be freed immediately. User dismissal reports CRIMSON_DIALOG_NO; close_dialog reports CRIMSON_DIALOG_CANCELLED. The callback runs once on the render thread.

Example (C):

```c
static CrimsonDialogHandle ShowTip(CrimsonModMenuApiV1* api, const uint8_t* rgba, uint32_t w, uint32_t h) {
    CrimsonKnowledgePopupImage image = {0};
    CrimsonKnowledgePopup popup = {0};
    image.struct_size = sizeof(image);
    image.width = w; image.height = h; image.stride_bytes = w * 4;
    image.pixels_rgba8 = rgba; image.byte_count = (uint64_t)w * 4 * h;
    popup.struct_size = sizeof(popup);
    popup.category = "Demo panel";
    popup.title = "Reading the docs";
    popup.message = "Colored shapes mark the demo area.";
    popup.image = &image;
    if (!CRIMSON_API_HAS(*api, show_knowledge_popup)) return 0;
    return api->show_knowledge_popup("example_mod", &popup);
}
```

Example (C++):

```cpp
app.ShowKnowledgePopup("Demo panel", "Reading the docs", "Colored shapes mark the demo area.", &OnResult);
```

See also: [show_knowledge_popup](Dialogs.md#show_knowledge_popup), [Popup images](Dialogs.md#popup-images).

### 51. show_input_dialog

```c
CrimsonDialogHandle (*show_input_dialog)(const char* mod_id, const CrimsonInputDialogOptions* options);
```

C++ wrapper: crimson::Mod::ShowInputDialog(options), App::ShowInputDialog(title, initial_text, ...)

Purpose: Prompts the player for a single line of UTF-8 text and reports the accepted string through a result callback.

Parameters: CrimsonInputDialogOptions with struct_size, title, optional initial_text, max_bytes (UTF-8 bytes excluding the terminator; 0 uses 128 for single line, and the maximum is 131072), reserved set to 0, on_result and user_data.

Returns: a non-zero handle when accepted, 0 for an invalid descriptor, an unavailable or disabled mod, a full queue, or an older host without the slot.

Ownership: the options and text are copied at submission. The callback runs on the render thread and its text pointer is valid only during the callback: copy it immediately. CRIMSON_DIALOG_YES returns the accepted text, CRIMSON_DIALOG_NO and CRIMSON_DIALOG_CANCELLED return null. Unregistering outside a callback waits for active results, and a callback must never unload the mod or wait for a worker that is unregistering.

Example (C):

```c
static void OnText(CrimsonDialogHandle dialog, CrimsonDialogResult result, const char* text, void* user) {
    (void)dialog;
    if (result == CRIMSON_DIALOG_YES && text) strncpy((char*)user, text, 127);   /* copy inside the callback */
}

static CrimsonDialogHandle AskName(CrimsonModMenuApiV1* api, const char* initial, char* storage) {
    CrimsonInputDialogOptions options = {0};
    options.struct_size = sizeof(options);
    options.title = "Preset name";
    options.initial_text = initial;
    options.max_bytes = 128;
    options.on_result = &OnText;
    options.user_data = storage;
    if (!CRIMSON_API_HAS(*api, show_input_dialog)) return 0;
    return api->show_input_dialog("example_mod", &options);
}
```

Example (C++):

```cpp
CrimsonInputDialogOptions options{};
options.struct_size = sizeof(options);
options.title = "Preset name";
options.max_bytes = 128;
options.on_result = [](CrimsonDialogHandle, CrimsonDialogResult result, const char* text, void* user) {
    if (result == CRIMSON_DIALOG_YES && text) *static_cast<std::string*>(user) = text;
};
options.user_data = &g_preset_name;
mod.ShowInputDialog(options);
```

See also: [Single line and multiline input](Dialogs.md#single-line-and-multiline-input), [Choosing a dialog API](Dialogs.md#choosing-a-dialog-api).

### 52. show_multiline_input_dialog

```c
CrimsonDialogHandle (*show_multiline_input_dialog)(const char* mod_id, const CrimsonInputDialogOptions* options);
```

C++ wrapper: crimson::Mod::ShowMultilineInputDialog(options)

Purpose: The multiline variant of the input prompt, for notes and free-form text. It shares the structure, callback and queue with show_input_dialog, and confirms with Ctrl+Enter.

Parameters: the same CrimsonInputDialogOptions. With max_bytes set to 0 the default becomes 4096 bytes for multiline instead of 128; the ceiling of 131072 applies to both.

Returns: a non-zero handle when accepted, 0 for the same reasons as show_input_dialog. Hosts without the slot offer no multiline prompt.

Ownership: identical to show_input_dialog: text is valid only inside the callback and the options are copied at submission.

Example (C):

```c
static CrimsonDialogHandle AskNotes(CrimsonModMenuApiV1* api, CrimsonInputDialogResultFn on_result, void* user) {
    CrimsonInputDialogOptions options = {0};
    options.struct_size = sizeof(options);
    options.title = "Session notes";
    options.max_bytes = 4096;
    options.on_result = on_result;
    options.user_data = user;
    if (!CRIMSON_API_HAS(*api, show_multiline_input_dialog)) return 0;
    return api->show_multiline_input_dialog("example_mod", &options);
}
```

Example (C++):

```cpp
CrimsonInputDialogOptions options{};
options.struct_size = sizeof(options);
options.title = "Session notes";
options.max_bytes = 4096;
options.on_result = &OnText;
options.user_data = &g_notes;
mod.ShowMultilineInputDialog(options);
```

See also: [Single line and multiline input](Dialogs.md#single-line-and-multiline-input), [Editing features](Text.md#editing-features).

## 10. Fonts

The host resolves the game font for the active language and publishes it as copied metadata. Two older font slots are retired compatibility stubs; read the family with get_font_info instead. See [Fonts](Fonts.md).

### 32. copy_game_font

```c
CRIMSON_RETIRED_DRAW("Use get_font_info")
CrimsonModMenuCopyGameFontFn copy_game_font;
// typedef int (*CrimsonModMenuCopyGameFontFn)(wchar_t* family, uint32_t family_capacity, void** collection);
```

C++ wrapper: crimson::OwnedFont (Refresh), crimson::Client::FontInfo(...)

Purpose: Retired font copy. On a host that still implements it, it copied the loaded game font family into caller storage and returned an AddRef'ed IDWriteFontCollection for the caller to release. On a current host the slot is a callable stub that returns 0 and logs once per process.

Parameters: a wchar_t buffer with its capacity in wchar_t elements and an optional void** for an AddRef'ed collection.

Returns: 0 on every current host. The stub also clears valid output buffers, so never read them after the call. Use get_font_info (slot 131) for the family and revision, and build a collection with your own IDWriteFactory when you need one.

Ownership: on an old host the collection was yours to Release; on a current host nothing is returned and there is nothing to release.

Example (C):

```c
static int CopyFontRetired(CrimsonModMenuApiV1* api, wchar_t* family, uint32_t capacity) {
    if (!api || !CRIMSON_API_HAS(*api, copy_game_font)) return 0;
    return api->copy_game_font(family, capacity, NULL);   /* always 0 on a current host */
}
```

Example (C++):

```cpp
// crimson::OwnedFont keeps working for old sources but reports no font on a current host.
crimson::OwnedFont owned;
if (!owned.Refresh(client)) { /* keep the last family */ }
```

See also: [Borrowed and owned fonts](Fonts.md#font-information-lifetime), [drawing compatibility](Overlays.md#compatibility), [get_font_info](#131-get_font_info).

### 33. game_font_revision

```c
CRIMSON_RETIRED_DRAW("Use get_font_info")
CrimsonModMenuGameFontRevisionFn game_font_revision;
// typedef uint64_t (*CrimsonModMenuGameFontRevisionFn)(void);
```

C++ wrapper: crimson::Client::GameFontRevision() (deprecated), Client::FontInfo(...)

Purpose: Retired revision counter. It used to increment after font loading or a language change so callers knew when to copy the font again. The current stub always returns 0.

Parameters: none.

Returns: always 0 on a current host. Compare CrimsonFontInfo.revision from get_font_info instead, which increments for the same events.

Ownership: nothing is retained.

Example (C):

```c
static uint64_t RevisionRetired(CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, game_font_revision)) return 0;
    return api->game_font_revision();   /* always 0 on a current host */
}
```

Example (C++):

```cpp
CrimsonFontInfo info{};
info.struct_size = sizeof(info);
if (client.FontInfo(info) && info.revision != g_cached.revision) g_cached = info;
```

See also: [Host text, font changes and fallback](Fonts.md#host-text-font-changes-and-fallback), [get_font_info](#131-get_font_info).

### 131. get_font_info

```c
int (*get_font_info)(CrimsonFontInfo* info);
```

C++ wrapper: crimson::Client::FontInfo(CrimsonFontInfo&)

Purpose: Copies the game font family used for the active language and its revision counter. Use the revision to invalidate cached font metadata when the host font changes.

Parameters: a CrimsonFontInfo with struct_size set to sizeof(CrimsonFontInfo). On success the host fills revision and family, a null-terminated wide family name in a 256 element array.

Returns: 1 with copied metadata, 0 while game fonts are still being prepared, when the family name does not fit, or when a language change raced the copy. Retrying on a later frame is the documented behaviour. On a host without the slot the wrapper reports false and the mod keeps its last valid family.

Ownership: the caller owns the structure and receives no font object, so there is nothing to release. Re-copy when revision changes.

Example (C):

```c
static int SyncFont(const CrimsonModMenuApiV1* api, CrimsonFontInfo* cached) {
    CrimsonFontInfo next = {0};
    next.struct_size = sizeof(next);
    if (!api || !CRIMSON_API_HAS(*api, get_font_info)) return 0;
    if (!api->get_font_info(&next)) return 0;
    if (cached->revision != next.revision) *cached = next;
    return 1;
}
```

Example (C++):

```cpp
CrimsonFontInfo info{};
if (client.FontInfo(info)) {
    CreateTextFormats(info.family);   // rebuild cached formats when info.revision changes
}
```

See also: [Host text, font changes and fallback](Fonts.md#host-text-font-changes-and-fallback), [Font picker control](Fonts.md#font-picker-control), [Render callback](Overlays.md#render-callback).

## 11. Hotkeys

Hotkey listeners turn keyboard and gamepad bindings into callbacks. A standalone listener copies a list of binding strings; an item listener follows the value of a KEYBIND or GAMEPAD_BIND control, so rebinding in the menu needs no re-registration. Dispatch is suspended while a host menu, dialog, editor or binding capture has input. See [Hotkey Listeners](Hotkeys.md).

### 40. set_hotkey_listener

```c
int (*set_hotkey_listener)(const char* mod_id, const char* listener_id, const CrimsonHotkeyListener* listener);
```

C++ wrapper: crimson::Mod::SetHotkeyListener(id, listener), ListenHotkey(...), ListenHotkeys(...), ListenItemHotkey(...), RemoveHotkeyListener(id), App::OnHotkey(...), App::OnItemHotkey(...)

Purpose: Registers, atomically replaces, or removes one hotkey listener. A standalone listener carries its own bindings; an item listener names a tab_key and item_key and follows that control's current binding.

Parameters: CrimsonHotkeyListener with struct_size, bindings and binding_count (standalone form, at most 32 strings such as "Keyboard:Ctrl+F6", "Gamepad:A" and "Gamepad:Touchpad,LeftShoulder", mixed freely, with keyboard preferred when no prefix is given), or tab_key plus item_key with no bindings (item form), on_triggered, user_data, flags and enabled. CRIMSON_HOTKEY_EXACT_GAMEPAD (1) matches digital gamepad buttons exactly while unbound triggers are ignored. CRIMSON_HOTKEY_OWN_PREVIEW (2) keeps this listener active on its own foreground preview. The flags can be combined, and enabled set to 0 pauses dispatch. A null listener removes the listener with that ID. An unsupported flag, an invalid descriptor or an invalid binding returns 0 and preserves the previous listener. See [preview input isolation](Hotkeys.md#trigger-behavior--callback-event).

Returns: 1 when stored or removed, 0 when the descriptor is rejected, in which case the previous listener stays installed. Hosts without the slot report false from the wrapper, so keep a polling fallback if you support old hosts.

Ownership: binding strings and keys are copied before returning. on_triggered runs on the Present thread, and the CrimsonHotkeyEvent it receives - mod_id, listener_id, binding, tab_key, item_key, gamepad_index - is borrowed for that call only; gamepad_index is 0 to 3 for pads and CRIMSON_HOTKEY_KEYBOARD_INDEX for the keyboard. Never call from DllMain and never wait inside a callback for a thread that is changing listeners.

Example (C):

```c
static void OnTriggered(const CrimsonHotkeyEvent* event, void* user) {
    if (event->gamepad_index == CRIMSON_HOTKEY_KEYBOARD_INDEX) *(int*)user += 1;
}

static int ListenItem(CrimsonModMenuApiV1* api, void* counter) {
    CrimsonHotkeyListener listener = {0};
    listener.struct_size = sizeof(listener);
    listener.tab_key = "tab_general";
    listener.item_key = "General.DemoHotkey";
    listener.on_triggered = &OnTriggered;
    listener.user_data = counter;
    listener.enabled = 1;
    if (!CRIMSON_API_HAS(*api, set_hotkey_listener)) return 0;
    return api->set_hotkey_listener("example_mod", "demo_keyboard", &listener);
}
```

Example (C++):

```cpp
mod.ListenItemHotkey("demo_keyboard", "tab_general", "General.DemoHotkey", &OnTriggered, &counter);
mod.ListenHotkey("toggle_hud", "Keyboard:F6", &OnTriggered);
mod.RemoveHotkeyListener("toggle_hud");   // same as SetHotkeyListener(id, nullptr)
```

See also: [Standalone and multi-binding listeners](Hotkeys.md#standalone--multi-binding-listeners), [Setting-bound listeners](Hotkeys.md#setting-bound-listeners), [Trigger behavior and callback event](Hotkeys.md#trigger-behavior--callback-event), [Binding strings](Hotkeys.md#binding-strings).

### 41. set_hotkey_enabled

```c
int (*set_hotkey_enabled)(const char* mod_id, const char* listener_id, int enabled);
```

C++ wrapper: crimson::Mod::SetHotkeyEnabled(id, enabled)

Purpose: Pauses or resumes one registered listener without removing it, for example while the mod itself is capturing a key.

Parameters: mod_id, listener_id and a non-zero value to enable or 0 to pause. The listener keeps its bindings and callback while paused.

Returns: 1 when the state changed, 0 when the listener is unknown, the mod is unknown or the host lacks the slot.

Ownership: nothing is retained; the callback state stays installed.

Example (C):

```c
static int PauseListener(CrimsonModMenuApiV1* api, int enabled) {
    if (!CRIMSON_API_HAS(*api, set_hotkey_enabled)) return 0;
    return api->set_hotkey_enabled("example_mod", "demo_keyboard", enabled);
}
```

Example (C++):

```cpp
mod.SetHotkeyEnabled("demo_keyboard", false);
```

See also: [Lifetime and thread safety](Hotkeys.md#lifetime--thread-safety), [Detecting host input capture](Enabling-Mods.md#detecting-host-input-capture).

## 12. Audio

The host owns the native UI sound bank. Mods request one of the fixed catalogue entries, either by enum or by event name, with a volume multiplier. Playback queues on the host audio thread, so a positive return means "accepted", not "audible". See [Audio](Audio.md).

### 42. audio_is_available

```c
int (*audio_is_available)(void);
```

C++ wrapper: crimson::Client::IsAudioAvailable(), Client::HasAudio()

Purpose: Reports whether UI playback is ready. The audio bank can take a moment to initialise after the game starts, so check before queueing sounds and retry later.

Parameters: none.

Returns: 1 when playback is available, 0 when it is not. Hosts without the slot report 0 through the wrapper, so an absent member and an unavailable bank are treated the same.

Ownership: nothing is retained. Safe on any thread.

Example (C):

```c
static int CanPlay(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, audio_is_available)) return 0;
    return api->audio_is_available();
}
```

Example (C++):

```cpp
if (client.IsAudioAvailable()) client.PlayUiSound(CRIMSON_SOUND_CONFIRM);
```

See also: [Audio readiness](Audio.md#audio-readiness), [Ownership and troubleshooting](Audio.md#ownership--troubleshooting).

### 43. play_ui_sound

```c
int (*play_ui_sound)(uint32_t sound, float volume);
```

C++ wrapper: crimson::Client::PlayUiSound(CrimsonUiSound, float volume = 1.0f)

Purpose: Plays one catalogue sound by enum value, so a mod's feedback matches the menu's own navigation, confirm and cancel sounds.

Parameters: a CrimsonUiSound value from CRIMSON_SOUND_DEFAULT (0) through CRIMSON_SOUND_SILENT (13); CRIMSON_SOUND_COUNT (14) is the count, not a sound. volume must be finite and within 0 through 1, and is multiplied by the native bank gain and the host volume.

Returns: 1 when the request was accepted, 0 when audio is unavailable, an argument is invalid or the queue is busy. Acceptance does not guarantee audible output. Hosts without the slot cannot play catalogue sounds, and crimson::Client::PlayUiSound then reports false.

Ownership: no mod data or pointer survives the call. Callable from ordinary threads and host callbacks, never from DllMain.

Example (C):

```c
static int PlayConfirm(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, play_ui_sound)) return 0;
    return api->play_ui_sound(CRIMSON_SOUND_CONFIRM, 0.8f);
}
```

Example (C++):

```cpp
client.PlayUiSound(CRIMSON_SOUND_CONFIRM, 0.8f);
client.PlaySound(CRIMSON_SOUND_TICK);      // legacy alias, same call
```

See also: [Catalogue and custom event playback](Audio.md#catalogue--custom-event-playback), [ui_sound_event_name](#45-ui_sound_event_name).

### 44. play_ui_event

```c
int (*play_ui_event)(const char* event_name, float volume);
```

C++ wrapper: crimson::Client::PlayUiSound(const char* event_name, float volume = 1.0f)

Purpose: Plays an embedded event by name rather than by catalogue index, which is useful when a name is loaded from configuration.

Parameters: an event name that selects one of the embedded events only; arbitrary Wwise event names are not resolved. volume follows the same finite 0 to 1 rule as play_ui_sound.

Returns: 1 when the request was accepted, 0 for an unknown name, an invalid volume, unavailable audio or a busy queue. Hosts without the slot cannot play named events.

Ownership: the name is read during the call only; nothing survives it.

Example (C):

```c
static int PlayByName(const CrimsonModMenuApiV1* api, const char* name) {
    if (!api || !name || !CRIMSON_API_HAS(*api, play_ui_event)) return 0;
    return api->play_ui_event(name, 0.6f);
}
```

Example (C++):

```cpp
client.PlayUiSound("Play_UI_Cancel", 0.6f);   // the char* overload selects play_ui_event
```

See also: [Catalogue and custom event playback](Audio.md#catalogue--custom-event-playback).

### 45. ui_sound_event_name

```c
const char* (*ui_sound_event_name)(uint32_t sound);
```

C++ wrapper: None

Purpose: Maps a catalogue index back to the embedded event name the host would play, for diagnostics, configuration files or a settings list.

Parameters: a CrimsonUiSound index from 0 through 13. Indices outside the catalogue, including CRIMSON_SOUND_COUNT, are invalid.

Returns: a host-owned read-only string, or null for an out-of-range index. Hosts without the slot return nothing and the wrapper does not exist, so guard with CRIMSON_API_HAS.

Ownership: the returned pointer belongs to the host and stays valid until the host unloads. Do not free it, and do not keep it past unload or across a reload.

Example (C):

```c
static int PrintCatalogue(CrimsonModMenuApiV1* api) {
    if (!CRIMSON_API_HAS(*api, ui_sound_event_name)) return 0;
    for (uint32_t i = 0; i < CRIMSON_SOUND_COUNT; ++i) {
        const char* name = api->ui_sound_event_name(i);
        if (!name) return 0;
        /* log the borrowed name; it must not be freed */
    }
    return 1;
}
```

Example (C++):

```cpp
if (CRIMSON_API_HAS(client.Api(), ui_sound_event_name)) {
    const char* name = client.Api().ui_sound_event_name(CRIMSON_SOUND_CONFIRM);   // borrowed
}
```

See also: [Catalogue and custom event playback](Audio.md#catalogue--custom-event-playback), [Ownership and troubleshooting](Audio.md#ownership--troubleshooting).

## 13. Host persistence

Host persistence writes a mod's values into CrimsonModMenu.mods\<mod_id>.ini next to the ASI and applies them when the tabs load. The host owns file format, atomicity and merging; the mod reads startup values and may restore its own state when the player discards edits. See [Host Persistence](Host-Persistence.md) and [External INI](External-INI.md).

### 34. enable_host_persistence

```c
CrimsonModMenuEnableHostPersistenceFn enable_host_persistence;
// typedef int (*CrimsonModMenuEnableHostPersistenceFn)(const char* mod_id, uint32_t flags);
```

C++ wrapper: crimson::Mod::EnableHostPersistence(flags), App::EnablePersistence(flags)

Purpose: Turns on host-managed saving for one mod. Once enabled, saving merges the settings snapshot into the host file and then calls the mod's on_save_config (which may be null).

Parameters: mod_id and flags, which must be CRIMSON_HOST_PERSISTENCE_DEFAULT (0); no optional flags exist yet and unknown ones are rejected so future flags stay detectable. Both this call and get_stored_value may be made from any thread, including before the mod registers.

Returns: 1 on success, 0 for an invalid ID or an unknown flag. A host without the slot keeps no host file, and the wrapper reports false; keep manual INI handling as the fallback.

Ownership: the host copies the ID and keeps its own file state. No string or pointer of yours survives the call.

Example (C):

```c
static int EnableSaving(CrimsonModMenuApiV1* api) {
    if (!CRIMSON_API_HAS(*api, enable_host_persistence)) return 0;
    return api->enable_host_persistence("example_mod", CRIMSON_HOST_PERSISTENCE_DEFAULT);
}
```

Example (C++):

```cpp
app.EnablePersistence();     // restored automatically on Start()
```

See also: [Enabling and startup restore](Host-Persistence.md#enabling--startup-restore), [Storage format and atomic saves](Host-Persistence.md#storage-format--atomic-saves).

### 35. get_stored_value

```c
CrimsonModMenuGetStoredValueFn get_stored_value;
// typedef int (*CrimsonModMenuGetStoredValueFn)(const char* mod_id, const char* tab_key, const char* item_key,
//     CrimsonSettingValue* out_value, char* text_buffer, uint32_t text_capacity, uint32_t* out_text_bytes);
```

C++ wrapper: crimson::Mod::GetStoredValue(tab, item, value, text), GetStoredBool, GetStoredInt, GetStoredFloat, GetStoredString, GetStoredColor

Purpose: Reads one stored value at startup without waiting for the menu, so a mod can apply saved behaviour before its tabs are ever opened. Values are returned as stored and are not checked against the current control constraints.

Parameters: mod_id, tab_key, item_key, a writable CrimsonSettingValue, an optional text buffer and capacity, and an optional out_text_bytes. For string values the text is copied into text_buffer and out_value->str_val points at that buffer; out_text_bytes receives the required byte count including the terminator, so a first call with a null buffer sizes the copy. Missing values return CRIMSON_VALUE_NONE.

Returns: CRIMSON_STORED_VALUE_FOUND (1), CRIMSON_STORED_VALUE_MISSING (0) when nothing is stored or an argument is invalid, or CRIMSON_STORED_VALUE_BUFFER_TOO_SMALL (-1) with the required size reported and no text written. A host without the slot cannot answer and the wrapper reports false.

Ownership: the caller owns the value structure and the text buffer. str_val points into your own buffer, not into host storage, so nothing outlives the call except what you copy yourself.

Example (C):

```c
static int ReadOpacity(CrimsonModMenuApiV1* api, float* out_value) {
    CrimsonSettingValue value = {0};
    if (!CRIMSON_API_HAS(*api, get_stored_value)) return 0;
    if (api->get_stored_value("example_mod", "tab_general", "General.Opacity", &value, NULL, 0, NULL)
        != CRIMSON_STORED_VALUE_FOUND) return 0;
    if (value.type != CRIMSON_VALUE_FLOAT) return 0;
    *out_value = value.float_val;
    return 1;
}
```

Example (C++):

```cpp
const float opacity = mod.GetStoredFloat("tab_general", "General.Opacity", 0.75f);
const std::string preset = mod.GetStoredString("tab_general", "General.Preset");
```

See also: [Enabling and startup restore](Host-Persistence.md#enabling--startup-restore), [Settings that require a restart](Settings.md#settings-that-require-a-restart).

### 56. set_discard_callback

```c
CrimsonModMenuSetDiscardCallbackFn set_discard_callback;
// typedef int (*CrimsonModMenuSetDiscardCallbackFn)(const char* mod_id, CrimsonModDiscardChangesFn callback, void* user_data);
// typedef int (*CrimsonModDiscardChangesFn)(const char* const* tab_keys, uint32_t tab_count, void* user_data);
```

C++ wrapper: crimson::Mod::SetDiscardCallback(callback, user_data), App restores saved snapshots automatically on Start

Purpose: Lets a mod restore its own state when the player discards unsaved edits. The callback receives every ordinary tab key, including tabs that are not loaded, and the mod restores those tabs from its saved state.

Parameters: mod_id, the callback and user_data. A null callback removes the listener. Replacing, removing or unregistering waits for an active discard callback, so old state may be released after the call returns outside callbacks. Mod-managed tabs are excluded, because the mod already owns their saving.

Returns: 1 on success, 0 for an invalid ID or an unsupported host. Hosts without the slot simply keep the pending edits when the player discards.

Ownership: the key array is borrowed for the duration of the callback only. The callback runs on the render thread and must return 1 to report a successful restore; 0, an exception or a timeout keeps the pending edits. Do not read or write files there and do not wait for a thread that is unregistering.

Example (C):

```c
static int OnDiscard(const char* const* tab_keys, uint32_t tab_count, void* user) {
    int* restored = (int*)user;
    for (uint32_t i = 0; i < tab_count; ++i) {
        if (tab_keys[i] && tab_keys[i][0]) *restored += 1;   /* restore from saved state */
    }
    return 1;                                                /* 1 = restored */
}

static int InstallDiscard(CrimsonModMenuApiV1* api, int* restored) {
    if (!CRIMSON_API_HAS(*api, set_discard_callback)) return 0;
    return api->set_discard_callback("example_mod", &OnDiscard, restored);
}
```

Example (C++):

```cpp
mod.SetDiscardCallback([](const char* const* keys, uint32_t count, void*) -> int {
    for (uint32_t i = 0; i < count; ++i) RestoreTab(keys[i]);
    return 1;
});
```

See also: [Restoring defaults and discarding changes](Settings.md#restoring-defaults--discarding-changes), [Discarding changes](Host-Persistence.md#failed-writes-and-discard).

### 123. report_save_failure

```c
void (*report_save_failure)(void* user_data);
```

C++ wrapper: crimson::App calls it internally when a save write fails

Purpose: Tells the host that the mod could not write its own data during a save. The host then keeps the pending state instead of reporting success to the player.

Parameters: the user_data from the registration. The call is only valid on the same thread and before on_save_config returns; calls from anywhere else are ignored.

Returns: nothing. Hosts without the slot ignore the failure, so surface the problem in your log as well.

Ownership: nothing is retained; user_data is only used to identify the mod.

Example (C):

```c
static void OnSaveConfig(const CrimsonModConfigEntry* entries, uint32_t count, void* user) {
    const CrimsonModMenuApiV1* api = (const CrimsonModMenuApiV1*)user;
    if (!WriteOwnConfigFile(entries, count)) {                 /* your own file failed */
        if (CRIMSON_API_HAS(*api, report_save_failure)) api->report_save_failure(user);
    }
}
```

Example (C++):

```cpp
app.OnSave([] { /* runs after the host wrote its file */ });
// App reports its own failure through report_save_failure; a custom writer can mirror that.
```

See also: [Failed writes and discard](Host-Persistence.md#failed-writes-and-discard), [Reset, discard and compatibility](Host-Persistence.md#reset-discard--compatibility).

## 14. Logging

Managed logging writes host-formatted entries into a per-mod folder, rotates files (5 by default) and writes off the game thread. Every function is safe to call from workers. See [Managed Logging](Logging.md).

### 61. configure_mod_log

```c
int (*configure_mod_log)(const char* mod_id, const CrimsonModLogConfig* config);
```

C++ wrapper: crimson::Mod::ConfigureLog(max_files, min_level, flags), App::EnableLogging(max_files, min_level, flags)

Purpose: Configures retention, the minimum level and the write flags for one mod's log channel.

Parameters: CrimsonModLogConfig with struct_size, max_files (0 selects the host default of 5; the accepted range is 1 to 100), min_level (a CrimsonLogLevel; entries below it are dropped) and flags (CRIMSON_MOD_LOG_MIRROR_HOST to duplicate entries into the host log, CRIMSON_MOD_LOG_FLUSH_IMMEDIATELY to bypass batching).

Returns: 1 when applied, 0 for an invalid ID, an unsupported flag or an unknown mod. Hosts without the slot never create mod log files, and the wrapper reports false.

Ownership: the configuration is copied; nothing of yours is retained.

Example (C):

```c
static int ConfigureLogs(CrimsonModMenuApiV1* api) {
    CrimsonModLogConfig config = {0};
    config.struct_size = sizeof(config);
    config.max_files = 5;
    config.min_level = CRIMSON_LOG_INFO;
    config.flags = CRIMSON_MOD_LOG_DEFAULT;
    if (!CRIMSON_API_HAS(*api, configure_mod_log)) return 0;
    return api->configure_mod_log("example_mod", &config);
}
```

Example (C++):

```cpp
mod.ConfigureLog(5, CRIMSON_LOG_INFO);
mod.LogInfo("Registered with managed logging", "lifecycle");
```

See also: [Customizing retention and writing log entries](Logging.md#customizing-retention--writing-log-entries), [Storage location and format](Logging.md#storage-location--format).

### 62. log_mod_message

```c
int (*log_mod_message)(const char* mod_id, CrimsonLogLevel level, const char* category_utf8, const char* message_utf8);
```

C++ wrapper: crimson::Mod::Log(level, message, category), LogTrace, LogDebug, LogInfo, LogWarn, LogError, App::LogInfo(...)

Purpose: Appends one formatted entry to the mod's log channel. The host adds the UTC timestamp, level and mod identity and writes the line asynchronously.

Parameters: mod_id, a CrimsonLogLevel (TRACE 0 through ERROR 4), an optional category string shown next to the level, and the message, which must not be null.

Returns: 1 when the entry was queued, 0 for a null message, an unknown or disabled channel, or a host without the slot. false from the wrapper means the entry was not queued.

Ownership: both strings are copied at queue time, so stack buffers are fine. Entries arrive on disk in call order per mod.

Example (C):

```c
static int LogRegistration(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, log_mod_message)) return 0;
    return api->log_mod_message("example_mod", CRIMSON_LOG_INFO, "lifecycle", "Mod registered");
}
```

Example (C++):

```cpp
mod.LogWarn("Layer not registered", "overlay");
mod.LogError("Hook install failed", "hooks");
```

See also: [Customizing retention and writing log entries](Logging.md#customizing-retention--writing-log-entries), [Safety and threading](Logging.md#safety--threading).

### 63. flush_mod_log

```c
int (*flush_mod_log)(const char* mod_id);
```

C++ wrapper: crimson::Mod::FlushLog()

Purpose: Forces queued entries of one mod to disk, for example before the mod writes its own crash marker or before a long-running operation that may hang.

Parameters: mod_id.

Returns: 1 when the flush completed, 0 for an unknown mod, a stopping host or a host without the slot.

Ownership: nothing is retained. It blocks until the write queue for that mod has drained, so avoid calling it from the render thread in a frame-critical path.

Example (C):

```c
static int FlushBeforeRiskyWork(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, flush_mod_log)) return 0;
    return api->flush_mod_log("example_mod");
}
```

Example (C++):

```cpp
mod.LogInfo("Starting signature scan", "scan");
mod.FlushLog();
```

See also: [Performance diagnostics and crash capture](Logging.md#performance-diagnostics--crash-capture), [Safety and threading](Logging.md#safety--threading).

### 64. copy_mod_log_path

```c
uint32_t (*copy_mod_log_path)(const char* mod_id, char* out_path_utf8, uint32_t capacity);
```

C++ wrapper: crimson::Mod::GetLogPath()

Purpose: Copies the UTF-8 path of the mod's current log file, so a player can attach it to a bug report or a mod can show it in its own settings page.

Parameters: mod_id, an optional output buffer and its capacity in bytes. Call with a null buffer and capacity 0 to learn the required size.

Returns: the required byte count including the terminating zero, or 0 when the path is unavailable, the mod is unknown or the host lacks the slot. A short buffer is not an error: the required size is still returned, and only a buffer of at least that size receives the text.

Ownership: the host copies into your buffer and keeps no pointer. The path reflects the currently active rotated file.

Example (C):

```c
static uint32_t LogPath(CrimsonModMenuApiV1* api, char* out, uint32_t cap) {
    uint32_t required = 0;
    if (!CRIMSON_API_HAS(*api, copy_mod_log_path)) return 0;
    required = api->copy_mod_log_path("example_mod", NULL, 0);
    if (!required || !out || cap < required) return required;
    return api->copy_mod_log_path("example_mod", out, required);
}
```

Example (C++):

```cpp
const std::string path = mod.GetLogPath();   // empty when unavailable
```

See also: [Storage location and format](Logging.md#storage-location--format), [Managed files](Managed-Files.md).

### 110. read_mod_log

```c
int (*read_mod_log)(const char* mod_id, const char* file_name_utf8, uint32_t max_tail_bytes, char* output,
                    uint32_t capacity, uint32_t* out_bytes, uint64_t* out_revision);
```

C++ wrapper: None

Purpose: Reads the tail of one of the mod's log files from a worker thread, optionally reusing a revision to avoid touching the disk when nothing changed.

Parameters: mod_id; file_name_utf8, which must be empty for the current session or a full <mod_id>-*.log name without path separators; max_tail_bytes from 1 to 8 MiB (8 * 1024 * 1024); output plus capacity; optional out_bytes excluding the terminator; and out_revision, where passing UINT64_MAX forces a read. A clipped tail starts at a full line so records and UTF-8 characters are not split.

Returns: 1 on success, 2 when the generation did not change (nothing was read), -1 when the buffer is too small with the needed size reported in out_bytes, and 0 on failure. Hosts without the slot cannot read logs and the wrapper does not exist.

Ownership: the caller owns the buffer; the host writes into it and keeps no pointer. Reading a log never creates one.

Example (C):

```c
static int TailRecentLog(const CrimsonModMenuApiV1* api, char* out, uint32_t cap, uint32_t* bytes) {
    uint64_t revision = UINT64_MAX;                     /* force a read */
    if (!api || !CRIMSON_API_HAS(*api, read_mod_log)) return 0;
    return api->read_mod_log("example_mod", "", 65536u, out, cap, bytes, &revision);
}
```

Example (C++):

```cpp
// The SDK has no wrapper: call the table member directly, or read the file from
// mod.GetLogPath() with crimson::IniDocument-free standard file I/O.
```

See also: [Storage location and format](Logging.md#storage-location--format), [Performance diagnostics and crash capture](Logging.md#performance-diagnostics--crash-capture).

### 111. visit_mod_logs

```c
int (*visit_mod_logs)(const char* mod_id, CrimsonModLogVisitFn visitor, void* context);
// typedef int (*CrimsonModLogVisitFn)(const char* file_name_utf8, uint64_t bytes, int current, void* context);
```

C++ wrapper: None

Purpose: Enumerates the rotated log files of one mod, newest first, so a settings page can list or package them.

Parameters: mod_id, a visitor and a context pointer. The visitor receives the UTF-8 file name, the file size in bytes and a current flag that identifies the session's active file. Returning 0 from the visitor stops enumeration.

Returns: 1 when enumeration ran, 0 for an unknown mod, a null visitor or a host without the slot.

Ownership: file names are borrowed during each callback only; copy them if you need them later. The visitor runs on the calling thread, so a worker call keeps the work off the render thread.

Example (C):

```c
static int CountLogs(const char* name, uint64_t bytes, int current, void* ctx) {
    (void)name; (void)bytes; (void)current;
    *(int*)ctx += 1;
    return 1;                                   /* non-zero continues */
}

static int CountLogFiles(const CrimsonModMenuApiV1* api, int* count) {
    if (!api || !CRIMSON_API_HAS(*api, visit_mod_logs)) return 0;
    return api->visit_mod_logs("example_mod", &CountLogs, count);
}
```

Example (C++):

```cpp
// No SDK wrapper: use the table member and copy the names you need during the callback.
```

See also: [Storage location and format](Logging.md#storage-location--format), [Session module inventory](Logging.md#session-module-inventory).

## 15. Scanning and memory

The scanner works on abstract PE64 data: module bounds, sections, IDA-style signatures, .pdata function boundaries, RIP-relative resolution and MSVC RTTI vtables. Every query fails closed: a missing or ambiguous match is reported as a status, never as a guess. Memory helpers copy and validate without changing page protection. See [Hooks and memory scanning](Hooks-and-Scanning.md#abstract-memory--signature-scanner).

### 65. scan_module_info

```c
int (*scan_module_info)(const char* module_name_utf8, CrimsonModuleInfo* out_info);
```

C++ wrapper: crimson::Client::ScanModuleInfo(module_name, out_info)

Purpose: Reports the bounds and shape of a loaded PE64 module: base address, image size, section count and whether an exception directory (.pdata) is present.

Parameters: an optional module name in UTF-8, where a null or empty name selects the main executable image; and a writable CrimsonModuleInfo with struct_size set. The wrapper sets struct_size for you.

Returns: 1 when the module was found, 0 for an unknown module or a bad descriptor. Hosts without the slot report false from the wrapper and no scanning is possible.

Ownership: the caller owns the structure. Addresses come from the module mapping; querying does not extend any object's lifetime, so re-query after a game patch or a reload.

Example (C):

```c
static int QueryMainModule(const CrimsonModMenuApiV1* api, CrimsonModuleInfo* out) {
    out->struct_size = sizeof(*out);
    if (!api || !CRIMSON_API_HAS(*api, scan_module_info)) return 0;
    return api->scan_module_info(NULL, out);          /* NULL selects the main image */
}
```

Example (C++):

```cpp
CrimsonModuleInfo info{};
if (client.ScanModuleInfo(nullptr, info)) {
    // info.base_address, info.image_size, info.section_count, info.has_exception_directory
}
```

See also: [Abstract memory and signature scanner](Hooks-and-Scanning.md#abstract-memory--signature-scanner), [Game update resilience](Versions.md).

### 66. scan_pattern

```c
int (*scan_pattern)(const CrimsonScanRequest* request, CrimsonScanResult* out_result);
```

C++ wrapper: crimson::Client::ScanPattern(request, out_result), Client::ScanUniqueCode(pattern, module, offset, flags, out)

Purpose: Scans a section, a named section, all sections or an explicit address range for a byte pattern, with IDA text signatures or raw bytes plus a mask.

Parameters: CrimsonScanRequest with struct_size, optional module_name (null means the main image), scope (CRIMSON_SCAN_SCOPE_EXECUTABLE, READONLY_DATA, WRITABLE_DATA, ALL_SECTIONS, SECTION_NAME, ADDRESS_RANGE), section_name for the named-scope, range_start and range_end for the range scope, and exactly one of pattern_ida (supports ?? and C? wildcards and | alternatives) or pattern_bytes with an optional pattern_mask and pattern_length. result_offset is a signed byte offset applied to the hit, and flags combines CRIMSON_SCAN_REQUIRE_UNIQUE, REQUIRE_FUNCTION_START, CONTAINING_FUNCTION and FUNCTION_ENTRY_FALLBACK. CrimsonScanResult carries struct_size, an optional out_matches array with max_matches, and receives status, total_matches, returned_matches, match_address, function_start and function_end.

Returns: 1 when the scan ran and produced an acceptable hit, 0 for an invalid request or a fail-closed outcome; read CrimsonScanResult.status (CRIMSON_SCAN_STATUS_OK, INVALID_ARGUMENT, MODULE_NOT_FOUND, SECTION_NOT_FOUND, INVALID_PATTERN, INVALID_RANGE, NOT_FOUND, NOT_UNIQUE, CONTRACT_FAILED) for the reason. Hosts without the slot return false from the wrapper.

Ownership: the request and its pattern strings or bytes are read during the call. out_matches and every result field belong to the caller; the host keeps no pointer.

Example (C):

```c
static void* FindUniqueCode(const CrimsonModMenuApiV1* api, const char* ida_pattern) {
    CrimsonScanRequest request = {0};
    CrimsonScanResult result = {0};
    result.struct_size = sizeof(result);
    request.struct_size = sizeof(request);
    request.scope = CRIMSON_SCAN_SCOPE_EXECUTABLE;
    request.pattern_ida = ida_pattern;
    request.flags = CRIMSON_SCAN_REQUIRE_UNIQUE | CRIMSON_SCAN_REQUIRE_FUNCTION_START;
    if (!api || !CRIMSON_API_HAS(*api, scan_pattern)) return NULL;
    if (!api->scan_pattern(&request, &result)) return NULL;
    return result.match_address;
}
```

Example (C++):

```cpp
void* target = client.ScanUniqueCode("48 8B 05 ?? ?? ?? ?? 48 85 C0", nullptr, 0, CRIMSON_SCAN_REQUIRE_FUNCTION_START);
```

See also: [Abstract memory and signature scanner](Hooks-and-Scanning.md#abstract-memory--signature-scanner), [Scanning and hooking one call](#73-scan_and_install_hook).

### 67. scan_resolve

```c
int (*scan_resolve)(const CrimsonScanResolveRequest* request, CrimsonScanResolveResult* out_result);
```

C++ wrapper: crimson::Client::ScanResolve(request, out_result)

Purpose: Turns an address into something useful: resolves RIP-relative operands and rel32 branches, looks up the containing function or its bounds, counts direct calls, captures integers at an offset, classifies a page, or finds a unique pointer slot.

Parameters: CrimsonScanResolveRequest with struct_size, kind (a CrimsonScanResolveKind from CRIMSON_RESOLVE_RIP_RELATIVE through CRIMSON_RESOLVE_RELATIVE_CALLS), optional module_name, address and secondary_address, disp_offset and instruction_size for encoded operands, and expected_opcode when the opcode must match. CrimsonScanResolveResult receives status, resolved_address, range_end and captured_value.

Returns: 1 when the resolution succeeded, 0 otherwise, with the reason in status (NOT_FOUND, NOT_UNIQUE, INVALID_ARGUMENT, CONTRACT_FAILED). Hosts without the slot report false from the wrapper.

Ownership: request and result are caller-owned; nothing is retained. A resolved address is only valid while its module stays loaded and unchanged, so re-resolve after a patch.

Example (C):

```c
static void* ResolveRipRelative(const CrimsonModMenuApiV1* api, const void* instruction, uint32_t disp_offset) {
    CrimsonScanResolveRequest request = {0};
    CrimsonScanResolveResult result = {0};
    result.struct_size = sizeof(result);
    request.struct_size = sizeof(request);
    request.kind = CRIMSON_RESOLVE_RIP_RELATIVE;
    request.address = instruction;
    request.disp_offset = disp_offset;
    request.instruction_size = 7;
    request.expected_opcode = 0x48;
    if (!api || !CRIMSON_API_HAS(*api, scan_resolve)) return NULL;
    return api->scan_resolve(&request, &result) ? result.resolved_address : NULL;
}
```

Example (C++):

```cpp
CrimsonScanResolveRequest request{};
request.struct_size = sizeof(request);
request.kind = CRIMSON_RESOLVE_CONTAINING_FUNCTION;
request.address = candidate;
CrimsonScanResolveResult result{};
if (client.ScanResolve(request, result)) UseFunctionStart(result.resolved_address);
```

See also: [Abstract memory and signature scanner](Hooks-and-Scanning.md#abstract-memory--signature-scanner), [scan_pattern](#66-scan_pattern).

### 68. scan_rtti_vtable

```c
int (*scan_rtti_vtable)(const CrimsonRttiVtableRequest* request, CrimsonRttiVtableResult* out_result);
```

C++ wrapper: crimson::Client::ScanRttiVtable(request, out_result)

Purpose: Locates an MSVC x64 RTTI vtable by decorated class name and optionally reads one slot or finds the slot that points at a given function.

Parameters: CrimsonRttiVtableRequest with struct_size, optional module_name, the MSVC decorated class name such as ".?AVMyClass@@", slot_index (UINT32_MAX means "do not select by index") and an optional slot_target function address to reverse-look-up. CrimsonRttiVtableResult receives status, vtable_matches, slot_count, resolved_slot_index, vtable_address, slot_address and slot_function.

Returns: 1 when the lookup succeeded, 0 otherwise, with status explaining a missing class, an ambiguous match or a failed contract. Hosts without the slot report false from the wrapper.

Ownership: the decorated name is read during the call. The result belongs to the caller; the addresses are only valid while the module stays loaded.

Example (C):

```c
static void* FindSlotFunction(const CrimsonModMenuApiV1* api, const char* decorated_name, uint32_t slot) {
    CrimsonRttiVtableRequest request = {0};
    CrimsonRttiVtableResult result = {0};
    result.struct_size = sizeof(result);
    request.struct_size = sizeof(request);
    request.decorated_name = decorated_name;
    request.slot_index = slot;
    if (!api || !CRIMSON_API_HAS(*api, scan_rtti_vtable)) return NULL;
    return api->scan_rtti_vtable(&request, &result) ? result.slot_function : NULL;
}
```

Example (C++):

```cpp
CrimsonRttiVtableRequest request{};
request.struct_size = sizeof(request);
request.decorated_name = ".?AVCrimsonDemo@@";
request.slot_target = &SomeKnownVirtual;
CrimsonRttiVtableResult result{};
if (client.ScanRttiVtable(request, result)) mod.InstallHook(result.slot_address, &Detour, &original, "demo", 0, CRIMSON_HOOK_VTABLE_SLOT);
```

See also: [install_rtti_vtable_hook](#72-install_rtti_vtable_hook), [Abstract memory and signature scanner](Hooks-and-Scanning.md#abstract-memory--signature-scanner).

### 108. memory_is_readable

```c
int (*memory_is_readable)(const void* address, size_t bytes);
```

C++ wrapper: crimson::Client::IsMemoryReadable(address, bytes)

Purpose: Checks that a whole address range is committed and readable before a raw dereference or a larger scan.

Parameters: a start address and a byte count. A zero count is not useful; pass the exact extent you intend to touch.

Returns: 1 when every byte in the range is committed and readable, 0 otherwise. Hosts without the slot report false from the wrapper, so a guard built on it becomes conservative rather than unsafe.

Ownership: a pure query; it does not change protection and does not extend any object's lifetime.

Example (C):

```c
static int CanReadStruct(const CrimsonModMenuApiV1* api, const void* address, size_t bytes) {
    if (!api || !CRIMSON_API_HAS(*api, memory_is_readable)) return 0;
    return api->memory_is_readable(address, bytes);
}
```

Example (C++):

```cpp
if (client.IsMemoryReadable(pointer, sizeof(GameStruct))) ReadGameStruct(pointer);
```

See also: [memory_query](#114-memory_query), [memory_read](#115-memory_read).

### 109. memory_is_executable

```c
int (*memory_is_executable)(const void* address);
```

C++ wrapper: crimson::Client::IsMemoryExecutable(address)

Purpose: Checks that an address sits in executable memory, which is the usual precondition before installing a hook on a scanned address.

Parameters: the address to classify.

Returns: 1 when the containing page is executable, 0 otherwise. Hosts without the slot report false through the wrapper.

Ownership: a pure query with no side effects.

Example (C):

```c
static int LooksLikeCode(const CrimsonModMenuApiV1* api, const void* address) {
    if (!api || !CRIMSON_API_HAS(*api, memory_is_executable)) return 0;
    return api->memory_is_executable(address);
}
```

Example (C++):

```cpp
if (client.IsMemoryExecutable(target)) mod.InstallHook(target, &Detour, &original);
```

See also: [Managed hook installation](Hooks-and-Scanning.md#managed-hook-installation--scopedhook), [install_hook](#69-install_hook).

### 114. memory_query

```c
int (*memory_query)(const void* address, CrimsonMemoryRegion* region);
```

C++ wrapper: crimson::Client::QueryMemory(address, region)

Purpose: Reports the bounds and access flags of the single committed region that contains an address.

Parameters: the address to classify and a writable CrimsonMemoryRegion with struct_size set. The host fills flags (CRIMSON_MEMORY_READABLE 1, WRITABLE 2, EXECUTABLE 4), begin and the exclusive end.

Returns: 1 when the address is inside a committed region, 0 otherwise. Hosts without the slot report false from the wrapper.

Ownership: the caller owns the structure. Querying does not extend object lifetime, so a later access can still fail if the region is freed.

Example (C):

```c
static int RangeAround(const CrimsonModMenuApiV1* api, const void* address, uintptr_t* begin, uintptr_t* end) {
    CrimsonMemoryRegion region = {0};
    region.struct_size = sizeof(region);
    if (!api || !CRIMSON_API_HAS(*api, memory_query)) return 0;
    if (!api->memory_query(address, &region)) return 0;
    *begin = region.begin;
    *end = region.end;                 /* exclusive */
    return (region.flags & CRIMSON_MEMORY_READABLE) ? 1 : 0;
}
```

Example (C++):

```cpp
CrimsonMemoryRegion region{};
if (client.QueryMemory(address, region) && (region.flags & CRIMSON_MEMORY_WRITABLE)) PatchBytes(region.begin, region.end);
```

See also: [memory_is_readable](#108-memory_is_readable), [Abstract memory and signature scanner](Hooks-and-Scanning.md#abstract-memory--signature-scanner).

### 115. memory_read

```c
int (*memory_read)(const void* source, void* destination, size_t bytes);
```

C++ wrapper: crimson::Client::ReadMemory<T>(source, out_value)

Purpose: Copies bytes out of the game process safely, without changing page protection. It is the supported way to snapshot a value behind a pointer you resolved by scanning.

Parameters: a source address, a destination buffer and a byte count. The wrapper template copies exactly sizeof(T).

Returns: 1 only when every byte was copied, 0 otherwise (partially readable ranges are refused rather than half-filled). Hosts without the slot report false from the wrapper.

Ownership: the destination buffer is the caller's; nothing is retained. Check the return value before using the copied bytes.

Example (C):

```c
static int ReadCounter(const CrimsonModMenuApiV1* api, const void* address, int32_t* out) {
    if (!api || !CRIMSON_API_HAS(*api, memory_read)) return 0;
    return api->memory_read(address, out, sizeof(*out));
}
```

Example (C++):

```cpp
int32_t value = 0;
if (client.ReadMemory(address, value)) UseCounter(value);
```

See also: [memory_is_readable](#108-memory_is_readable), [Concurrent state](Safety.md#concurrent-state).

### 118. scan_imports

```c
int (*scan_imports)(const char* module_name, CrimsonImportVisitFn visitor, void* context);
// typedef int (*CrimsonImportVisitFn)(const char* import_module, const char* symbol, uint16_t ordinal, void** slot, void* context);
```

C++ wrapper: None

Purpose: Enumerates a loaded module's import table, which is how a mod discovers an imported function's IAT slot for import-table hooking.

Parameters: an optional module name (null or empty selects the main image), a visitor and a context pointer. The visitor receives the importing module name, the symbol (null for imports by ordinal), the ordinal, and the IAT slot address. Returning 0 stops enumeration.

Returns: 1 when enumeration ran, 0 for an unknown module, a null visitor or a host without the slot.

Ownership: import names are borrowed during the callback only. The slot pointer is the live IAT entry: read it, and only redirect it through a managed hook so other mods stay consistent.

Example (C):

```c
static int FindCreateFileW(const char* module, const char* symbol, uint16_t ordinal, void** slot, void* ctx) {
    (void)module; (void)ordinal;
    if (symbol && strcmp(symbol, "CreateFileW") == 0) { *((void**)ctx) = slot; return 0; }
    return 1;
}

static int FindIatSlot(const CrimsonModMenuApiV1* api, void** out_slot) {
    if (!api || !CRIMSON_API_HAS(*api, scan_imports)) return 0;
    return api->scan_imports(NULL, &FindCreateFileW, out_slot);
}
```

Example (C++):

```cpp
// No SDK wrapper: pass a static visitor to the table member, as in the C example.
```

See also: [Managed hook installation](Hooks-and-Scanning.md#managed-hook-installation--scopedhook), [inspect_target_detour](#82-inspect_target_detour).

## 16. Hooks

Hooks are host-managed and chainable: several mods may hook the same target, each call runs in priority order through an atomic relay, and the trampoline stays stable for the hook's lifetime. Installs fail closed, batches roll back, and CRIMSON_HOOK_AUTO_DISABLE_WITH_MOD ties a hook to the player enable switch. See [Hooks and memory scanning](Hooks-and-Scanning.md) and [Managed hook installation](Hooks-and-Scanning.md#managed-hook-installation--scopedhook).

### 69. install_hook

```c
CrimsonHookHandle (*install_hook)(const char* mod_id, const CrimsonHookRequest* request);
```

C++ wrapper: crimson::Mod::InstallHook(request), InstallHook(target, detour, original_out, name, priority, flags), InstallHookT(...), App::InstallHook(...), crimson::ScopedHook

Purpose: Installs one inline hook or virtual-table slot hook into a multi-mod chain and returns the call-original relay.

Parameters: mod_id and CrimsonHookRequest with struct_size, an optional diagnostic hook_name, target (function address or vtable slot address), detour, original_out (receives a pointer valid for the whole hook lifetime that dispatches to the next hook or the original), priority (higher runs first, equal priorities follow installation order) and flags: CRIMSON_HOOK_CREATE_DISABLED, CRIMSON_HOOK_VTABLE_SLOT, CRIMSON_HOOK_REJECT_PREEXISTING_DETOUR, CRIMSON_HOOK_ALLOW_NON_EXECUTABLE_TARGET and CRIMSON_HOOK_AUTO_DISABLE_WITH_MOD. The SDK helper defaults to CRIMSON_HOOK_AUTO_DISABLE_WITH_MOD.

Returns: a non-zero CrimsonHookHandle on success, 0 on failure (invalid target, detour not executable, existing detour when rejected, unsupported flag). Hosts without the slot cannot hook, and the wrapper returns 0.

Ownership: the request is read during the call. The handle belongs to the caller and is required by every later enable, disable, priority or remove call. The detour and original_out must stay valid until the hook is removed and no callback is in flight.

Example (C):

```c
static int32_t (*g_original)(void* self, float delta) = NULL;

static int32_t Detour(void* self, float delta) {
    return g_original ? g_original(self, delta) : 0;
}

static CrimsonHookHandle HookTick(CrimsonModMenuApiV1* api, void* target) {
    CrimsonHookRequest request = {0};
    request.struct_size = sizeof(request);
    request.hook_name = "tick";
    request.target = target;
    request.detour = (void*)&Detour;
    request.original_out = (void**)&g_original;
    request.priority = 0;
    request.flags = CRIMSON_HOOK_AUTO_DISABLE_WITH_MOD;
    if (!CRIMSON_API_HAS(*api, install_hook)) return 0;
    return api->install_hook("example_mod", &request);
}
```

Example (C++):

```cpp
CrimsonHookHandle handle = mod.InstallHook(target, reinterpret_cast<void*>(&Detour),
                                           reinterpret_cast<void**>(&g_original), "tick");
crimson::ScopedHook scoped(mod, handle);   // removes the hook when it leaves scope
```

See also: [Managed hook installation and ScopedHook](Hooks-and-Scanning.md#managed-hook-installation--scopedhook), [Why use host-managed hooks](Hooks-and-Scanning.md#why-use-host-managed-hooks), [remove_hook](#78-remove_hook).

### 70. install_hooks

```c
int (*install_hooks)(const char* mod_id, const CrimsonHookRequest* requests, uint32_t count, CrimsonHookHandle* out_handles);
```

C++ wrapper: crimson::Mod::InstallHooks(requests, count, out_handles)

Purpose: Installs a batch of hooks transactionally. If any request fails, the hooks that were already installed are removed again so the mod never ends up with half a set.

Parameters: an array of CrimsonHookRequest and a count, plus an optional out_handles array of the same length that receives one handle per request in order.

Returns: 1 when every hook was installed, 0 otherwise. Hosts without the slot install nothing. Inspect out_handles even after a failure: a non-zero entry means the rollback removal of that hook also failed, and that hook remains the caller's to clean up with remove_hook.

Ownership: requests are read during the call; the handles in out_handles are caller-owned from that point. Keep detours and original_out targets valid until the corresponding hook is removed.

Example (C):

```c
static int HookPair(CrimsonModMenuApiV1* api, void* first, void* second) {
    CrimsonHookRequest requests[2] = {0};
    CrimsonHookHandle handles[2] = {0};
    requests[0].struct_size = sizeof(requests[0]);
    requests[0].target = first;  requests[0].detour = (void*)&Detour;  requests[0].original_out = (void**)&g_original;
    requests[1].struct_size = sizeof(requests[1]);
    requests[1].target = second; requests[1].detour = (void*)&Detour;  requests[1].original_out = (void**)&g_original;
    if (!CRIMSON_API_HAS(*api, install_hooks)) return 0;
    return api->install_hooks("example_mod", requests, 2, handles);
}
```

Example (C++):

```cpp
CrimsonHookHandle handles[2]{};
const bool ok = mod.InstallHooks(requests, 2, handles);
if (!ok) { for (CrimsonHookHandle h : handles) if (h) mod.RemoveHook(h); }
```

See also: [Cleanup and safety](Hooks-and-Scanning.md#cleanup--safety), [install_hook](#69-install_hook).

### 71. install_export_hook

```c
CrimsonHookHandle (*install_export_hook)(const char* mod_id, const char* module_name_utf8, const char* proc_name_utf8, const CrimsonHookRequest* request);
```

C++ wrapper: crimson::Mod::InstallExportHook(module, proc, detour, original_out, name, priority, flags), InstallExportHookT(...), App::InstallExportHook(...)

Purpose: Resolves a module export and hooks it in one call, filling target for you. This is the usual way to hook a game or system API by name.

Parameters: mod_id, the module name, the exported procedure name, and a CrimsonHookRequest whose target may be left null because the resolver fills it. detour, original_out, priority and flags behave exactly as in install_hook.

Returns: a non-zero handle on success, 0 when the module or export is missing, the detour is invalid or the host lacks the slot.

Ownership: names are read during the call. The handle is caller-owned and the detour must outlive the hook.

Example (C):

```c
static CrimsonHookHandle HookCreateFile(CrimsonModMenuApiV1* api) {
    CrimsonHookRequest request = {0};
    request.struct_size = sizeof(request);
    request.detour = (void*)&Detour;
    request.original_out = (void**)&g_original;
    request.flags = CRIMSON_HOOK_AUTO_DISABLE_WITH_MOD;
    if (!CRIMSON_API_HAS(*api, install_export_hook)) return 0;
    return api->install_export_hook("example_mod", "kernel32.dll", "CreateFileW", &request);
}
```

Example (C++):

```cpp
CrimsonHookHandle handle = mod.InstallExportHook("kernel32.dll", "CreateFileW",
                                                 reinterpret_cast<void*>(&Detour),
                                                 reinterpret_cast<void**>(&g_original));
```

See also: [Managed hook installation and ScopedHook](Hooks-and-Scanning.md#managed-hook-installation--scopedhook), [scan_imports](#118-scan_imports).

### 72. install_rtti_vtable_hook

```c
CrimsonHookHandle (*install_rtti_vtable_hook)(const char* mod_id, const CrimsonRttiVtableRequest* rtti_request, const CrimsonHookRequest* hook_request, CrimsonRttiVtableResult* out_rtti_result);
```

C++ wrapper: crimson::Mod::InstallRttiVtableHook(rtti_request, hook_request, out_rtti)

Purpose: Resolves an RTTI vtable slot by decorated class name and installs a hook on that slot in one call, which survives game updates that keep the class layout but move the address.

Parameters: mod_id, a CrimsonRttiVtableRequest (module, decorated name, slot_index or slot_target), a CrimsonHookRequest whose target is filled from the resolved slot, and an optional CrimsonRttiVtableResult for the resolution details.

Returns: a non-zero handle on success, 0 when the class or slot is not found unambiguously, the detour is invalid or the host lacks the slot.

Ownership: the request structures are read during the call. The handle is caller-owned; the resolved RTTI result structure stays yours.

Example (C):

```c
static CrimsonHookHandle HookDemoSlot(CrimsonModMenuApiV1* api) {
    CrimsonRttiVtableRequest rtti = {0};
    CrimsonHookRequest hook = {0};
    rtti.struct_size = sizeof(rtti);
    rtti.decorated_name = ".?AVCrimsonDemo@@";
    rtti.slot_index = 3;
    hook.struct_size = sizeof(hook);
    hook.detour = (void*)&Detour;
    hook.original_out = (void**)&g_original;
    hook.flags = CRIMSON_HOOK_VTABLE_SLOT | CRIMSON_HOOK_AUTO_DISABLE_WITH_MOD;
    if (!CRIMSON_API_HAS(*api, install_rtti_vtable_hook)) return 0;
    return api->install_rtti_vtable_hook("example_mod", &rtti, &hook, NULL);
}
```

Example (C++):

```cpp
CrimsonRttiVtableResult resolved{};
const CrimsonHookHandle handle = mod.InstallRttiVtableHook(rtti_request, hook_request, &resolved);
```

See also: [scan_rtti_vtable](#68-scan_rtti_vtable), [Managed hook installation and ScopedHook](Hooks-and-Scanning.md#managed-hook-installation--scopedhook).

### 73. scan_and_install_hook

```c
CrimsonHookHandle (*scan_and_install_hook)(const char* mod_id, const CrimsonScanRequest* scan_request, const CrimsonHookRequest* hook_request, CrimsonScanResult* out_scan_result);
```

C++ wrapper: crimson::Mod::ScanAndInstallHook(scan_request, hook_request, out_scan), ScanAndInstallHookT(pattern, detour, original_out, ...), App::ScanAndHook(...)

Purpose: Scans for a signature and hooks the unique hit, failing closed when the pattern is missing or ambiguous. This is the most update-resilient install path.

Parameters: mod_id, a CrimsonScanRequest (normally with CRIMSON_SCAN_REQUIRE_UNIQUE, optionally with CRIMSON_SCAN_REQUIRE_FUNCTION_START and a result_offset), a CrimsonHookRequest whose target is filled from the match, and an optional CrimsonScanResult.

Returns: a non-zero handle on success, 0 when the scan fails closed (NOT_FOUND, NOT_UNIQUE, CONTRACT_FAILED), the detour is invalid or the host lacks the slot. out_scan_result->status explains a zero return.

Ownership: request structures and patterns are read during the call. The handle is caller-owned; the scan result is yours.

Example (C):

```c
static CrimsonHookHandle ScanAndHook(CrimsonModMenuApiV1* api, const char* pattern) {
    CrimsonScanRequest scan = {0};
    CrimsonHookRequest hook = {0};
    CrimsonScanResult result = {0};
    scan.struct_size = sizeof(scan);
    scan.scope = CRIMSON_SCAN_SCOPE_EXECUTABLE;
    scan.pattern_ida = pattern;
    scan.flags = CRIMSON_SCAN_REQUIRE_UNIQUE | CRIMSON_SCAN_REQUIRE_FUNCTION_START;
    hook.struct_size = sizeof(hook);
    hook.detour = (void*)&Detour;
    hook.original_out = (void**)&g_original;
    hook.flags = CRIMSON_HOOK_AUTO_DISABLE_WITH_MOD;
    result.struct_size = sizeof(result);
    if (!CRIMSON_API_HAS(*api, scan_and_install_hook)) return 0;
    return api->scan_and_install_hook("example_mod", &scan, &hook, &result);
}
```

Example (C++):

```cpp
const CrimsonHookHandle handle = mod.ScanAndInstallHookT(
    "48 89 5C 24 ?? 57 48 83 EC 20", &Detour, &g_original, "tick");
```

See also: [scan_pattern](#66-scan_pattern), [Cleanup and safety](Hooks-and-Scanning.md#cleanup--safety).

### 74. enable_hook

```c
int (*enable_hook)(const char* mod_id, CrimsonHookHandle handle);
```

C++ wrapper: crimson::Mod::EnableHook(handle), crimson::ScopedHook::Enable()

Purpose: Enables a hook that was created disabled or that was disabled earlier, restoring its place in the chain.

Parameters: mod_id and the handle. Only the owning mod may enable a hook.

Returns: 1 when enabled, 0 for a foreign or unknown handle, a target that is no longer valid, or a host without the slot.

Ownership: the handle stays valid; only its enabled state changes.

Example (C):

```c
static int EnableWhenReady(const CrimsonModMenuApiV1* api, CrimsonHookHandle handle) {
    if (!api || !handle || !CRIMSON_API_HAS(*api, enable_hook)) return 0;
    return api->enable_hook("example_mod", handle);
}
```

Example (C++):

```cpp
scoped.Enable();
```

See also: [Cleanup and safety](Hooks-and-Scanning.md#cleanup--safety), [disable_hook](#75-disable_hook).

### 75. disable_hook

```c
int (*disable_hook)(const char* mod_id, CrimsonHookHandle handle);
```

C++ wrapper: crimson::Mod::DisableHook(handle), crimson::ScopedHook::Disable()

Purpose: Disables a hook while keeping it installed, so its chain position and priority survive for a later enable_hook. Used to switch a feature off without rebuilding the chain.

Parameters: mod_id and the handle.

Returns: 1 when disabled, 0 for a foreign or unknown handle or a host without the slot.

Ownership: the handle and the detour stay valid; calls simply bypass this detour while disabled.

Example (C):

```c
static int DisableWhilePaused(const CrimsonModMenuApiV1* api, CrimsonHookHandle handle) {
    if (!api || !handle || !CRIMSON_API_HAS(*api, disable_hook)) return 0;
    return api->disable_hook("example_mod", handle);
}
```

Example (C++):

```cpp
scoped.Disable();
```

See also: [enable_hook](#74-enable_hook), [Cleanup and safety](Hooks-and-Scanning.md#cleanup--safety).

### 76. set_hooks_enabled

```c
int (*set_hooks_enabled)(const char* mod_id, const CrimsonHookHandle* handles, uint32_t count, int enabled);
```

C++ wrapper: crimson::Mod::SetHooksEnabled(enabled, handles, count)

Purpose: Enables or disables several hooks of one mod in a single call, which is how a feature toggle flips a whole group at once.

Parameters: mod_id, an array of handles with its count, and an enabled flag. The header does not say what a null array with count 0 means, so pass the explicit handles you want changed.

Returns: 1 when the whole request applied, 0 for a foreign handle, an unknown mod or a host without the slot.

Ownership: the handle array is read during the call; handles keep their identity afterwards.

Example (C):

```c
static int ToggleGroup(CrimsonModMenuApiV1* api, const CrimsonHookHandle* handles, uint32_t count, int enabled) {
    if (!CRIMSON_API_HAS(*api, set_hooks_enabled)) return 0;
    return api->set_hooks_enabled("example_mod", handles, count, enabled);
}
```

Example (C++):

```cpp
mod.SetHooksEnabled(false, handles, 3);
```

See also: [Enabling mods](Enabling-Mods.md), [Cleanup and safety](Hooks-and-Scanning.md#cleanup--safety).

### 77. set_hook_priority

```c
int (*set_hook_priority)(const char* mod_id, CrimsonHookHandle handle, int32_t new_priority);
```

C++ wrapper: crimson::Mod::SetHookPriority(handle, new_priority), crimson::ScopedHook::SetPriority(...)

Purpose: Moves a hook within its target chain. The chain is relinked atomically, so no call ever observes a half-updated order.

Parameters: mod_id, the handle and the new int32_t priority; higher values run first (outermost) and equal values follow installation order.

Returns: 1 when the order changed, 0 for a foreign handle, an unknown mod or a host without the slot.

Ownership: nothing is retained beyond the new priority.

Example (C):

```c
static int RaisePriority(const CrimsonModMenuApiV1* api, CrimsonHookHandle handle) {
    if (!api || !handle || !CRIMSON_API_HAS(*api, set_hook_priority)) return 0;
    return api->set_hook_priority("example_mod", handle, 100);
}
```

Example (C++):

```cpp
scoped.SetPriority(100);
```

See also: [Diagnostics and multi-hook inspection](Hooks-and-Scanning.md#diagnostics--multi-hook-inspection), [install_hook](#69-install_hook).

### 78. remove_hook

```c
int (*remove_hook)(const char* mod_id, CrimsonHookHandle handle);
```

C++ wrapper: crimson::Mod::RemoveHook(handle), crimson::ScopedHook::Reset()

Purpose: Removes one managed hook and restores the chain around it. Other mods' hooks on the same target keep working.

Parameters: mod_id and the handle.

Returns: 1 when removed, 0 for a foreign or unknown handle or a host without the slot.

Ownership: after a successful call the handle is dead and the relay pointer from original_out must no longer be used. Remove hooks before unloading the mod that owns the detour.

Example (C):

```c
static int RemoveWhenDone(CrimsonModMenuApiV1* api, CrimsonHookHandle handle) {
    if (!api || !handle || !CRIMSON_API_HAS(*api, remove_hook)) return 0;
    return api->remove_hook("example_mod", handle);
}
```

Example (C++):

```cpp
mod.RemoveHook(handle);
```

See also: [Cleanup and safety](Hooks-and-Scanning.md#cleanup--safety), [Loader callbacks and shutdown coordination](Safety.md#loader-callbacks--shutdown-coordination).

### 79. remove_mod_hooks

```c
int (*remove_mod_hooks)(const char* mod_id);
```

C++ wrapper: crimson::Mod::RemoveAllHooks()

Purpose: Removes every managed hook owned by one mod in a single call. Unregistering the mod does the same, so this is mainly for an explicit teardown path.

Parameters: mod_id.

Returns: 1 when the mod's hooks were removed (including the case of no hooks), 0 for an invalid ID or a host without the slot.

Ownership: all handles previously returned for that mod become invalid. Discard them rather than calling remove_hook again.

Example (C):

```c
static int TeardownHooks(CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, remove_mod_hooks)) return 0;
    return api->remove_mod_hooks("example_mod");
}
```

Example (C++):

```cpp
mod.RemoveAllHooks();
```

See also: [Cleanup and safety](Hooks-and-Scanning.md#cleanup--safety), [unregister_mod](#2-unregister_mod).

### 80. get_hook_info

```c
int (*get_hook_info)(CrimsonHookHandle handle, CrimsonHookInfo* out_info);
```

C++ wrapper: crimson::Client::GetHookInfo(handle, info)

Purpose: Reads the metadata of one hook: target, detour, trampoline, priority, flags, chain depth and index, enabled state, whether it is a vtable slot, whether a detour already existed, plus 64 byte diagnostic names.

Parameters: the handle and a writable CrimsonHookInfo with struct_size set. This query is not mod-scoped, so any mod may inspect any handle it holds.

Returns: 1 when the handle is known, 0 otherwise (including a host without the slot).

Ownership: the caller owns the structure; the strings inside it were copied by the host.

Example (C):

```c
static int HookDepth(const CrimsonModMenuApiV1* api, CrimsonHookHandle handle, uint32_t* depth) {
    CrimsonHookInfo info = {0};
    info.struct_size = sizeof(info);
    if (!api || !CRIMSON_API_HAS(*api, get_hook_info)) return 0;
    if (!api->get_hook_info(handle, &info)) return 0;
    *depth = info.chain_depth;
    return info.enabled ? 1 : 2;
}
```

Example (C++):

```cpp
CrimsonHookInfo info{};
if (client.GetHookInfo(handle, info)) log(info.chain_index, info.chain_depth);
```

See also: [Diagnostics and multi-hook inspection](Hooks-and-Scanning.md#diagnostics--multi-hook-inspection), [list_target_hooks](#81-list_target_hooks).

### 81. list_target_hooks

```c
int (*list_target_hooks)(void* target, int is_vtable_slot, CrimsonHookInfo* out_infos, uint32_t max_count, uint32_t* out_total_count);
```

C++ wrapper: crimson::Client::ListTargetHooks(target, is_vtable_slot, infos, max_count, total)

Purpose: Enumerates every hook chained on one target, in execution order, so a mod can see whether another mod already hooked it and how deep the chain is.

Parameters: the target address, is_vtable_slot (non-zero for a vtable slot address), an optional output array of CrimsonHookInfo with its capacity, and an optional total count.

Returns: 1 when the query succeeded, 0 for a null target or a host without the slot. out_total_count reports the chain length even when the array is smaller.

Ownership: the caller owns the array; the host copies the metadata into it.

Example (C):

```c
static int ChainLength(const CrimsonModMenuApiV1* api, void* target, uint32_t* total) {
    CrimsonHookInfo info[8];
    if (!api || !CRIMSON_API_HAS(*api, list_target_hooks)) return 0;
    return api->list_target_hooks(target, 0, info, 8, total);
}
```

Example (C++):

```cpp
CrimsonHookInfo infos[8]{};
uint32_t total = 0;
client.ListTargetHooks(target, false, infos, 8, &total);
```

See also: [Diagnostics and multi-hook inspection](Hooks-and-Scanning.md#diagnostics--multi-hook-inspection), [get_hook_info](#80-get_hook_info).

### 82. inspect_target_detour

```c
int (*inspect_target_detour)(const void* target, CrimsonDetourInfo* out_info);
```

C++ wrapper: crimson::Client::InspectTargetDetour(target, info)

Purpose: Decodes a jump that already exists at a target before any managed hook is installed, which is how a mod detects another tool's detour and decides whether to coexist or refuse.

Parameters: the target address and a writable CrimsonDetourInfo with struct_size set. The host fills has_detour, overwritten_bytes, destination, encoding and destination_module.

Returns: 1 when the inspection ran (even with has_detour 0), 0 for a null target or a host without the slot. Pair it with CRIMSON_HOOK_REJECT_PREEXISTING_DETOUR when a foreign detour must abort the install.

Ownership: the caller owns the structure; the strings were copied by the host and the destination address is only valid while its module is loaded.

Example (C):

```c
static int HasForeignDetour(const CrimsonModMenuApiV1* api, const void* target, int* has_detour) {
    CrimsonDetourInfo info = {0};
    info.struct_size = sizeof(info);
    if (!api || !CRIMSON_API_HAS(*api, inspect_target_detour)) return 0;
    if (!api->inspect_target_detour(target, &info)) return 0;
    *has_detour = info.has_detour;
    return 1;
}
```

Example (C++):

```cpp
CrimsonDetourInfo info{};
if (client.InspectTargetDetour(target, info) && info.has_detour) {
    log(std::string("existing jump: ") + info.encoding + " -> " + info.destination_module);
}
```

See also: [Diagnostics and multi-hook inspection](Hooks-and-Scanning.md#diagnostics--multi-hook-inspection), [install_hook](#69-install_hook).

### 83. list_mod_hooks

```c
int (*list_mod_hooks)(const char* mod_id, CrimsonHookInfo* out_infos, uint32_t max_count, uint32_t* out_total_count);
```

C++ wrapper: crimson::Client::ListModHooks(mod_id, infos, max_count, total)

Purpose: Enumerates the managed hooks of one mod, or of every mod when mod_id is null, which makes it useful for a diagnostics page.

Parameters: an optional mod_id, an optional output array of CrimsonHookInfo with its capacity, and an optional total count.

Returns: 1 when the query succeeded, 0 for a host without the slot. out_total_count reports how many hooks matched.

Ownership: the caller owns the array; the metadata is copied into it.

Example (C):

```c
static int CountMyHooks(const CrimsonModMenuApiV1* api, uint32_t* total) {
    CrimsonHookInfo info[16];
    if (!api || !CRIMSON_API_HAS(*api, list_mod_hooks)) return 0;
    return api->list_mod_hooks("example_mod", info, 16, total);
}
```

Example (C++):

```cpp
uint32_t total = 0;
std::vector<CrimsonHookInfo> infos(32);
client.ListModHooks(nullptr, infos.data(), static_cast<uint32_t>(infos.size()), &total);
```

See also: [Diagnostics and multi-hook inspection](Hooks-and-Scanning.md#diagnostics--multi-hook-inspection), [get_hook_diagnostics](#84-get_hook_diagnostics).

### 84. get_hook_diagnostics

```c
int (*get_hook_diagnostics)(CrimsonHookDiagnostics* out_diag);
```

C++ wrapper: crimson::Client::GetHookDiagnostics(diag)

Purpose: Returns the process-wide hook summary: total and enabled hooks, distinct targets, shared targets, maximum chain depth, inline and vtable target counts, pre-existing-detour targets, and the last error code with its stage name.

Parameters: a writable CrimsonHookDiagnostics with struct_size set.

Returns: 1 when the summary was filled, 0 for a bad descriptor or a host without the slot.

Ownership: the caller owns the structure; the strings were copied by the host.

Example (C):

```c
static int PrintHookHealth(const CrimsonModMenuApiV1* api) {
    CrimsonHookDiagnostics diag = {0};
    diag.struct_size = sizeof(diag);
    if (!api || !CRIMSON_API_HAS(*api, get_hook_diagnostics)) return 0;
    if (!api->get_hook_diagnostics(&diag)) return 0;
    return diag.last_error_code == 0 ? 1 : 2;      /* 2 means the last install stage failed */
}
```

Example (C++):

```cpp
CrimsonHookDiagnostics diag{};
if (client.GetHookDiagnostics(diag) && diag.last_error_code) {
    log(std::string("hook error in ") + diag.last_error_stage);
}
```

See also: [Diagnostics and multi-hook inspection](Hooks-and-Scanning.md#diagnostics--multi-hook-inspection), [Troubleshooting](Troubleshooting.md).

### 116. windows_hook_install

```c
void* (*windows_hook_install)(const char* mod_id, int32_t hook_id, void* callback, uint32_t thread_id);
```

C++ wrapper: None

Purpose: Installs a raw Win32 thread-message or low-level input hook owned by the mod, for cases the managed inline hooks cannot cover, such as WH_GETMESSAGE on a game thread.

Parameters: mod_id, a Win32 hook_id, the HOOKPROC callback address and a thread_id. The header does not enumerate accepted ids; the current host accepts WH_GETMESSAGE with a non-zero thread_id that belongs to this process, and WH_KEYBOARD_LL or WH_MOUSE_LL with thread_id 0. The callback must live in executable memory, and the host takes a module reference so the callback module stays loaded.

Returns: a non-zero handle on success, null on failure. Hosts without the slot cannot install raw hooks.

Ownership: the handle is caller-owned and must be passed back to windows_hook_remove. Failure retains no ownership, so nothing needs cleaning. After a successful removal, drain your own callbacks before unregistering the mod.

Example (C):

```c
static LRESULT CALLBACK MessageHook(int code, WPARAM wparam, LPARAM lparam) {
    return CallNextHookEx(NULL, code, wparam, lparam);
}

static void* InstallMessageHook(CrimsonModMenuApiV1* api, uint32_t game_thread) {
    if (!CRIMSON_API_HAS(*api, windows_hook_install)) return NULL;
    return api->windows_hook_install("example_mod", WH_GETMESSAGE, (void*)&MessageHook, game_thread);
}
```

Example (C++):

```cpp
// No SDK wrapper: the raw HOOKPROC signature and thread scope stay the caller's responsibility.
```

See also: [Cleanup and safety](Hooks-and-Scanning.md#cleanup--safety), [windows_hook_remove](#117-windows_hook_remove).

### 117. windows_hook_remove

```c
int (*windows_hook_remove)(const char* mod_id, void* handle);
```

C++ wrapper: None

Purpose: Removes a hook created by windows_hook_install and releases the callback module reference once no callback is active.

Parameters: mod_id and the handle from windows_hook_install.

Returns: 1 when removed, 0 for a foreign or unknown handle or a host without the slot.

Ownership: a failure keeps ownership with the caller, so the handle stays valid and removal can be retried. After success, drain your own callbacks before unregistering the mod; unregistering releases retired callback module references.

Example (C):

```c
static int RemoveMessageHook(CrimsonModMenuApiV1* api, void* handle) {
    if (!api || !handle || !CRIMSON_API_HAS(*api, windows_hook_remove)) return 0;
    return api->windows_hook_remove("example_mod", handle);
}
```

Example (C++):

```cpp
// No SDK wrapper: call the table member and keep the handle until removal succeeds.
```

See also: [windows_hook_install](#116-windows_hook_install), [Loader callbacks and shutdown coordination](Safety.md#loader-callbacks--shutdown-coordination).

### 119. prepare_hook_memory

```c
int (*prepare_hook_memory)(const char* module_name);
```

C++ wrapper: crimson::Client::PrepareHookMemory(module_name)

Purpose: Reserves trampoline memory near one module ahead of time, so a later hook installed in that module does not need to allocate in a place the relocator cannot reach.

Parameters: an optional module name (null selects the main image). Calling it twice for the same image does not reserve twice.

Returns: 1 when the reservation exists after the call, 0 on failure or a host without the slot. A failure leaves existing hooks unchanged, so it never breaks a working setup.

Ownership: the reserved memory belongs to the host and is released with the host. Nothing is returned to the caller.

Example (C):

```c
static int ReserveHookSpace(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, prepare_hook_memory)) return 0;
    return api->prepare_hook_memory(NULL);      /* main executable image */
}
```

Example (C++):

```cpp
client.PrepareHookMemory();                    // call before the first install in that image
```

See also: [Managed hook installation and ScopedHook](Hooks-and-Scanning.md#managed-hook-installation--scopedhook), [install_hook](#69-install_hook).

## 17. Host-managed files and INI documents

Each mod gets one folder beside the ASI, and every path is relative to it. Absolute paths, drive letters and parent segments are rejected, so a mod cannot reach outside its namespace. Streaming handles never require a whole file in memory, file_replace swaps a finished temporary file onto its final name, and ini_update gives a comment-preserving read-modify-write transaction. See [Managed Files](Managed-Files.md) and [External INI](External-INI.md).

### 86. get_mod_data_dir

```c
int (*get_mod_data_dir)(const char* mod_id, char* out_path, uint32_t capacity);
```

C++ wrapper: crimson::Mod::DataDir(), App::DataDir()

Purpose: Copies the mod's data folder path in UTF-8, creating the folder when it does not exist yet. The mod's .ini, logs and other files all live at this level.

Parameters: mod_id, a writable buffer and its capacity in bytes. Use a buffer of a few hundred bytes; the wrapper uses 1024.

Returns: 1 when the path was copied and the folder exists, 0 for a null buffer, a buffer that is too small, or an unknown mod. Hosts without the slot provide no managed folder, and the wrapper returns an empty string.

Ownership: the host writes into your buffer and keeps no pointer. The folder itself belongs to the player's installation, so never delete it wholesale.

Example (C):

```c
static int PrintDataDir(const CrimsonModMenuApiV1* api, char* out, uint32_t cap) {
    if (!api || !CRIMSON_API_HAS(*api, get_mod_data_dir)) return 0;
    return api->get_mod_data_dir("example_mod", out, cap);
}
```

Example (C++):

```cpp
const std::string dir = mod.DataDir();     // empty when the host has no managed folder
```

See also: [Directory queries and whole-file helpers](Managed-Files.md#directory-queries--whole-file-helpers), [copy_mod_log_path](#64-copy_mod_log_path).

### 87. get_mod_file_path

```c
int (*get_mod_file_path)(const char* mod_id, const char* relative, char* out_path, uint32_t capacity);
```

C++ wrapper: crimson::Mod::FilePath(relative)

Purpose: Resolves one mod-relative path to a full UTF-8 path, rejecting escapes from the namespace.

Parameters: mod_id, the relative path (for example "settings.ini" or "cache/frame.bin"), a writable buffer and its capacity. Absolute paths, drive letters and .. segments are refused.

Returns: 1 when the path was resolved, 0 for an invalid relative path, a buffer that is too small, or an unknown mod. Hosts without the slot provide no path resolution.

Ownership: the host writes into your buffer. A resolved path is only a string: creating or deleting the file still goes through the file operations below.

Example (C):

```c
static int ResolveSettings(const CrimsonModMenuApiV1* api, char* out, uint32_t cap) {
    if (!api || !CRIMSON_API_HAS(*api, get_mod_file_path)) return 0;
    return api->get_mod_file_path("example_mod", "settings.ini", out, cap);
}
```

Example (C++):

```cpp
const std::string path = mod.FilePath("settings.ini");
```

See also: [Directory queries and whole-file helpers](Managed-Files.md#directory-queries--whole-file-helpers), [Lifetime and failure handling](Managed-Files.md#lifetime--failure-handling).

### 88. file_open

```c
CrimsonFileHandle (*file_open)(const char* mod_id, const char* relative, uint32_t mode);
```

C++ wrapper: crimson::ManagedFile(client, mod_id, relative, mode), Mod::ReadModFile, Mod::WriteModFile

Purpose: Opens a streaming handle on one file inside the mod folder.

Parameters: mod_id, the relative path and a mode built from CrimsonFileMode bits: CRIMSON_FILE_READ (1), WRITE (2), APPEND (4), CREATE (8) and TRUNCATE (16). Write and append imply write access, so combining them with READ gives update access. Mod::WriteModFile opens relative + ".pending" with write, create and truncate, writes the data, flushes, closes and then calls file_replace.

Returns: a non-zero CrimsonFileHandle on success, 0 for an invalid path, a missing file without CREATE, or an unknown mod. Hosts without the slot cannot open managed files.

Ownership: the handle is yours until file_close. It is not refcounted and not thread-safe, so keep one handle per worker and close it before unloading.

Example (C):

```c
static CrimsonFileHandle OpenForAppend(CrimsonModMenuApiV1* api) {
    if (!CRIMSON_API_HAS(*api, file_open)) return NULL;
    return api->file_open("example_mod", "session.log", CRIMSON_FILE_APPEND | CRIMSON_FILE_CREATE);
}
```

Example (C++):

```cpp
crimson::ManagedFile file(client, "example_mod", "session.log", CRIMSON_FILE_WRITE | CRIMSON_FILE_CREATE);
if (file) file.Write("started", 7);   // the destructor closes the handle
```

See also: [Streaming access and atomic replacement](Managed-Files.md#streaming-access--atomic-replacement), [Lifetime and failure handling](Managed-Files.md#lifetime--failure-handling).

### 89. file_read

```c
int64_t (*file_read)(CrimsonFileHandle file, void* buffer, uint32_t bytes);
```

C++ wrapper: crimson::ManagedFile::Read(buffer, bytes)

Purpose: Reads one chunk from a handle at its current position. Chunked reads are the supported way to load a file that may be large.

Parameters: the handle, a destination buffer and a byte count. A zero count or a null buffer is rejected by the host.

Returns: the number of bytes read (which can be less than requested at the end of the file), or -1 for an invalid handle or a failed read. A return of 0 with more bytes expected means the end of the file was reached. Hosts without the slot cannot read.

Ownership: the buffer is the caller's; the handle keeps its position. Check the return value before consuming the buffer contents.

Example (C):

```c
static int64_t ReadChunk(CrimsonModMenuApiV1* api, CrimsonFileHandle file, char* buffer, uint32_t bytes) {
    if (!api || !file || !CRIMSON_API_HAS(*api, file_read)) return -1;
    return api->file_read(file, buffer, bytes);
}
```

Example (C++):

```cpp
char chunk[4096];
const int64_t got = file.Read(chunk, sizeof(chunk));
if (got <= 0) { /* end of file or failure */ }
```

See also: [Streaming access and atomic replacement](Managed-Files.md#streaming-access--atomic-replacement), [file_size](#92-file_size).

### 90. file_write

```c
int64_t (*file_write)(CrimsonFileHandle file, const void* buffer, uint32_t bytes);
```

C++ wrapper: crimson::ManagedFile::Write(buffer, bytes)

Purpose: Writes one chunk at the handle's current position.

Parameters: a handle opened with write or append access, a source buffer and a byte count. A zero count or a null buffer is rejected.

Returns: the number of bytes written, or -1 for an invalid handle, a read-only handle or a failed write. Compare the result with the requested count and continue from the position actually written. Hosts without the slot cannot write, and ManagedFile::Write then returns -1.

Ownership: the buffer is read synchronously; nothing is retained. Call file_flush before relying on the data surviving a crash or a power loss.

Example (C):

```c
static int64_t AppendLine(CrimsonModMenuApiV1* api, CrimsonFileHandle file, const char* text) {
    if (!api || !file || !CRIMSON_API_HAS(*api, file_write)) return -1;
    return api->file_write(file, text, (uint32_t)strlen(text));
}
```

Example (C++):

```cpp
const std::string payload = "opacity=0.75\n";
file.Write(payload.data(), static_cast<uint32_t>(payload.size()));
file.Flush();
```

See also: [Streaming access and atomic replacement](Managed-Files.md#streaming-access--atomic-replacement), [file_flush](#93-file_flush).

### 91. file_seek

```c
int (*file_seek)(CrimsonFileHandle file, int64_t offset, int origin);
```

C++ wrapper: crimson::ManagedFile::Seek(offset, origin)

Purpose: Moves the read or write position of a handle, using a 64-bit offset so large files stay addressable.

Parameters: the handle, a signed 64-bit offset and a Win32 origin: FILE_BEGIN (0), FILE_CURRENT (1) or FILE_END (2). The host passes the origin straight to the underlying Windows call.

Returns: 1 when the position moved, 0 for an invalid handle or a refused move. Hosts without the slot cannot seek.

Ownership: nothing is retained; only the handle's position changes.

Example (C):

```c
static int RewindToStart(CrimsonModMenuApiV1* api, CrimsonFileHandle file) {
    if (!api || !file || !CRIMSON_API_HAS(*api, file_seek)) return 0;
    return api->file_seek(file, 0, FILE_BEGIN);
}
```

Example (C++):

```cpp
file.Seek(0, FILE_END);            // jump to the end before appending a footer
```

See also: [Streaming access and atomic replacement](Managed-Files.md#streaming-access--atomic-replacement), [file_read](#89-file_read).

### 92. file_size

```c
int64_t (*file_size)(CrimsonFileHandle file);
```

C++ wrapper: crimson::ManagedFile::Size()

Purpose: Reports the total size of the open file in bytes, which is how a mod sizes a read buffer before calling file_read.

Parameters: the handle.

Returns: the size in bytes, or -1 for an invalid handle or a failed query. Hosts without the slot cannot answer.

Ownership: a pure query; the handle and position are unchanged.

Example (C):

```c
static int64_t SizeOfFile(CrimsonModMenuApiV1* api, CrimsonFileHandle file) {
    if (!api || !file || !CRIMSON_API_HAS(*api, file_size)) return -1;
    return api->file_size(file);
}
```

Example (C++):

```cpp
const int64_t size = file.Size();
```

See also: [Streaming access and atomic replacement](Managed-Files.md#streaming-access--atomic-replacement).

### 93. file_flush

```c
int (*file_flush)(CrimsonFileHandle file);
```

C++ wrapper: crimson::ManagedFile::Flush(), used inside Mod::WriteModFile

Purpose: Forces buffered bytes of one handle to disk before the handle is closed or the mod reports success.

Parameters: the handle.

Returns: 1 when the flush completed, 0 for an invalid handle or a failed flush. Hosts without the slot cannot flush.

Ownership: nothing is retained. A failed flush means the data may be lost, so treat the whole write as failed.

Example (C):

```c
static int FlushOrFail(CrimsonModMenuApiV1* api, CrimsonFileHandle file) {
    if (!api || !file || !CRIMSON_API_HAS(*api, file_flush)) return 0;
    return api->file_flush(file);
}
```

Example (C++):

```cpp
if (!file.Flush()) { client.Api().file_delete("example_mod", "settings.pending"); }
```

See also: [Streaming access and atomic replacement](Managed-Files.md#streaming-access--atomic-replacement), [file_replace](#95-file_replace).

### 94. file_close

```c
void (*file_close)(CrimsonFileHandle file);
```

C++ wrapper: crimson::ManagedFile::Close(), destructor

Purpose: Releases a file handle. It is safe to call with 0, so clearing a stored handle after the call needs no extra check.

Parameters: the handle.

Returns: nothing. Hosts without the slot have no managed handles, and the wrapper's ManagedFile simply owns nothing.

Ownership: after the call the handle is invalid. Close handles before unregistering the mod and before unloading, and never close a handle another thread is still using.

Example (C):

```c
static void CloseSafely(CrimsonModMenuApiV1* api, CrimsonFileHandle* file) {
    if (!api || !file || !*file) return;
    if (CRIMSON_API_HAS(*api, file_close)) api->file_close(*file);
    *file = NULL;
}
```

Example (C++):

```cpp
file.Close();     // idempotent; the destructor also closes
```

See also: [Lifetime and failure handling](Managed-Files.md#lifetime--failure-handling), [Persistence and COM ownership](Safety.md#persistence--com-ownership).

### 95. file_replace

```c
int (*file_replace)(const char* mod_id, const char* temporary_relative, const char* target_relative);
```

C++ wrapper: crimson::Mod::WriteModFile(relative, data) internally

Purpose: Atomically replaces a target file with a finished temporary file on the same volume, which is how a mod writes configuration without ever leaving a half-written file behind.

Parameters: mod_id, the relative path of the finished temporary file and the relative path of the final name. Both must resolve inside the mod folder.

Returns: 1 when the swap completed, 0 for missing files, different volumes, invalid paths or an unknown mod. Hosts without the slot provide no atomic replace.

Ownership: the temporary file is consumed by a successful swap; on failure it stays where it is and remains yours to delete.

Example (C):

```c
static int CommitSettings(CrimsonModMenuApiV1* api) {
    if (!CRIMSON_API_HAS(*api, file_replace)) return 0;
    return api->file_replace("example_mod", "settings.pending", "settings.ini");
}
```

Example (C++):

```cpp
// WriteModFile does the whole sequence: write .pending, flush, close, replace.
mod.WriteModFile("settings.ini", payload);
```

See also: [Streaming access and atomic replacement](Managed-Files.md#streaming-access--atomic-replacement), [Storage format and atomic saves](Host-Persistence.md#storage-format--atomic-saves).

### 96. file_delete

```c
int (*file_delete)(const char* mod_id, const char* relative);
```

C++ wrapper: crimson::Mod::RemoveModFile(relative), App::RemoveModFile(relative)

Purpose: Removes one file inside the mod folder, for example a stale temporary file after a failed write.

Parameters: mod_id and the relative path.

Returns: 1 when the file is gone afterwards, including when it did not exist, and 0 for an invalid path or an unknown mod. Hosts without the slot cannot delete managed files.

Ownership: nothing is retained. Never delete the folder itself or files that another component owns.

Example (C):

```c
static int DropStaleTemp(CrimsonModMenuApiV1* api) {
    if (!CRIMSON_API_HAS(*api, file_delete)) return 0;
    return api->file_delete("example_mod", "settings.pending");
}
```

Example (C++):

```cpp
mod.RemoveModFile("settings.pending");
```

See also: [Streaming access and atomic replacement](Managed-Files.md#streaming-access--atomic-replacement), [Lifetime and failure handling](Managed-Files.md#lifetime--failure-handling).

### 97. file_exists

```c
int (*file_exists)(const char* mod_id, const char* relative);
```

C++ wrapper: crimson::Mod::FileExists(relative), App::FileExists(relative)

Purpose: Reports whether a relative path currently exists inside the mod folder, typically to decide between loading a file and creating a default.

Parameters: mod_id and the relative path.

Returns: 1 when the file exists, 0 when it does not, the path is invalid or the host lacks the slot.

Ownership: a pure query with no side effects.

Example (C):

```c
static int HasSettings(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, file_exists)) return 0;
    return api->file_exists("example_mod", "settings.ini");
}
```

Example (C++):

```cpp
if (!mod.FileExists("settings.ini")) mod.WriteModFile("settings.ini", defaults);
```

See also: [Directory queries and whole-file helpers](Managed-Files.md#directory-queries--whole-file-helpers), [file_import_legacy](#98-file_import_legacy).

### 98. file_import_legacy

```c
int (*file_import_legacy)(const char* mod_id, const char* source_path, const char* target_relative, int overwrite);
```

C++ wrapper: crimson::Mod::ImportLegacyFile(source_path, target_relative, overwrite)

Purpose: Copies a file that an older version of the mod left somewhere in the player folder into the managed namespace, which is how a mod migrates to per-mod storage without losing player data.

Parameters: mod_id, a source path outside the namespace (resolved by the host), the target relative path inside the folder, and overwrite where 0 keeps an existing target.

Returns: 1 when the file was imported or the target already existed and was kept deliberately, 0 on failure or a host without the slot. Import once at startup and gate it on file_exists to stay idempotent.

Ownership: the legacy source file is left untouched; the copy belongs to the mod folder.

Example (C):

```c
static int MigrateOldConfig(CrimsonModMenuApiV1* api, const char* legacy_path) {
    if (!CRIMSON_API_HAS(*api, file_import_legacy)) return 0;
    return api->file_import_legacy("example_mod", legacy_path, "settings.ini", 0);   /* keep an existing target */
}
```

Example (C++):

```cpp
mod.ImportLegacyFile("CrimsonOldMod.ini", "settings.ini", false);
```

See also: [Directory queries and whole-file helpers](Managed-Files.md#directory-queries--whole-file-helpers), [External INI](External-INI.md).

### 99. file_copy

```c
int (*file_copy)(const char* mod_id, const char* source_relative, const char* target_relative, int overwrite);
```

C++ wrapper: crimson::Mod::CopyModFile(source_relative, target_relative, overwrite)

Purpose: Copies one complete file within the mod folder, for example to keep a preset.

Parameters: mod_id, both relative paths and an overwrite flag where 0 preserves an existing target.

Returns: 1 when the copy completed or the target was kept, 0 on failure or a host without the slot.

Ownership: both paths stay inside the namespace; nothing outside it is touched.

Example (C):

```c
static int DuplicatePreset(CrimsonModMenuApiV1* api) {
    if (!CRIMSON_API_HAS(*api, file_copy)) return 0;
    return api->file_copy("example_mod", "presets/a.ini", "presets/b.ini", 0);
}
```

Example (C++):

```cpp
mod.CopyModFile("presets/a.ini", "presets/b.ini", false);
```

See also: [Directory queries and whole-file helpers](Managed-Files.md#directory-queries--whole-file-helpers), [file_replace](#95-file_replace).

### 100. ini_parse

```c
CrimsonIniHandle (*ini_parse)(const void* data, uint32_t bytes);
```

C++ wrapper: crimson::IniDocument(client, std::string_view text)

Purpose: Parses an INI document from memory into a host-managed handle that keeps comments and ordering, so a mod can edit a file without rewriting it by hand.

Parameters: a byte buffer and its length. Documents accept UTF-8, UTF-8 BOM and UTF-16LE.

Returns: a non-zero CrimsonIniHandle, or 0 for null data, an empty buffer, an unknown encoding or a host without the slot.

Ownership: the handle is yours until ini_release. The input bytes are copied, so the buffer can be released as soon as the call returns.

Example (C):

```c
static CrimsonIniHandle ParseText(CrimsonModMenuApiV1* api, const char* text) {
    if (!api || !text || !CRIMSON_API_HAS(*api, ini_parse)) return 0;
    return api->ini_parse(text, (uint32_t)strlen(text));
}
```

Example (C++):

```cpp
crimson::IniDocument doc(client, "[Main]\r\nOpacity=0.75\r\n");   // released by the destructor
```

See also: [INI document helper](Managed-Files.md#ini-document-helper), [ini_release](#101-ini_release).

### 101. ini_release

```c
void (*ini_release)(CrimsonIniHandle document);
```

C++ wrapper: crimson::IniDocument::Reset(), destructor

Purpose: Releases a document handle created by ini_parse.

Parameters: the handle. Handles that a transaction callback borrowed are not affected, and a zero handle is harmless.

Returns: nothing. Hosts without the slot have no documents to release.

Ownership: after the call the handle is invalid. Release documents before unloading and never release one twice.

Example (C):

```c
static void ReleaseDoc(CrimsonModMenuApiV1* api, CrimsonIniHandle* doc) {
    if (!api || !doc || !*doc) return;
    if (CRIMSON_API_HAS(*api, ini_release)) api->ini_release(*doc);
    *doc = 0;
}
```

Example (C++):

```cpp
doc.Reset();
```

See also: [INI document helper](Managed-Files.md#ini-document-helper), [Persistence and COM ownership](Safety.md#persistence--com-ownership).

### 102. ini_get

```c
int64_t (*ini_get)(CrimsonIniHandle document, const char* section, const char* key, char* output, uint32_t capacity);
```

C++ wrapper: crimson::IniDocument::Get(section, key, std::string&)

Purpose: Reads one value from a parsed document, using the same two-pass sizing pattern as the text editor.

Parameters: the handle, the section name, the key name, an optional output buffer and its capacity in bytes.

Returns: the required byte count including the terminating zero, or -1 when the key is missing or an argument is invalid. A buffer that is too small receives an empty string while the required size is still returned, so a first call with a null buffer sizes the copy. Hosts without the slot cannot read documents, and IniDocument::Get then reports false.

Ownership: the host writes into your buffer and keeps no pointer; the document is unchanged.

Example (C):

```c
static int64_t ReadOpacity(CrimsonModMenuApiV1* api, CrimsonIniHandle doc, char* out, uint32_t cap) {
    if (!api || !CRIMSON_API_HAS(*api, ini_get)) return -1;
    return api->ini_get(doc, "Main", "Opacity", out, cap);
}
```

Example (C++):

```cpp
std::string opacity;
if (doc.Get("Main", "Opacity", opacity)) UseOpacity(opacity);
```

See also: [INI document helper](Managed-Files.md#ini-document-helper), [ini_set](#104-ini_set).

### 103. ini_visit

```c
int (*ini_visit)(CrimsonIniHandle document, CrimsonIniVisitFn visitor, void* context);
// typedef void (*CrimsonIniVisitFn)(const char* section, const char* key, const char* value, void* context);
```

C++ wrapper: None

Purpose: Enumerates every key and value pair in a parsed document, which is how a mod can round-trip an INI file it does not fully understand.

Parameters: the handle, the visitor and a context pointer. The visitor receives borrowed section, key and value strings.

Returns: 1 when enumeration ran, 0 for an invalid handle, a null visitor or a host without the slot. The visitor returns void, so the header defines no way to stop early; the current host iterates every key.

Ownership: the three strings are borrowed for the duration of each callback. Copy anything you need to keep.

Example (C):

```c
static void OnEntry(const char* section, const char* key, const char* value, void* ctx) {
    (void)section; (void)value; *(int*)ctx += (key && key[0]) ? 1 : 0;
}

static int CountKeys(const CrimsonModMenuApiV1* api, CrimsonIniHandle doc, int* count) {
    if (!api || !CRIMSON_API_HAS(*api, ini_visit)) return 0;
    return api->ini_visit(doc, &OnEntry, count);
}
```

Example (C++):

```cpp
// No SDK wrapper: pass a static visitor and copy the borrowed strings you want to keep.
```

See also: [INI document helper](Managed-Files.md#ini-document-helper), [Callback data lifetime](Safety.md#callback-data-lifetime).

### 104. ini_set

```c
int (*ini_set)(CrimsonIniHandle document, const char* section, const char* key, const char* value);
```

C++ wrapper: crimson::IniDocument::Set(section, key, value)

Purpose: Sets or updates one key in a document while keeping the surrounding comments and order intact.

Parameters: the handle, the section and key names (non-empty, without control characters or =, [ and ]) and the new value as a single line.

Returns: 1 when the document changed, 0 for an invalid or read-only document, a multi-line value or a host without the slot.

Ownership: the value is copied into the document; the document keeps it until it is released or written again.

Example (C):

```c
static int SetOpacity(CrimsonModMenuApiV1* api, CrimsonIniHandle doc, const char* value) {
    if (!api || !CRIMSON_API_HAS(*api, ini_set)) return 0;
    return api->ini_set(doc, "Main", "Opacity", value);
}
```

Example (C++):

```cpp
doc.Set("Main", "Opacity", "0.75");
```

See also: [INI document helper](Managed-Files.md#ini-document-helper), [ini_copy_text](#106-ini_copy_text).

### 105. ini_append

```c
int (*ini_append)(CrimsonIniHandle document, const char* text_utf8, uint32_t bytes);
```

C++ wrapper: crimson::IniDocument::Append(std::string_view)

Purpose: Appends raw INI text to a document, for comments, new sections or blocks the mod builds itself.

Parameters: the handle, a byte buffer and its length. Accepted encodings are the same as for ini_parse.

Returns: 1 when the text was appended, 0 for a read-only document, an unreadable buffer or a host without the slot.

Ownership: the text is copied into the document; nothing of yours is retained.

Example (C):

```c
static int AppendHeader(CrimsonModMenuApiV1* api, CrimsonIniHandle doc) {
    const char* header = "; written by Example Mod\r\n";
    if (!api || !CRIMSON_API_HAS(*api, ini_append)) return 0;
    return api->ini_append(doc, header, (uint32_t)strlen(header));
}
```

Example (C++):

```cpp
doc.Append("\r\n[Extra]\r\nNote=hello\r\n");
```

See also: [INI document helper](Managed-Files.md#ini-document-helper), [External INI](External-INI.md).

### 106. ini_copy_text

```c
int64_t (*ini_copy_text)(CrimsonIniHandle document, char* output, uint32_t capacity);
```

C++ wrapper: crimson::IniDocument::CopyText()

Purpose: Serializes a document back to UTF-8 so the mod can write it out through the managed file API.

Parameters: the handle, an optional output buffer and its capacity.

Returns: the required byte count including the terminating zero, or -1 for an invalid handle or a host without the slot. A short buffer receives an empty string while the required size is still returned.

Ownership: the caller owns the buffer; the document is unchanged and can still be edited or written again.

Example (C):

```c
static int64_t SerializeDoc(CrimsonModMenuApiV1* api, CrimsonIniHandle doc, char* out, uint32_t cap) {
    if (!api || !CRIMSON_API_HAS(*api, ini_copy_text)) return -1;
    return api->ini_copy_text(doc, out, cap);
}
```

Example (C++):

```cpp
const std::string text = doc.CopyText();
mod.WriteModFile("settings.ini", text);   // atomic write through the managed folder
```

See also: [INI document helper](Managed-Files.md#ini-document-helper), [file_replace](#95-file_replace).

### 107. ini_update

```c
int (*ini_update)(const char* mod_id, const char* relative, const char* template_utf8, uint32_t template_bytes, CrimsonIniUpdateFn update, void* context);
// typedef int (*CrimsonIniUpdateFn)(CrimsonIniHandle current, CrimsonIniHandle defaults, CrimsonIniHandle output, void* context);
```

C++ wrapper: None (host persistence performs its own transactional saves)

Purpose: Runs a comment-preserving transactional update on a real INI file: read the existing file, hand three documents to the callback, commit the result atomically. A null update atomically restores the template.

Parameters: mod_id, the relative path, the default template text and its byte length, an optional update callback and a context pointer. The callback receives the current file contents, the template defaults and an output document it may modify; it returns 0 to abort the commit.

Returns: -1 when the existing content is invalid (for example an unknown encoding, or a file above the size limit), 0 on failure, 1 when nothing changed, and 2 when the change was committed. A failed commit leaves the original file untouched. Hosts without the slot cannot update files transactionally.

Ownership: the three documents are borrowed only during the callback; only output may be modified. Release nothing inside the callback, and call this from a worker because transactions serialize and touch the disk.

Example (C):

```c
static int BumpCounter(CrimsonIniHandle current, CrimsonIniHandle defaults, CrimsonIniHandle output, void* ctx) {
    const CrimsonModMenuApiV1* api = (const CrimsonModMenuApiV1*)ctx;
    char value[32] = {0};
    char next[32] = {0};
    long count = 0;
    (void)defaults;
    if (!api || !CRIMSON_API_HAS(*api, ini_get) || !CRIMSON_API_HAS(*api, ini_set)) return 0;
    if (api->ini_get(current, "Main", "Count", value, (uint32_t)sizeof(value)) > 0) count = strtol(value, NULL, 10);
    snprintf(next, sizeof(next), "%ld", count + 1);
    return api->ini_set(output, "Main", "Count", next);   /* non-zero commits output */
}

static int UpdateCounterFile(const CrimsonModMenuApiV1* api, const char* template_text) {
    if (!api || !CRIMSON_API_HAS(*api, ini_update)) return 0;
    return api->ini_update("example_mod", "counter.ini", template_text,
                           (uint32_t)strlen(template_text), &BumpCounter, (void*)api);
}
```

Example (C++):

```cpp
// No SDK wrapper. Pass a static CrimsonIniUpdateFn and edit only the output document.
```

See also: [INI document helper](Managed-Files.md#ini-document-helper), [Storage format and atomic saves](Host-Persistence.md#storage-format--atomic-saves), [External INI](External-INI.md).

## 18. Misc

The remaining slots cover menu state, the active language, physical input sampling and one retired frame-info stub. See [Localization](Localization.md), [Enabling mods](Enabling-Mods.md) and [Safety](Safety.md).

### 17. is_menu_open

```c
int (*is_menu_open)(void);
```

C++ wrapper: crimson::Client::IsMenuOpen()

Purpose: Reports whether the settings menu is currently open, so a mod can stop drawing its own HUD or skip work while the menu covers the screen.

Parameters: none.

Returns: 1 while the menu is open, 0 while it is closed. Every version 1 host provides this slot.

Ownership: nothing is retained; callable from any thread. The overlay render context also carries menu_open, which is cheaper inside a draw callback.

Example (C):

```c
static int MenuVisible(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, is_menu_open)) return 0;
    return api->is_menu_open();
}
```

Example (C++):

```cpp
if (!client.IsMenuOpen()) DrawHud();
```

See also: [Render callback](Overlays.md#render-callback), [Detecting host input capture](Enabling-Mods.md#detecting-host-input-capture).

### 30. copy_active_language

```c
CrimsonModMenuCopyActiveLanguageFn copy_active_language;
// typedef int (*CrimsonModMenuCopyActiveLanguageFn)(char* code, uint32_t capacity);
```

C++ wrapper: crimson::Client::ActiveLanguage()

Purpose: Copies the resolved active menu language code, such as "zho-cn", so a mod can pick its own localized strings or republish localized tooltips.

Parameters: a writable buffer and its capacity in bytes, including the terminating zero. Language codes are short; a 16 to 64 byte buffer is plenty.

Returns: 1 when the code was copied, 0 for invalid storage, an insufficient capacity or a language that is not resolved yet. Hosts without the slot return false, and the wrapper returns an empty string.

Ownership: the host writes into your buffer and keeps no pointer. This call does not change the registration ABI, so it may be used on a worker thread.

Example (C):

```c
static int IsChinese(const CrimsonModMenuApiV1* api) {
    char code[32] = {0};
    if (!api || !CRIMSON_API_HAS(*api, copy_active_language)) return 0;
    if (!api->copy_active_language(code, sizeof(code))) return 0;
    return strcmp(code, "zho-cn") == 0 || strcmp(code, "zho-tw") == 0;
}
```

Example (C++):

```cpp
if (client.ActiveLanguage() == crimson::language::SimplifiedChinese) RepublishTooltips();
```

See also: [Reading the current menu language](Localization.md#reading-the-current-menu-language), [Languages and dynamic updates](Tooltips.md#languages--dynamic-updates).

### 85. get_overlay_frame_info

```c
int (*get_overlay_frame_info)(void* out_info);
```

C++ wrapper: None

Purpose: Retired frame information query. The slot is kept only so every later member keeps its byte offset; it always returns 0 and reports no timing.

Parameters: an output pointer that is never written.

Returns: always 0. A mod built against an earlier build keeps loading and simply receives no timing data. Read presentation data from the render context or get_overlay_backend instead.

Ownership: nothing is written and nothing is retained.

Example (C):

```c
static int FrameInfoRetired(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, get_overlay_frame_info)) return 0;
    return api->get_overlay_frame_info(NULL);   /* always 0 */
}
```

Example (C++):

```cpp
// No wrapper exists; the retired slot is only reachable through the raw table.
```

See also: [Compatible table prefixes](Versions.md#compatible-table-prefixes), [Render callback](Overlays.md#render-callback).

### 112. read_key_down

```c
int (*read_key_down)(uint32_t virtual_key);
```

C++ wrapper: crimson::Client::IsKeyDown(virtual_key)

Purpose: Samples physical keyboard state and bypasses the menu's own input suppression, which is useful for gameplay features that must see keys while the menu is closed or capturing.

Parameters: a Win32 virtual-key code. The caller is responsible for gating on foreground and menu state; this query generates no input events and consumes nothing.

Returns: 1 while the key is down, 0 when it is up or the host lacks the slot.

Ownership: a pure query with no side effects; callable from any thread.

Example (C):

```c
static int ShiftHeld(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, read_key_down)) return 0;
    return api->read_key_down(VK_SHIFT);
}
```

Example (C++):

```cpp
if (client.IsKeyDown(VK_SHIFT)) ShowRangePreview();
```

See also: [Trigger behavior and callback event](Hotkeys.md#trigger-behavior--callback-event), [read_gamepad](#113-read_gamepad).

### 113. read_gamepad

```c
int (*read_gamepad)(uint32_t controller_index, CrimsonGamepadState* state);
```

C++ wrapper: crimson::Client::ReadGamepad(controller_index, state)

Purpose: Samples unfiltered physical controller state with XInput's native ranges so a mod can read digital buttons, triggers and sticks precisely.

On Windows, slot 0 reports a native DualSense, DualSense Edge or DualShock 4 when the game receives fresh input and XInput is absent. With XInput present, the native source takes the highest free slot. When all four slots are occupied, only XInput is available. A mapped controller may therefore also appear in a second slot. Use [hotkey listeners](Hotkeys.md#trigger-behavior--callback-event) for one event per shortcut.

Share and Create set Back. A physical touchpad click sets CRIMSON_GAMEPAD_TOUCHPAD (262144) independently and changes packet even when all other inputs remain unchanged. XInput alone cannot report this bit. The new mask fits the existing buttons field in API v1 and registration ABI v1. Older hosts may leave the bit clear.

Parameters: a controller_index from 0 to 3, and a writable CrimsonGamepadState with struct_size exactly sizeof(CrimsonGamepadState) and reserved set to zero. The host fills packet, buttons (excluding triggers), left_trigger and right_trigger in 0 to 255, and left_x, left_y, right_x, right_y in the signed XInput range. CRIMSON_GAMEPAD_TOUCHPAD appears in buttons only when a native controller report provides the physical click.

Returns: 1 when the controller is connected and the state was filled, and 0 when the descriptor or controller index is invalid, the controller is unavailable, or the host lacks the slot. A valid descriptor is cleared before sampling, so a failed read does not leave stale button state. Hosts without the slot report false from the wrapper.

Ownership: the caller owns the structure; nothing is retained and no input events are generated.

Example (C):

```c
static int RightTriggerPressed(const CrimsonModMenuApiV1* api, uint32_t index) {
    CrimsonGamepadState state = {0};
    state.struct_size = sizeof(state);
    if (!api || !CRIMSON_API_HAS(*api, read_gamepad)) return 0;
    if (!api->read_gamepad(index, &state)) return 0;
    return state.right_trigger > 200;
}
```

Example (C++):

```cpp
CrimsonGamepadState pad{};
if (client.ReadGamepad(0, pad) && pad.left_trigger > 128) BeginSprint();
```

See also: [read_key_down](#112-read_key_down), [GamepadBind](Controls.md#gamepadbind-13).

### 124. is_input_captured

```c
int (*is_input_captured)(void);
```

C++ wrapper: None

Purpose: Reports whether the host is currently capturing game input, including the main menu, the radial quick menu, standalone dialogs and the closing transition. A mod that polls physical input can use it to stand down.

Parameters: none.

Returns: 1 while input is captured, 0 otherwise, and 0 on a host without the slot. For hotkey listeners the host already suspends dispatch, so this query matters for your own polling code.

Ownership: a pure query with no side effects; callable from any thread.

Example (C):

```c
static int SafeToPoll(const CrimsonModMenuApiV1* api) {
    if (!api) return 1;
    if (!CRIMSON_API_HAS(*api, is_input_captured)) return 1;   /* older host: no way to know */
    return api->is_input_captured() == 0;
}
```

Example (C++):

```cpp
// No SDK wrapper: mirror it in a helper so one capability check covers every call site.
bool HostCapturesInput(const crimson::Client& client) {
    const CrimsonModMenuApiV1& api = client.Api();
    return CRIMSON_API_HAS(api, is_input_captured) && api.is_input_captured() != 0;
}
```

See also: [Detecting host input capture](Enabling-Mods.md#detecting-host-input-capture), [What the host stops](Enabling-Mods.md#what-the-host-stops).

### 137. get_frame_counter

```c
uint64_t (*get_frame_counter)(void);
```

C++ wrapper: crimson::Client::GetFrameCounter()

Use this counter for application frame timing. [UI Hook](Rendering.md) counts accepted application submissions before display, even when the menu is closed. Missing UI activity can stop the counter. Neither mode counts auxiliary windows or generated presentations.

Parameters: none.

The result is the number of accepted frames since the host process started. Resetting frame statistics preserves this counter. The C++ wrapper returns 0 when the host lacks this slot.

Ownership: a pure query with no side effects; callable from any thread, including workers and callbacks, and it never touches GPU resources.

Example (C):

```c
static uint64_t FrameNow(const CrimsonModMenuApiV1* api) {
    if (!api || !CRIMSON_API_HAS(*api, get_frame_counter)) return 0;
    return api->get_frame_counter();
}

/* Run a task every 60 presented frames: */
static void OnTick(const CrimsonModMenuApiV1* api) {
    static uint64_t last = 0;
    const uint64_t now = FrameNow(api);
    if (now - last >= 60) { last = now; DoPeriodicWork(); }
}
```

Example (C++):

```cpp
const uint64_t frame = client.GetFrameCounter();
if (frame - lastFrame >= 60) { lastFrame = frame; DoPeriodicWork(); }
```

See also: [get_overlay_frame_info](#85-get_overlay_frame_info) (retired slot this replaces for frame-number timing), [Compatible table prefixes](Versions.md#compatible-table-prefixes).

### 152. request_screenshot

```c
int (*request_screenshot)(const char* mod_id, const CrimsonScreenshotRequest* request);
```

C++ wrapper: crimson::Mod::RequestScreenshot, crimson::App::RequestScreenshot

Purpose: Queues a one-shot asynchronous screenshot for a registered mod. The host copies the raw GPU texture on a bounded readback queue and delivers CrimsonCapturedFrame on a background thread without blocking the game render loop. No tone mapping, scaling, or pixel format conversion is applied; the mod must inspect dxgi_format, hdr_mode (0 for SDR, 1 for scRGB FP16, 2 for HDR10 PQ), and paper_white_nits to handle HDR content.

Parameters: mod_id of a registered mod, and CrimsonScreenshotRequest with struct_size set to sizeof(CrimsonScreenshotRequest), source set to CRIMSON_CAPTURE_SOURCE_NO_UI (excluding game UI, Crimson Mod Menu UI, and mod overlays), CRIMSON_CAPTURE_SOURCE_GAME_UI (game scene and game UI only), or CRIMSON_CAPTURE_SOURCE_ALL_UI (including all UI and mod overlays), and non-null on_complete.

Returns: 1 when queued, or 0 when arguments are invalid, the mod is unregistered, the queue is full, or the host lacks the slot.

Ownership: the pixels pointer in CrimsonCapturedFrame is valid only for the duration of on_complete. Unregistering the mod cancels pending screenshots with CRIMSON_CAPTURE_STATUS_CANCELLED.

### 153. set_frame_stream

```c
int (*set_frame_stream)(const char* mod_id, const char* stream_id, const CrimsonFrameStreamConfig* config);
```

C++ wrapper: crimson::Mod::SetFrameStream, crimson::Mod::RemoveFrameStream, crimson::App::SetFrameStream, crimson::App::RemoveFrameStream

Purpose: Registers, updates, or stops a named GPU-only frame stream without CPU pixel readback. The host copies the selected source into a VRAM texture ring in D3D12_RESOURCE_STATE_COMMON and signals a fence so mods can feed d3d12_resource (or shared_handle when CRIMSON_STREAM_FLAG_SHARED_HANDLE is set) directly into D3D12 Video Encode, NVENC, AMF, or D3D11 Media Foundation encoders. Mods must handle HDR according to dxgi_format, hdr_mode, and paper_white_nits.

Parameters: mod_id of a registered mod, non-empty stream_id, and CrimsonFrameStreamConfig (or NULL to stop and drain that stream).

Returns: 1 on success, or 0 on invalid arguments, unregistered mod, or missing slot.

Ownership: d3d12_resource, d3d12_fence, shared_handle, and fence_shared_handle are owned by the host. Wait for fence_value on your own GPU or encode queue before reading, and never call CloseHandle on shared_handle or fence_shared_handle.

### 154. set_page_texture

Pass mod_id, texture, release_fence and a strictly increasing uint64_t value. The caller must own the active CRIMSON_PAGE_PREVIEW page. Supply a completed single sample D3D12 texture in COMMON and a dedicated ID3D12Fence for each texture. Use one mip, one slice, and the exact device, size and format of the display target. A null texture clears the page image. The call returns 1 on acceptance and 0 on an invalid page, invalid texture shape or invalid fence value. Acceptance does not guarantee a display match. After replacing or clearing the image, wait for the release value before writing the texture again. See [preview examples](Capture-and-Streams.md#preview-pages-and-capture-exclusion).

### 155. set_capture_exclusion

Pass mod_id, layer_id and an integer. A nonzero value draws the named command layer after capture. Zero restores normal capture order. A null layer_id selects the active preview page and its texture. Returns 1 for an owned target and 0 for an unknown target, wrong owner or incompatible page. Exclusion applies to all Crimson Mod Menu captures. See [scope and ordering](Capture-and-Streams.md#preview-pages-and-capture-exclusion).

### 156. draw_to_texture_d3d11

Pass mod_id, an owned D3D11 texture, commands and count. Returns 1 after recording or 0 if the owner, target, context or commands are invalid. Null target and commands with zero count release the worker cache. See [formats, worker lifetime and examples](Capture-and-Streams.md#drawing-on-a-private-texture).

### 157. forward_preview_click

Pass the owning mod_id and two finite float coordinates x and y, each from 0 through 1 in the game client. The int result is 1 when a click was queued. A zero result indicates invalid coordinates, a missing foreground game window, text editing, a mismatched owner or no eligible left press in the current callback. Check the slot before use. See [Preview input](Capture-and-Streams.md#preview-input).

## Related pages

| Page | What it adds to this reference |
| --- | --- |
| [Reference](Reference.md) | The same 157 members in one flat table with return values |
| [Versions](Versions.md#compatible-table-prefixes) | Byte offsets, size boundaries and capability checks |
| [C++ Client and Helpers](Cpp.md) | Every crimson:: wrapper in one place |
| [Registration](Registration.md) | Identity, callbacks, ownership handles |
| [Safety](Safety.md) | Lifetime, thread, ABI and unloading rules that apply to every slot |
| [Examples](Examples.md) | Longer end-to-end integrations |

