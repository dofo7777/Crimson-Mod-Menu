// API 回归覆盖版本协商、缓冲区边界、新旧调用混用以及旧宿主回退。
// API regression coverage for negotiation, buffer boundaries, mixed legacy/table calls and legacy host fallback.
#include "crimson_mod_menu.hpp"
#include "test_api_v1_layout.h"
#include "mod_discovery/cmm_registry.h"
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <thread>

#define API_EXPECT(condition) do { if (!(condition)) { std::printf("[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #condition); return 1; } } while (false)

extern "C" int TestApiFromC(void);

namespace {
struct SaveCounts { int legacy = 0; int bulk = 0; bool reentered = false; };

void LegacySave(void* user) {
    auto& state = *static_cast<SaveCounts*>(user);
    ++state.legacy;
    state.reentered = crimson::UpdateTabs("api_save_compat");
}

void BulkSave(const CrimsonModConfigEntry*, uint32_t, void* user) {
    ++static_cast<SaveCounts*>(user)->bulk;
}

// RAII 确保任何断言退出后都卸载模拟宿主。
// RAII unloads fixture hosts even when assertions return early.
struct Fixture {
    HMODULE module = nullptr;
    explicit Fixture(const wchar_t* name) {
        wchar_t path[MAX_PATH]{};
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        module = LoadLibraryW((std::filesystem::path(path).parent_path() / name).c_str());
    }
    ~Fixture() { if (module) FreeLibrary(module); }
};
}

