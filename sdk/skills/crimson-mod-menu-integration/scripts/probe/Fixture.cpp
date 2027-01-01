#include "FixtureMode.hpp"

#include <crimson_mod_menu_api.h>

#include <algorithm>
#include <cstring>
#include <cstdint>
#include <type_traits>

namespace {

FixtureMode mode = FixtureMode::Full;
CrimsonModRegistration registered{};
CrimsonDrawLayer drawLayer{};
bool inDraw = false;
std::uint32_t submitted = 0;

int SubmitCommands(const CrimsonDrawCommand* commands, uint32_t count) {
    if (!inDraw || !commands || !count || count > CRIMSON_DRAW_MAX_COMMANDS) return 0;
    submitted += count;
    return 1;
}

int SetDrawLayer(const char* mod, const char* id, const CrimsonDrawLayer* config) {
    if (!mod || !id || !registered.mod_id || std::strcmp(mod, registered.mod_id) ||
        std::strcmp(id, "probe.hud")) return 0;
    if (!config) { drawLayer = {}; return 1; }
    if (config->struct_size != sizeof(*config) || !config->layer.on_render || config->present) return 0;
    drawLayer = *config;
    return 1;
}

int Register(const CrimsonModRegistration* reg) {
    if (mode == FixtureMode::RegisterRejected || !reg ||
        reg->abi_version != CRIMSON_MOD_SETTINGS_ABI_VERSION ||
        reg->struct_size != sizeof(*reg) || !reg->mod_id) return 0;
    registered = *reg;
    return 1;
}

int Unregister(const char* id) {
    if (!registered.mod_id || !id || std::strcmp(registered.mod_id, id) != 0) return 0;
    registered = {};
    return 1;
}

template<class Result, class... Args>
auto Stub(Result (*)(Args...)) {
    return +[](Args...) -> Result {
        if constexpr (!std::is_void_v<Result>) return {};
    };
}

// 夹具填充旧版 ABI 槽位，供离线兼容性测试。
// The fixture populates retired ABI slots for offline compatibility tests.
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable: 4996)
#endif
template<class Api>
Api MakeTable() {
    Api api{};
    api.api_version = CRIMSON_MOD_MENU_API_VERSION_1;
    api.struct_size = sizeof(api);
    api.register_mod = &Register;
    api.unregister_mod = &Unregister;
    api.set_binding_filter = Stub(api.set_binding_filter);
    api.update_item = Stub(api.update_item);
    api.create_text_editor = Stub(api.create_text_editor);
    api.destroy_text_editor = Stub(api.destroy_text_editor);
    api.default_text_editor_style = Stub(api.default_text_editor_style);
    api.submit_draw_commands = &SubmitCommands;
    api.draw_editor = Stub(api.draw_editor);
    api.get_font_info = Stub(api.get_font_info);
    api.set_draw_layer = &SetDrawLayer;
    api.measure_text = +[](const char* utf8, const wchar_t* wide, const CrimsonDrawTextParams*,
                           float, float, CrimsonTextMetrics* metrics) -> int {
        if ((utf8 != nullptr) == (wide != nullptr) || !metrics || metrics->struct_size < sizeof(*metrics)) return 0;
        metrics->width = 48;
        metrics->height = 18;
        metrics->line_count = 1;
        return 1;
    };
    api.draw_text_editor = Stub(api.draw_text_editor);
    api.get_text_editor_text = Stub(api.get_text_editor_text);
    api.set_text_editor_text = Stub(api.set_text_editor_text);
    api.focus_text_editor = Stub(api.focus_text_editor);
    api.update_tab_content = Stub(api.update_tab_content);
    api.set_section_visible = Stub(api.set_section_visible);
    api.open_custom_page = Stub(api.open_custom_page);
    api.close_custom_page = Stub(api.close_custom_page);
    api.get_visible_items = Stub(api.get_visible_items);
    api.is_menu_open = Stub(api.is_menu_open);
    api.draw_text_utf8 = Stub(api.draw_text_utf8);
    api.draw_text_wide = Stub(api.draw_text_wide);
    api.refresh = Stub(api.refresh);
    api.set_item_callbacks = Stub(api.set_item_callbacks);
    api.set_overlay_layer = Stub(api.set_overlay_layer);
    api.show_dialog = Stub(api.show_dialog);
    api.close_dialog = Stub(api.close_dialog);
    api.set_tab_actions = Stub(api.set_tab_actions);
    api.set_tab_managed = Stub(api.set_tab_managed);
    api.set_item_presentation = Stub(api.set_item_presentation);
    api.set_item_icon = Stub(api.set_item_icon);
    api.set_table_cell_styles = Stub(api.set_table_cell_styles);
    api.copy_active_language = Stub(api.copy_active_language);
    api.overlay_state = Stub(api.overlay_state);
    api.copy_game_font = Stub(api.copy_game_font);
    api.game_font_revision = Stub(api.game_font_revision);
    api.enable_host_persistence = Stub(api.enable_host_persistence);
    api.get_stored_value = Stub(api.get_stored_value);
    api.set_item_chart = Stub(api.set_item_chart);
    api.push_chart_sample = Stub(api.push_chart_sample);
    api.show_toast = Stub(api.show_toast);
    api.cancel_toast = Stub(api.cancel_toast);
    api.set_hotkey_listener = Stub(api.set_hotkey_listener);
    api.set_hotkey_enabled = Stub(api.set_hotkey_enabled);
    api.audio_is_available = Stub(api.audio_is_available);
    api.play_ui_sound = Stub(api.play_ui_sound);
    api.play_ui_event = Stub(api.play_ui_event);
    api.ui_sound_event_name = Stub(api.ui_sound_event_name);
    api.update_toast = Stub(api.update_toast);
    api.dismiss_toast = Stub(api.dismiss_toast);
    api.set_item_tooltip = Stub(api.set_item_tooltip);
    api.show_knowledge_popup = Stub(api.show_knowledge_popup);
    api.set_item_radial = Stub(api.set_item_radial);
    api.show_input_dialog = Stub(api.show_input_dialog);
    api.show_multiline_input_dialog = Stub(api.show_multiline_input_dialog);
    api.open_custom_page_ex = Stub(api.open_custom_page_ex);
    api.is_mod_enabled = Stub(api.is_mod_enabled);
    api.set_enabled_listener = Stub(api.set_enabled_listener);
    api.set_discard_callback = Stub(api.set_discard_callback);
    api.set_item_radial_options = Stub(api.set_item_radial_options);
    api.set_item_radial_state = Stub(api.set_item_radial_state);
    api.scroll_tab = Stub(api.scroll_tab);
    api.get_tab_scroll = Stub(api.get_tab_scroll);
    api.configure_mod_log = Stub(api.configure_mod_log);
    api.log_mod_message = Stub(api.log_mod_message);
    api.flush_mod_log = Stub(api.flush_mod_log);
    api.copy_mod_log_path = Stub(api.copy_mod_log_path);
    api.scan_module_info = Stub(api.scan_module_info);
    api.scan_pattern = Stub(api.scan_pattern);
    api.scan_resolve = Stub(api.scan_resolve);
    api.scan_rtti_vtable = Stub(api.scan_rtti_vtable);
    api.install_hook = Stub(api.install_hook);
    api.install_hooks = Stub(api.install_hooks);
    api.install_export_hook = Stub(api.install_export_hook);
    api.install_rtti_vtable_hook = Stub(api.install_rtti_vtable_hook);
    api.scan_and_install_hook = Stub(api.scan_and_install_hook);
    api.enable_hook = Stub(api.enable_hook);
    api.disable_hook = Stub(api.disable_hook);
    api.set_hooks_enabled = Stub(api.set_hooks_enabled);
    api.set_hook_priority = Stub(api.set_hook_priority);
    api.remove_hook = Stub(api.remove_hook);
    api.remove_mod_hooks = Stub(api.remove_mod_hooks);
    api.get_hook_info = Stub(api.get_hook_info);
    api.list_target_hooks = Stub(api.list_target_hooks);
    api.inspect_target_detour = Stub(api.inspect_target_detour);
    api.list_mod_hooks = Stub(api.list_mod_hooks);
    api.get_hook_diagnostics = Stub(api.get_hook_diagnostics);
    // 已移除的帧信息查询：槽位仍在且恒返回 0，桩函数默认返回 0 正好一致
    // Removed frame-info query: the slot remains and always returns 0, which the stub default already matches
    api.get_overlay_frame_info = Stub(api.get_overlay_frame_info);
    api.get_mod_data_dir = Stub(api.get_mod_data_dir);
    api.get_mod_file_path = Stub(api.get_mod_file_path);
    api.file_open = Stub(api.file_open);
    api.file_read = Stub(api.file_read);
    api.file_write = Stub(api.file_write);
    api.file_seek = Stub(api.file_seek);
    api.file_size = Stub(api.file_size);
    api.file_flush = Stub(api.file_flush);
    api.file_close = Stub(api.file_close);
    api.file_replace = Stub(api.file_replace);
    api.file_delete = Stub(api.file_delete);
    api.file_exists = Stub(api.file_exists);
    api.file_import_legacy = Stub(api.file_import_legacy);
    api.file_copy = Stub(api.file_copy);
    api.ini_parse = Stub(api.ini_parse);
    api.ini_release = Stub(api.ini_release);
    api.ini_get = Stub(api.ini_get);
    api.ini_visit = Stub(api.ini_visit);
    api.ini_set = Stub(api.ini_set);
    api.ini_append = Stub(api.ini_append);
    api.ini_copy_text = Stub(api.ini_copy_text);
    api.ini_update = Stub(api.ini_update);
    api.memory_is_readable = Stub(api.memory_is_readable);
    api.memory_is_executable = Stub(api.memory_is_executable);
    api.read_mod_log = Stub(api.read_mod_log);
    api.visit_mod_logs = Stub(api.visit_mod_logs);
    api.read_key_down = Stub(api.read_key_down);
    api.read_gamepad = Stub(api.read_gamepad);
    api.memory_query = Stub(api.memory_query);
    api.memory_read = Stub(api.memory_read);
    api.windows_hook_install = Stub(api.windows_hook_install);
    api.windows_hook_remove = Stub(api.windows_hook_remove);
    api.scan_imports = Stub(api.scan_imports);
    api.prepare_hook_memory = Stub(api.prepare_hook_memory);
    // Older SDKs end at prepare_hook_memory or get_overlay_backend.
    if constexpr (requires { api.get_overlay_backend; })
        if (mode != FixtureMode::NullBackend) api.get_overlay_backend = Stub(api.get_overlay_backend);
    if constexpr (requires { api.set_mod_key_hints; })
        if (mode != FixtureMode::NullKeyHints) api.set_mod_key_hints = Stub(api.set_mod_key_hints);
    if constexpr (requires { api.set_item_function_icon; })
        if (mode != FixtureMode::NullFunctionIcon) api.set_item_function_icon = Stub(api.set_item_function_icon);
    if constexpr (requires { api.report_save_failure; })
        if (mode != FixtureMode::NullSaveFailure) api.report_save_failure = Stub(api.report_save_failure);
    if constexpr (requires { api.is_input_captured; })
        if (mode != FixtureMode::NullIsInputCaptured) api.is_input_captured = Stub(api.is_input_captured);
    if constexpr (requires { api.register_mod_owned; })
        if (mode != FixtureMode::NullRegisterModOwned) api.register_mod_owned = Stub(api.register_mod_owned);
    if constexpr (requires { api.unregister_mod_owned; })
        if (mode != FixtureMode::NullUnregisterModOwned) api.unregister_mod_owned = Stub(api.unregister_mod_owned);
    if constexpr (requires { api.open_custom_page_owned; })
        if (mode != FixtureMode::NullOpenCustomPageOwned) api.open_custom_page_owned = Stub(api.open_custom_page_owned);
    if constexpr (requires { api.set_overlay_layer_owned; })
        if (mode != FixtureMode::NullSetOverlayLayerOwned) api.set_overlay_layer_owned = Stub(api.set_overlay_layer_owned);
    if constexpr (requires { api.create_image; })
        if (mode != FixtureMode::NullCreateImage) api.create_image = Stub(api.create_image);
    if constexpr (requires { api.destroy_image; })
        if (mode != FixtureMode::NullDestroyImage) api.destroy_image = Stub(api.destroy_image);
    if constexpr (requires { api.get_output_color_info; })
        api.get_output_color_info = Stub(api.get_output_color_info);
    if constexpr (requires { api.get_frame_counter; })
        api.get_frame_counter = Stub(api.get_frame_counter);
    // 为 CMM 2.0.0 新增于 get_frame_counter 之后的 13 个函数槽填充桩函数，避免离线探针空槽位校验失败
    // Populate stub functions for the 13 slots added after get_frame_counter in CMM 2.0.0 so the offline probe does not fail null-slot checks
    if constexpr (requires { api.set_tab_custom_page; })
        api.set_tab_custom_page = Stub(api.set_tab_custom_page);
    if constexpr (requires { api.set_mod_custom_page; })
        api.set_mod_custom_page = Stub(api.set_mod_custom_page);
    if constexpr (requires { api.draw_control; })
        api.draw_control = Stub(api.draw_control);
    if constexpr (requires { api.focus_control; })
        api.focus_control = Stub(api.focus_control);
    if constexpr (requires { api.get_theme_palette; })
        api.get_theme_palette = Stub(api.get_theme_palette);
    if constexpr (requires { api.draw_keyguide; })
        api.draw_keyguide = Stub(api.draw_keyguide);
    if constexpr (requires { api.draw_scrollbar; })
        api.draw_scrollbar = Stub(api.draw_scrollbar);
    if constexpr (requires { api.draw_tab_bar; })
        api.draw_tab_bar = Stub(api.draw_tab_bar);
    if constexpr (requires { api.draw_section_header; })
        api.draw_section_header = Stub(api.draw_section_header);
    if constexpr (requires { api.draw_panel_sheet; })
        api.draw_panel_sheet = Stub(api.draw_panel_sheet);
    if constexpr (requires { api.begin_scroll_area; })
        api.begin_scroll_area = Stub(api.begin_scroll_area);
    if constexpr (requires { api.end_scroll_area; })
        api.end_scroll_area = Stub(api.end_scroll_area);
    if constexpr (requires { api.update_image; })
        api.update_image = Stub(api.update_image);
    if constexpr (requires { api.get_font_size_info; })
        api.get_font_size_info = Stub(api.get_font_size_info);
    // 为截图与帧流新增槽位填充桩函数，避免离线探针空槽位校验失败
    // Populate stub functions for the screenshot and frame-stream slots so offline probe validation passes
    if constexpr (requires { api.request_screenshot; })
        api.request_screenshot = Stub(api.request_screenshot);
    if constexpr (requires { api.set_frame_stream; })
        api.set_frame_stream = Stub(api.set_frame_stream);
    if constexpr (requires { api.set_page_texture; })
        api.set_page_texture = Stub(api.set_page_texture);
    if constexpr (requires { api.set_capture_exclusion; })
        api.set_capture_exclusion = Stub(api.set_capture_exclusion);
    if constexpr (requires { api.draw_to_texture_d3d11; })
        api.draw_to_texture_d3d11 = Stub(api.draw_to_texture_d3d11);
    if constexpr (requires { api.forward_preview_click; })
        api.forward_preview_click = Stub(api.forward_preview_click);
    return api;
}
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

}  // namespace

