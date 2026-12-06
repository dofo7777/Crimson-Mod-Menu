// 覆盖版本边界、客户端重试和合并后的真实业务操作。
// Cover version boundaries, client retry and consolidated business operations.
#include "crimson_mod_menu.hpp"
#include "test_api_v1_layout.h"
#include "mod_discovery/cmm_registry.h"
#include <array>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <thread>

#define API_EXPECT(condition) do { if (!(condition)) { std::printf("[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #condition); return 1; } } while (false)
extern "C" int TestApiFromC(void);

int TestApiVersionNegotiation() {
    CrimsonModMenuApiV1 api{};
    API_EXPECT(CrimsonModMenu_GetApi(1, &api, sizeof(api)));
    API_EXPECT(api.api_version == 1 && api.struct_size == sizeof(api));
    std::array<unsigned char, sizeof(api) + 16> buffer;
    buffer.fill(0xa5);
    const auto original = buffer;
    for (const auto version : {0u, 2u, 0xffffffffu}) {
        API_EXPECT(!CrimsonModMenu_GetApi(version, buffer.data(), static_cast<uint32_t>(buffer.size())));
        API_EXPECT(buffer == original);
    }
    for (uint32_t size = 0; size < sizeof(api); ++size) {
        buffer=original;
        const bool valid=size>=CRIMSON_MOD_MENU_API_V1_BASE_SIZE && (size-CRIMSON_MOD_MENU_API_V1_BASE_SIZE)%8==0;
        API_EXPECT(bool(CrimsonModMenu_GetApi(1,buffer.data(),size))==valid);
        if (!valid) API_EXPECT(buffer==original);
        else {
            uint32_t copied=0;
            std::memcpy(&copied,buffer.data()+4,sizeof(copied));
            API_EXPECT(copied==size);
            API_EXPECT(std::memcmp(buffer.data(),&api,sizeof(api.api_version))==0);
            API_EXPECT(std::memcmp(buffer.data()+8,reinterpret_cast<const unsigned char*>(&api)+8,size-8)==0);
            for (size_t i=size;i<buffer.size();++i) API_EXPECT(buffer[i]==0xa5);
        }
    }
    API_EXPECT(!CrimsonModMenu_GetApi(1, nullptr, sizeof(api)));
    API_EXPECT(CrimsonModMenu_GetApi(1, buffer.data(), static_cast<uint32_t>(buffer.size())));
    for (size_t i = sizeof(api); i < buffer.size(); ++i) API_EXPECT(buffer[i] == 0xa5);
    api.register_mod = nullptr;
    CrimsonModMenuApiV1 other{};
    std::thread query([&] { CrimsonModMenu_GetApi(1, &other, sizeof(other)); });
    query.join();
    API_EXPECT(other.register_mod && !api.register_mod);
    API_EXPECT(crimson::LoadApi(api));
    // 单一协商入口是产品约束，旧分散导出不应继续出现在宿主符号表。
    // A single negotiation entry is a product requirement; former feature exports must be absent from the host symbol table.
    for (const auto* symbol : {"CrimsonModMenu_GetAudioApi","CrimsonModMenu_GetHotkeyApi","CrimsonModMenu_SetItemChart",
                              "CrimsonModMenu_ShowToast","CrimsonModMenu_CopyGameFont","CrimsonModMenu_EnableHostPersistence"})
        API_EXPECT(!GetProcAddress(GetModuleHandleW(nullptr),symbol));
    API_EXPECT(TestApiFromC() == 0);
    CrimsonModRegistration reg{};
    reg.mod_id = "api_contract";
    reg.abi_version = 2;
    reg.struct_size = sizeof(reg);
    API_EXPECT(!api.register_mod(&reg));
    reg.abi_version = 1;
    --reg.struct_size;
    API_EXPECT(!api.register_mod(&reg));
    reg.struct_size = sizeof(reg);
    API_EXPECT(api.register_mod(&reg) && api.unregister_mod(reg.mod_id));
    API_EXPECT(!api.register_mod(nullptr));
    API_EXPECT(!api.update_item(nullptr, nullptr, nullptr, nullptr));
    API_EXPECT(!api.draw_text_utf8(nullptr, "text", 0, 0, 10, 10, nullptr));
    crimson::Client client;
    API_EXPECT(client.Connect());
    crimson::TextEditor editor(client, "世界", 32);
    API_EXPECT(editor.GetText() == "世界" && editor.SetText("v1"));
    crimson::TextEditor moved(std::move(editor));
    API_EXPECT(moved.GetText() == "v1" && editor.GetText().empty());
    crimson::TextEditor assigned(client);
    assigned = std::move(moved);
    API_EXPECT(assigned.GetText() == "v1" && moved.GetText().empty());
    std::printf("[PASS] TestApiVersionNegotiation\n");
    return 0;
}