int TestApiVersionNegotiation() {
    CrimsonModMenuApiV1 api{};
    API_EXPECT(CrimsonModMenu_GetApi(1, &api, sizeof(api)) == 1);
    API_EXPECT(api.api_version == 1 && api.struct_size == sizeof(api));
    const auto host = GetModuleHandleW(nullptr);
    API_EXPECT(api.register_mod == &CrimsonModMenu_Register);
    API_EXPECT(api.register_mod == reinterpret_cast<CrimsonModMenuRegisterFn>(GetProcAddress(host, "CrimsonModMenu_Register")));
    API_EXPECT(api.unregister_mod == &CrimsonModMenu_Unregister);
    API_EXPECT(api.unregister_mod == reinterpret_cast<CrimsonModMenuUnregisterFn>(GetProcAddress(host, "CrimsonModMenu_Unregister")));
    API_EXPECT(api.refresh_tab == &CrimsonModMenu_RefreshTab);
    API_EXPECT(api.refresh_tab == reinterpret_cast<CrimsonModMenuRefreshTabFn>(GetProcAddress(host, "CrimsonModMenu_RefreshTab")));
    API_EXPECT(api.refresh_mod_list == &CrimsonModMenu_RefreshModList);
    API_EXPECT(api.refresh_mod_list == reinterpret_cast<CrimsonModMenuRefreshModListFn>(GetProcAddress(host, "CrimsonModMenu_RefreshModList")));
    API_EXPECT(api.set_binding_filter == &CrimsonModMenu_SetBindingFilter);
    API_EXPECT(api.set_binding_filter == reinterpret_cast<CrimsonModMenuSetBindingFilterFn>(GetProcAddress(host, "CrimsonModMenu_SetBindingFilter")));
    API_EXPECT(api.update_item == &CrimsonModMenu_UpdateItem);
    API_EXPECT(api.update_item == reinterpret_cast<CrimsonModMenuUpdateItemFn>(GetProcAddress(host, "CrimsonModMenu_UpdateItem")));
    API_EXPECT(api.create_text_editor == &CrimsonModMenu_CreateTextEditor);
    API_EXPECT(api.create_text_editor == reinterpret_cast<CrimsonModMenuCreateTextEditorFn>(GetProcAddress(host, "CrimsonModMenu_CreateTextEditor")));
    API_EXPECT(api.destroy_text_editor == &CrimsonModMenu_DestroyTextEditor);
    API_EXPECT(api.destroy_text_editor == reinterpret_cast<CrimsonModMenuDestroyTextEditorFn>(GetProcAddress(host, "CrimsonModMenu_DestroyTextEditor")));
    API_EXPECT(api.default_text_editor_style == &CrimsonModMenu_DefaultTextEditorStyle);
    API_EXPECT(api.default_text_editor_style == reinterpret_cast<CrimsonModMenuDefaultTextEditorStyleFn>(GetProcAddress(host, "CrimsonModMenu_DefaultTextEditorStyle")));
    API_EXPECT(api.draw_text_editor == &CrimsonModMenu_DrawTextEditor);
    API_EXPECT(api.draw_text_editor == reinterpret_cast<CrimsonModMenuDrawTextEditorFn>(GetProcAddress(host, "CrimsonModMenu_DrawTextEditor")));
    API_EXPECT(api.get_text_editor_text == &CrimsonModMenu_GetTextEditorText);
    API_EXPECT(api.get_text_editor_text == reinterpret_cast<CrimsonModMenuGetTextEditorTextFn>(GetProcAddress(host, "CrimsonModMenu_GetTextEditorText")));
    API_EXPECT(api.set_text_editor_text == &CrimsonModMenu_SetTextEditorText);
    API_EXPECT(api.set_text_editor_text == reinterpret_cast<CrimsonModMenuSetTextEditorTextFn>(GetProcAddress(host, "CrimsonModMenu_SetTextEditorText")));
    API_EXPECT(api.focus_text_editor == &CrimsonModMenu_FocusTextEditor);
    API_EXPECT(api.focus_text_editor == reinterpret_cast<CrimsonModMenuFocusTextEditorFn>(GetProcAddress(host, "CrimsonModMenu_FocusTextEditor")));
    API_EXPECT(api.register_button == &CrimsonModMenu_RegisterButton);
    API_EXPECT(api.register_button == reinterpret_cast<CrimsonModMenuRegisterButtonFn>(GetProcAddress(host, "CrimsonModMenu_RegisterButton")));
    API_EXPECT(api.register_item_activated == &CrimsonModMenu_RegisterItemActivated);
    API_EXPECT(api.register_item_activated == reinterpret_cast<CrimsonModMenuRegisterItemActivatedFn>(GetProcAddress(host, "CrimsonModMenu_RegisterItemActivated")));
    API_EXPECT(api.update_tabs == &CrimsonModMenu_UpdateTabs);
    API_EXPECT(api.update_tabs == reinterpret_cast<CrimsonModMenuUpdateTabsFn>(GetProcAddress(host, "CrimsonModMenu_UpdateTabs")));
    API_EXPECT(api.update_tab_content == &CrimsonModMenu_UpdateTabContent);
    API_EXPECT(api.update_tab_content == reinterpret_cast<CrimsonModMenuUpdateTabContentFn>(GetProcAddress(host, "CrimsonModMenu_UpdateTabContent")));
    API_EXPECT(api.set_section_visible == &CrimsonModMenu_SetSectionVisible);
    API_EXPECT(api.set_section_visible == reinterpret_cast<CrimsonModMenuSetSectionVisibleFn>(GetProcAddress(host, "CrimsonModMenu_SetSectionVisible")));
    API_EXPECT(api.open_custom_page == &CrimsonModMenu_OpenCustomPage);
    API_EXPECT(api.open_custom_page == reinterpret_cast<CrimsonModMenuOpenCustomPageFn>(GetProcAddress(host, "CrimsonModMenu_OpenCustomPage")));
    API_EXPECT(api.close_custom_page == &CrimsonModMenu_CloseCustomPage);
    API_EXPECT(api.close_custom_page == reinterpret_cast<CrimsonModMenuCloseCustomPageFn>(GetProcAddress(host, "CrimsonModMenu_CloseCustomPage")));
    API_EXPECT(api.get_visible_items == &CrimsonModMenu_GetVisibleItems);
    API_EXPECT(api.get_visible_items == reinterpret_cast<CrimsonModMenuGetVisibleItemsFn>(GetProcAddress(host, "CrimsonModMenu_GetVisibleItems")));
    API_EXPECT(api.is_menu_open == &CrimsonModMenu_IsMenuOpen);
    API_EXPECT(api.is_menu_open == reinterpret_cast<CrimsonModMenuIsMenuOpenFn>(GetProcAddress(host, "CrimsonModMenu_IsMenuOpen")));
    API_EXPECT(api.register_overlay_layer == &CrimsonModMenu_RegisterOverlayLayer);
    API_EXPECT(api.register_overlay_layer == reinterpret_cast<CrimsonModMenuRegisterOverlayLayerFn>(GetProcAddress(host, "CrimsonModMenu_RegisterOverlayLayer")));
    API_EXPECT(api.unregister_overlay_layer == &CrimsonModMenu_UnregisterOverlayLayer);
    API_EXPECT(api.unregister_overlay_layer == reinterpret_cast<CrimsonModMenuUnregisterOverlayLayerFn>(GetProcAddress(host, "CrimsonModMenu_UnregisterOverlayLayer")));
    API_EXPECT(api.set_overlay_layer_order == &CrimsonModMenu_SetOverlayLayerOrder);
    API_EXPECT(api.set_overlay_layer_order == reinterpret_cast<CrimsonModMenuSetOverlayLayerOrderFn>(GetProcAddress(host, "CrimsonModMenu_SetOverlayLayerOrder")));
    API_EXPECT(api.set_overlay_layer_enabled == &CrimsonModMenu_SetOverlayLayerEnabled);
    API_EXPECT(api.set_overlay_layer_enabled == reinterpret_cast<CrimsonModMenuSetOverlayLayerEnabledFn>(GetProcAddress(host, "CrimsonModMenu_SetOverlayLayerEnabled")));
    API_EXPECT(api.draw_text_utf8 == &CrimsonModMenu_DrawTextUtf8);
    API_EXPECT(api.draw_text_utf8 == reinterpret_cast<CrimsonModMenuDrawTextUtf8Fn>(GetProcAddress(host, "CrimsonModMenu_DrawTextUtf8")));
    API_EXPECT(api.draw_text_wide == &CrimsonModMenu_DrawTextWide);
    API_EXPECT(api.draw_text_wide == reinterpret_cast<CrimsonModMenuDrawTextWideFn>(GetProcAddress(host, "CrimsonModMenu_DrawTextWide")));
    API_EXPECT(api.draw_text_utf8_ex == &CrimsonModMenu_DrawTextUtf8Ex);
    API_EXPECT(api.draw_text_utf8_ex == reinterpret_cast<CrimsonModMenuDrawTextUtf8ExFn>(GetProcAddress(host, "CrimsonModMenu_DrawTextUtf8Ex")));
    API_EXPECT(api.draw_text_wide_ex == &CrimsonModMenu_DrawTextWideEx);
    API_EXPECT(api.draw_text_wide_ex == reinterpret_cast<CrimsonModMenuDrawTextWideExFn>(GetProcAddress(host, "CrimsonModMenu_DrawTextWideEx")));

    // 所有拒绝路径保持缓冲区不变；大缓冲区的尾部哨兵也不能被写入。
    // All rejection paths preserve the buffer, and oversized buffer tail sentinels must remain untouched.
    std::array<unsigned char, sizeof(api) + 16> buffer;
    buffer.fill(0xa5);
    const auto original = buffer;
    for (const auto version : {0u, 2u, 0xffffffffu}) {
        API_EXPECT(CrimsonModMenu_GetApi(version, buffer.data(), static_cast<uint32_t>(buffer.size())) == 0);
        API_EXPECT(buffer == original);
    }
    for (uint32_t size = 0; size < sizeof(api); ++size) {
        API_EXPECT(CrimsonModMenu_GetApi(1, buffer.data(), size) == 0);
        API_EXPECT(buffer == original);
    }
    API_EXPECT(CrimsonModMenu_GetApi(1, nullptr, sizeof(api)) == 0);
    API_EXPECT(CrimsonModMenu_GetApi(1, buffer.data(), static_cast<uint32_t>(buffer.size())) == 1);
    for (size_t i = sizeof(api); i < buffer.size(); ++i) API_EXPECT(buffer[i] == 0xa5);

    // 独立调用者获得自己的表，修改副本不能影响宿主或其他线程。
    // Independent callers own their table copies; mutating one must not affect the host or other threads.
    api.register_mod = nullptr;
    CrimsonModMenuApiV1 other{};
    std::thread query([&] { CrimsonModMenu_GetApi(1, &other, sizeof(other)); });
    query.join();
    API_EXPECT(other.register_mod == &CrimsonModMenu_Register);
    API_EXPECT(crimson::v1::LoadApi(api));
    API_EXPECT(TestApiFromC() == 0);

    CrimsonModRegistration reg{};
    reg.mod_id = "api_cpp_consumer";
    reg.abi_version = 2;
    reg.struct_size = sizeof(reg);
    API_EXPECT(!api.register_mod(&reg));
    reg.abi_version = 1;
    reg.struct_size = sizeof(reg);
    API_EXPECT(crimson::Register(&reg));
    API_EXPECT(api.unregister_mod(reg.mod_id));
    API_EXPECT(api.register_mod(&reg));
    API_EXPECT(crimson::v1::Unregister(reg.mod_id));
    API_EXPECT(!api.register_mod(nullptr));
    API_EXPECT(!api.update_item(nullptr, nullptr, nullptr, nullptr));
    API_EXPECT(!api.draw_text_utf8_ex(nullptr, "text", 0, 0, 10, 10, nullptr));
    {
        crimson::TextEditor editor("世界", 32);
        API_EXPECT(editor.GetText() == "世界");
        API_EXPECT(editor.SetText("v1"));
        crimson::v1::TextEditor moved(std::move(editor));
        API_EXPECT(moved.GetText() == "v1" && editor.GetText().empty());
    }
    std::printf("[PASS] TestApiVersionNegotiation\n");
    return 0;
}