extern "C" __declspec(dllexport) void CmmProbe_SetMode(FixtureMode value) {
    mode = value;
}

extern "C" __declspec(dllexport) const CrimsonModRegistration* CmmProbe_Registration() {
    return registered.mod_id ? &registered : nullptr;
}

extern "C" __declspec(dllexport) uint32_t CmmProbe_RenderLayer() {
    if (!drawLayer.layer.on_render) return 0;
    submitted = 0;
    CrimsonOverlayRenderContext frame{};
    frame.width = 320;
    frame.height = 180;
    inDraw = true;
    drawLayer.layer.on_render("probe.hud", &frame, drawLayer.layer.user_data);
    inDraw = false;
    return submitted;
}

extern "C" int CrimsonModMenu_GetApi(uint32_t version, void* out,
                                                          uint32_t capacity) {
    const uint32_t base = CRIMSON_MOD_MENU_API_V1_BASE_SIZE;
    if (mode == FixtureMode::QueryRejected || version != CRIMSON_MOD_MENU_API_VERSION_1 ||
        !out || capacity < base) return 0;

    auto api = MakeTable<CrimsonModMenuApiV1>();
    uint32_t provided = api.struct_size;
    switch (mode) {
    case FixtureMode::Prefix200: provided = base; break;
    case FixtureMode::Prefix384: provided = offsetof(CrimsonModMenuApiV1, set_item_tooltip); break;
    case FixtureMode::Prefix408: provided = offsetof(CrimsonModMenuApiV1, show_input_dialog); break;
    case FixtureMode::Prefix488: provided = offsetof(CrimsonModMenuApiV1, configure_mod_log); break;
    case FixtureMode::Prefix680: provided = offsetof(CrimsonModMenuApiV1, get_overlay_frame_info); break;
    case FixtureMode::Prefix792: provided = offsetof(CrimsonModMenuApiV1, file_copy); break;
    case FixtureMode::Prefix960: provided = 960; break;
    case FixtureMode::Prefix968: provided = 968; break;
    case FixtureMode::Prefix976: provided = 976; break;
    case FixtureMode::Prefix984: provided = 984; break;
    case FixtureMode::Prefix992: provided = 992; break;
    case FixtureMode::Prefix1000: provided = 1000; break;
    case FixtureMode::Prefix1008: provided = 1008; break;
    case FixtureMode::Prefix1016: provided = 1016; break;
    case FixtureMode::Prefix1024: provided = 1024; break;
    case FixtureMode::Prefix1032: provided = offsetof(CrimsonModMenuApiV1, submit_draw_commands); break;
    case FixtureMode::Prefix1040: provided = offsetof(CrimsonModMenuApiV1, draw_editor); break;
    case FixtureMode::Prefix1048: provided = offsetof(CrimsonModMenuApiV1, get_font_info); break;
    case FixtureMode::Prefix1064: provided = offsetof(CrimsonModMenuApiV1, measure_text); break;
    case FixtureMode::Prefix1072: provided = 1072; break;
    case FixtureMode::Prefix1080: provided = 1080; break;
    case FixtureMode::NullMeasureText: api.measure_text = nullptr; break;
    case FixtureMode::Prefix1056: provided = offsetof(CrimsonModMenuApiV1, set_draw_layer); break;
    case FixtureMode::NullSubmitDrawCommands: api.submit_draw_commands = nullptr; break;
    case FixtureMode::NullDrawEditor: api.draw_editor = nullptr; break;
    case FixtureMode::NullGetFontInfo: api.get_font_info = nullptr; break;
    case FixtureMode::NullSetDrawLayer: api.set_draw_layer = nullptr; break;
    case FixtureMode::WrongVersion: api.api_version = version + 1; break;
    case FixtureMode::NullBaseMember: api.close_dialog = nullptr; break;
    case FixtureMode::NullOldTailMember: api.dismiss_toast = nullptr; break;
    case FixtureMode::NullTooltip: api.set_item_tooltip = nullptr; break;
    case FixtureMode::NullKnowledgePopup: api.show_knowledge_popup = nullptr; break;
    case FixtureMode::NullRadial: api.set_item_radial = nullptr; break;
    case FixtureMode::NullDiscard: api.set_discard_callback = nullptr; break;
    case FixtureMode::NullFirstUnchecked: api.configure_mod_log = nullptr; break;
    case FixtureMode::NullFirstAppended: api.get_overlay_frame_info = nullptr; break;
    case FixtureMode::NullIniUpdate: api.ini_update = nullptr; break;
    case FixtureMode::NullLastUnchecked: api.prepare_hook_memory = nullptr; break;
    default: break;
    }
    if (provided > sizeof(api)) return 0;
    const uint32_t copied = std::min(provided, capacity);
    if ((copied - base) % sizeof(void*) != 0) return 0;

    api.struct_size = copied;
    if (mode == FixtureMode::TooShort) api.struct_size = base - sizeof(void*);
    if (mode == FixtureMode::PartialMember) --api.struct_size;
    if (mode == FixtureMode::TooLarge) api.struct_size = capacity + sizeof(void*);

    std::memcpy(out, &api, copied);
    return 1;
}