int TestApiClientNegotiation() {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    struct Fixture {
        HMODULE module;
        ~Fixture() { if (module) FreeLibrary(module); }
    } fixture{LoadLibraryW((std::filesystem::path(path).parent_path() / L"cmm_api_query_host.dll").c_str())};
    API_EXPECT(fixture.module);
    auto configure = reinterpret_cast<void (*)(const CrimsonModMenuApiV1*, int)>(GetProcAddress(fixture.module, "CmmFixture_SetApi"));
    API_EXPECT(configure);
    CrimsonModMenuApiV1 source{}, api{};
    API_EXPECT(crimson::LoadApi(source));
    crimson::Client client;
    API_EXPECT(!client.Connect(nullptr));
    for (int mode = 0; mode < 5; ++mode) {
        configure(&source, mode);
        api = source;
        API_EXPECT(!crimson::LoadApi(api, fixture.module));
        API_EXPECT(!api.register_mod && !api.api_version);
        API_EXPECT(!client.Connect(fixture.module) && !client);
    }
    // 模拟宿主声明完整表但遗漏任意一个功能，客户端必须拒绝并清零。
    // Simulate a host advertising a complete table but omitting any operation; the client must reject and clear it.
#define MISSING_MEMBER(member) do { auto bad=source; bad.member=nullptr; configure(&bad,5); api=source; API_EXPECT(!crimson::LoadApi(api,fixture.module) && !api.register_mod && !api.ui_sound_event_name); } while(false)
    MISSING_MEMBER(set_item_tooltip);
    MISSING_MEMBER(show_knowledge_popup);
    MISSING_MEMBER(set_item_radial);
    MISSING_MEMBER(set_item_radial_options);
    MISSING_MEMBER(set_item_radial_state);
    MISSING_MEMBER(scroll_tab);
    MISSING_MEMBER(get_tab_scroll);
    MISSING_MEMBER(is_mod_enabled);
    MISSING_MEMBER(set_enabled_listener);
    MISSING_MEMBER(set_discard_callback);
    MISSING_MEMBER(show_input_dialog);
    MISSING_MEMBER(show_multiline_input_dialog);
    MISSING_MEMBER(open_custom_page_ex);
    MISSING_MEMBER(register_mod);
    MISSING_MEMBER(unregister_mod);
    MISSING_MEMBER(set_binding_filter);
    MISSING_MEMBER(update_item);
    MISSING_MEMBER(create_text_editor);
    MISSING_MEMBER(destroy_text_editor);
    MISSING_MEMBER(default_text_editor_style);
    MISSING_MEMBER(draw_text_editor);
    MISSING_MEMBER(get_text_editor_text);
    MISSING_MEMBER(set_text_editor_text);
    MISSING_MEMBER(focus_text_editor);
    MISSING_MEMBER(update_tab_content);
    MISSING_MEMBER(set_section_visible);
    MISSING_MEMBER(open_custom_page);
    MISSING_MEMBER(close_custom_page);
    MISSING_MEMBER(get_visible_items);
    MISSING_MEMBER(is_menu_open);
    MISSING_MEMBER(draw_text_utf8);
    MISSING_MEMBER(draw_text_wide);
    MISSING_MEMBER(refresh);
    MISSING_MEMBER(set_item_callbacks);
    MISSING_MEMBER(set_overlay_layer);
    MISSING_MEMBER(show_dialog);
    MISSING_MEMBER(close_dialog);
    MISSING_MEMBER(set_tab_actions);
    MISSING_MEMBER(set_tab_managed);
    MISSING_MEMBER(set_item_presentation);
    MISSING_MEMBER(set_item_icon);
    MISSING_MEMBER(set_table_cell_styles);
    MISSING_MEMBER(copy_active_language);
    MISSING_MEMBER(overlay_state);
    MISSING_MEMBER(copy_game_font);
    MISSING_MEMBER(game_font_revision);
    MISSING_MEMBER(enable_host_persistence);
    MISSING_MEMBER(get_stored_value);
    MISSING_MEMBER(set_item_chart);
    MISSING_MEMBER(push_chart_sample);
    MISSING_MEMBER(show_toast);
    MISSING_MEMBER(cancel_toast);
    MISSING_MEMBER(set_hotkey_listener);
    MISSING_MEMBER(set_hotkey_enabled);
    MISSING_MEMBER(audio_is_available);
    MISSING_MEMBER(play_ui_sound);
    MISSING_MEMBER(play_ui_event);
    MISSING_MEMBER(ui_sound_event_name);
    MISSING_MEMBER(update_toast);
    MISSING_MEMBER(dismiss_toast);
    MISSING_MEMBER(configure_mod_log);
    MISSING_MEMBER(log_mod_message);
    MISSING_MEMBER(flush_mod_log);
    MISSING_MEMBER(copy_mod_log_path);
    MISSING_MEMBER(scan_module_info);
    MISSING_MEMBER(scan_pattern);
    MISSING_MEMBER(scan_resolve);
    MISSING_MEMBER(scan_rtti_vtable);
    MISSING_MEMBER(install_hook);
    MISSING_MEMBER(install_hooks);
    MISSING_MEMBER(install_export_hook);
    MISSING_MEMBER(install_rtti_vtable_hook);
    MISSING_MEMBER(scan_and_install_hook);
    MISSING_MEMBER(enable_hook);
    MISSING_MEMBER(disable_hook);
    MISSING_MEMBER(set_hooks_enabled);
    MISSING_MEMBER(set_hook_priority);
    MISSING_MEMBER(remove_hook);
    MISSING_MEMBER(remove_mod_hooks);
    MISSING_MEMBER(get_hook_info);
    MISSING_MEMBER(list_target_hooks);
    MISSING_MEMBER(inspect_target_detour);
    MISSING_MEMBER(list_mod_hooks);
    MISSING_MEMBER(get_hook_diagnostics);
    MISSING_MEMBER(get_overlay_frame_info);
    MISSING_MEMBER(get_mod_data_dir);
    MISSING_MEMBER(get_mod_file_path);
    MISSING_MEMBER(file_open);
    MISSING_MEMBER(file_read);
    MISSING_MEMBER(file_write);
    MISSING_MEMBER(file_seek);
    MISSING_MEMBER(file_size);
    MISSING_MEMBER(file_flush);
    MISSING_MEMBER(file_close);
    MISSING_MEMBER(file_replace);
    MISSING_MEMBER(file_delete);
    MISSING_MEMBER(file_exists);
    MISSING_MEMBER(file_import_legacy);
    MISSING_MEMBER(file_copy);
    MISSING_MEMBER(ini_parse);
    MISSING_MEMBER(ini_release);
    MISSING_MEMBER(ini_get);
    MISSING_MEMBER(ini_visit);
    MISSING_MEMBER(ini_set);
    MISSING_MEMBER(ini_append);
    MISSING_MEMBER(ini_copy_text);
    MISSING_MEMBER(ini_update);
    MISSING_MEMBER(memory_is_readable);
    MISSING_MEMBER(memory_is_executable);
    MISSING_MEMBER(read_mod_log);
    MISSING_MEMBER(visit_mod_logs);
    MISSING_MEMBER(read_key_down);
    MISSING_MEMBER(read_gamepad);
    MISSING_MEMBER(memory_query);
    MISSING_MEMBER(memory_read);
    MISSING_MEMBER(windows_hook_install);
    MISSING_MEMBER(windows_hook_remove);
    MISSING_MEMBER(scan_imports);
    MISSING_MEMBER(prepare_hook_memory);
#undef MISSING_MEMBER
    // 每个历史前缀只校验所覆盖的字段，尾部清零；显式模块的启停操作只使用其返回表。
    // Historical prefixes validate covered fields and clear the tail; explicit modules use only enable operations from their returned table.
    for (uint32_t size = 200; size <= sizeof(source); size += 8) {
        auto prefix = source; prefix.struct_size = size;
        configure(&prefix, 5);
        API_EXPECT(client.Connect(fixture.module) && client.Api().struct_size == size);
        API_EXPECT(client.HasEnableSwitch() == (size >= 448));
        API_EXPECT(client.Api().file_copy == (size >= 800 ? source.file_copy : nullptr));
        API_EXPECT(client.Api().ini_update == (size >= 864 ? source.ini_update : nullptr));
        API_EXPECT(client.Api().prepare_hook_memory == (size >= 960 ? source.prepare_hook_memory : nullptr));
    }
    auto selected = source;
    selected.is_mod_enabled = [](const char*) -> int { return 0; };
    selected.set_enabled_listener = [](const char*, CrimsonModEnabledChangedFn, void*, uint32_t flags) -> int { return flags == 1; };
    configure(&selected, 5);
    API_EXPECT(client.Connect(fixture.module) && client.HasEnableSwitch());
    crimson::Mod selectedMod(client, "selected_host");
    API_EXPECT(!selectedMod.IsEnabled() && selectedMod.SetEnabledListener(nullptr, nullptr, 1));
    API_EXPECT(!selectedMod.SetEnabledListener(nullptr, nullptr, 0));
    configure(&source, 5);
    API_EXPECT(client.Connect(fixture.module));
    API_EXPECT(client.HasHotkeys() && client.HasAudio());
    API_EXPECT(client.Api().show_toast && client.Api().set_item_chart && client.Api().copy_game_font);
    for (const auto mode : {6,8}) {
        configure(&source,mode);
        API_EXPECT(client.Connect(fixture.module) && !client.HasHotkeys() && !client.HasAudio());
        API_EXPECT(client.Api().struct_size==CRIMSON_MOD_MENU_API_V1_BASE_SIZE);
        API_EXPECT(!client.Api().show_toast && !client.Api().ui_sound_event_name && !client.Api().dismiss_toast);
        crimson::Mod oldMod(client,"old_host");
        API_EXPECT(!client.HasEnableSwitch() && oldMod.IsEnabled() && !oldMod.SetEnabledListener(nullptr, nullptr));
        API_EXPECT(!oldMod.SetDiscardCallback(nullptr));
        CrimsonToast toast=CrimsonToastDefaults(); toast.message="unavailable";
        API_EXPECT(!oldMod.ShowToast(toast) && !oldMod.EnableHostPersistence() && !oldMod.UpdateToast(1,toast) && !oldMod.DismissToast(1));
    }
    for (const auto mode : {7,9}) {
        configure(&source,mode);
        API_EXPECT(!client.Connect(fixture.module) && !client);
    }
    configure(&source,5);
    API_EXPECT(client.Connect(fixture.module));
    crimson::Mod mod(client, "api_retry");
    API_EXPECT(mod.Register() && mod.Unregister());
    std::printf("[PASS] TestApiClientNegotiation\n");
    return 0;
}