int TestApiLegacyFallback() {
    Fixture legacy(L"cmm_api_legacy_host.dll");
    Fixture query(L"cmm_api_query_host.dll");
    API_EXPECT(legacy.module && query.module);
    CrimsonModMenuApiV1 api{};
    API_EXPECT(!crimson::v1::LoadApi(api, nullptr));
    API_EXPECT(!api.register_mod && !api.api_version);
    API_EXPECT(crimson::v1::LoadApi(api, legacy.module));
    API_EXPECT(api.register_mod && api.unregister_mod && !api.create_text_editor);
    CrimsonModRegistration reg{};
    reg.abi_version = 1;
    reg.struct_size = sizeof(reg);
    reg.mod_id = "fixture_client";
    API_EXPECT(api.register_mod(&reg) && api.unregister_mod(reg.mod_id));
    auto resolve_register = [&](HMODULE module) {
        return crimson::v1::detail::Resolve(&CrimsonModMenuApiV1::register_mod, "CrimsonModMenu_Register", module);
    };
    API_EXPECT(resolve_register(legacy.module));
    API_EXPECT(!crimson::v1::detail::Resolve(&CrimsonModMenuApiV1::create_text_editor, "CrimsonModMenu_CreateTextEditor", legacy.module));

    auto set_mode = reinterpret_cast<void (*)(int)>(GetProcAddress(query.module, "CmmFixture_SetQueryMode"));
    API_EXPECT(set_mode);
    for (int mode = 0; mode < 5; ++mode) {
        set_mode(mode);
        API_EXPECT(!crimson::v1::LoadApi(api, query.module));
        API_EXPECT(!api.register_mod && !api.api_version);
        API_EXPECT(!resolve_register(query.module));
    }
    set_mode(5);
    API_EXPECT(crimson::v1::LoadApi(api, query.module));
    API_EXPECT(api.register_mod(&reg));
    API_EXPECT(resolve_register(query.module));
    std::printf("[PASS] TestApiLegacyFallback\n");
    return 0;
}

int TestApiLegacySaveCallback() {
    auto& registry = cmm::ModRegistry::Instance();
    registry.Clear();
    SaveCounts counts;
    CrimsonModRegistration reg{};
    reg.abi_version = 1;
    reg.struct_size = sizeof(reg);
    reg.mod_id = "api_save_compat";
    reg.user_data = &counts;
    reg.save_settings = &LegacySave;
    API_EXPECT(crimson::v1::Register(&reg));
    API_EXPECT(registry.SaveMod(0));
    API_EXPECT(counts.legacy == 1 && counts.bulk == 0 && counts.reentered);
    reg.on_save_config = &BulkSave;
    API_EXPECT(crimson::Register(&reg));
    API_EXPECT(registry.SaveMod(0));
    API_EXPECT(counts.legacy == 1 && counts.bulk == 1);
    reg.save_settings = nullptr;
    reg.on_save_config = nullptr;
    API_EXPECT(crimson::Register(&reg));
    API_EXPECT(!registry.SaveMod(0));
    API_EXPECT(crimson::Unregister(reg.mod_id));
    std::printf("[PASS] TestApiLegacySaveCallback\n");
    return 0;
}
