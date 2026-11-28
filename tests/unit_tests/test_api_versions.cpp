// 覆盖版本边界、客户端重试和合并后的真实业务操作。
// Cover version boundaries, client retry and consolidated business operations.
#include "crimson_mod_menu.hpp"
#include "test_api_v1_layout.h"
#include "mod_discovery/cmm_registry.h"
#include <array>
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
        API_EXPECT(!CrimsonModMenu_GetApi(1, buffer.data(), size));
        API_EXPECT(buffer == original);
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
    configure(&source, 5);
    API_EXPECT(client.Connect(fixture.module));
    API_EXPECT(!client.HasHotkeys());
    API_EXPECT(!client.HasAudio() && !client.PlaySound(CRIMSON_SOUND_DEFAULT));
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