int TestApiOperations() {
    auto& registry = cmm::ModRegistry::Instance();
    registry.Clear();
    crimson::Client client;
    API_EXPECT(client.Connect());
    crimson::Mod mod(client, "api_ops");
    int saves = 0;
    CrimsonModRegistration reg{};
    reg.user_data = &saves;
    reg.on_save_config = [](const CrimsonModConfigEntry*, uint32_t, void* user) {
        ++*static_cast<int*>(user);
        cmm::ModRegistry::Instance().UpdateTabs("api_ops");
    };
    API_EXPECT(mod.Register(reg));
    API_EXPECT(registry.SaveMod(0) && saves == 1);
    API_EXPECT(client.RefreshMods() && mod.Refresh() && mod.Refresh(nullptr, CRIMSON_REFRESH_TABS));
    API_EXPECT(!client.Api().refresh(nullptr, nullptr, CRIMSON_REFRESH_MOD));
    API_EXPECT(!client.Api().refresh("api_ops", "bad", CRIMSON_REFRESH_MOD));
    API_EXPECT(!client.Api().refresh("api_ops", nullptr, static_cast<CrimsonRefreshScope>(99)));
    int draws = 0;
    CrimsonOverlayLayer layer{};
    layer.fields = CRIMSON_OVERLAY_ALL;
    layer.on_render = [](const char*, const CrimsonOverlayRenderContext*, void* user) { ++*static_cast<int*>(user); };
    layer.user_data = &draws;
    layer.enabled = 0;
    API_EXPECT(mod.SetOverlay("hud", &layer));
    API_EXPECT(!registry.HasEnabledOverlayLayers());
    API_EXPECT(registry.OverlayState("api_ops", "hud") == 1);
    layer = {};
    layer.fields = CRIMSON_OVERLAY_ENABLED;
    layer.enabled = 1;
    API_EXPECT(mod.SetOverlay("hud", &layer));
    registry.RenderOverlayLayers({});
    API_EXPECT(draws == 1);
    API_EXPECT(registry.OverlayState("api_ops", "hud") == 2);
    layer.fields = CRIMSON_OVERLAY_ORDER;
    layer.z_order = -12;
    API_EXPECT(mod.SetOverlay("hud", &layer));
    registry.RenderOverlayLayers({});
    API_EXPECT(draws == 2);
    API_EXPECT(!mod.SetOverlay("missing", &layer));
    API_EXPECT(mod.SetOverlay("hud", nullptr) && !registry.HasEnabledOverlayLayers());
    API_EXPECT(registry.OverlayState("api_ops", "hud") == 0);
    CrimsonItemCallbacks callbacks{};
    callbacks.on_button = [](const char*, const char*, void*) {};
    callbacks.on_activated = [](const char*, const char*, const char*, void*) {};
    API_EXPECT(mod.SetItemCallbacks("button", &callbacks));
    API_EXPECT(mod.SetItemCallbacks("button", nullptr));
    API_EXPECT(mod.Unregister());
    API_EXPECT(!mod.SetItemCallbacks("button", &callbacks));
    registry.Clear();
    std::printf("[PASS] TestApiOperations\n");
    return 0;
}
