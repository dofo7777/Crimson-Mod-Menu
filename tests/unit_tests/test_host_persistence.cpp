// 验证宿主托管保存：全部值类型往返、合并保留未加载页签、无法读取的文件不被覆盖、无效存储值被忽略、菜单打开前读取。
// Verify host-managed saving: every value type round-trips, merges keep unloaded tabs, unreadable files are never overwritten, invalid stored values are ignored, reads work before the menu opens.
#include "crimson_mod_menu.hpp"
#include "crimson_mod_menu_persistence_api.h"
#include "test_api_access.h"
#include "mod_discovery/cmm_registry.h"
#include "mod_discovery/cmm_mod_persistence.h"
#include <windows.h>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>

namespace {
constexpr const char* kModId = "persist_test";
constexpr std::size_t kGeneral = 10, kExtra = 2;
const char* const kOptions[] = {"Low", "Mid", "High"};

struct PersistState {
    std::array<CrimsonModSettingItem, kGeneral> general{
        crimson::Toggle("enabled", "Enabled", false),
        crimson::IntSlider("count", "Count", 1, 0, 10),
        crimson::Slider("scale", "Scale", 0.5f, 0.0f, 2.0f),
        crimson::Dropdown("quality", "Quality", 0, kOptions),
        crimson::Text("name", "Name", "default", 128),
        crimson::MultilineText("notes", "Notes", "", 1024),
        crimson::Color("tint", "Tint", CrimsonColorRGBA{255, 255, 255, 255}),
        crimson::Keybind("hotkey", "Hotkey", "F6"),
        crimson::Toggle("locked", "Locked", false),
        crimson::Button("run", "Run")
    };
    std::array<CrimsonModSettingItem, kExtra> extra{
        crimson::IntSlider("level", "Level", 3, 0, 9),
        crimson::Text("motto", "Motto", "none", 64)
    };
    std::array<cmm::OwnedSettingValue, kGeneral> general_values;
    std::array<cmm::OwnedSettingValue, kExtra> extra_values;
    CrimsonModSection section{};
    std::map<std::string, int> notified;
    int saves = 0, resets = 0;
    PersistState() {
        general[8].read_only = 1;
        ResetValues();
    }
    void ResetValues() {
        for (std::size_t i = 0; i < kGeneral; ++i) general_values[i] = cmm::OwnedSettingValue::FromC(general[i].current_value);
        for (std::size_t i = 0; i < kExtra; ++i) extra_values[i] = cmm::OwnedSettingValue::FromC(extra[i].current_value);
    }
    cmm::OwnedSettingValue* Find(const char* tab, const char* key) {
        if (std::strcmp(tab, "general") == 0) {
            for (std::size_t i = 0; i < kGeneral; ++i) if (std::strcmp(general[i].key, key) == 0) return &general_values[i];
        } else {
            for (std::size_t i = 0; i < kExtra; ++i) if (std::strcmp(extra[i].key, key) == 0) return &extra_values[i];
        }
        return nullptr;
    }
};

PersistState* g_state = nullptr;

std::string ReadAll(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
void WriteAll(const std::filesystem::path& path, const std::string& text) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << text;
}

const cmm::RegisteredItem* FindItem(const std::vector<cmm::RegisteredMod>& mods, const char* tab, const char* key) {
    for (const auto& mod : mods) {
        if (mod.mod_id != kModId) continue;
        for (const auto& t : mod.tabs) {
            if (t.key != tab) continue;
            for (const auto& s : t.sections) for (const auto& item : s.items) if (item.key == key) return &item;
        }
    }
    return nullptr;
}

bool Register(bool with_save, bool with_reset) {
    CrimsonModRegistration reg{};
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.struct_size = sizeof(reg);
    reg.mod_id = kModId;
    reg.fallback_name = "Persist Test";
    reg.user_data = g_state;
    reg.get_tabs = [](const char*, CrimsonModTabList* out, void*) -> int {
        static CrimsonModTabDescriptor tabs[]{{"general", "General"}, {"extra", "Extra"}};
        out->tabs = tabs; out->tab_count = 2; return 1;
    };
    reg.get_tab_content = [](const char* tab, const char*, CrimsonModTabContent* out, void* user) -> int {
        auto& s = *static_cast<PersistState*>(user);
        if (std::strcmp(tab, "general") == 0) {
            for (std::size_t i = 0; i < kGeneral; ++i) s.general[i].current_value = s.general_values[i].ToC();
            s.section = {"main", "Main", s.general.data(), static_cast<uint32_t>(kGeneral)};
        } else {
            for (std::size_t i = 0; i < kExtra; ++i) s.extra[i].current_value = s.extra_values[i].ToC();
            s.section = {"main", "Main", s.extra.data(), static_cast<uint32_t>(kExtra)};
        }
        out->sections = &s.section; out->section_count = 1; return 1;
    };
    reg.on_setting_changed = [](const char* tab, const char* key, const CrimsonSettingValue* value, void* user) {
        auto& s = *static_cast<PersistState*>(user);
        if (auto* slot = s.Find(tab, key)) *slot = cmm::OwnedSettingValue::FromC(*value);
        ++s.notified[std::string(tab) + "/" + key];
    };
    if (with_save) reg.on_save_config = [](const CrimsonModConfigEntry*, uint32_t, void* user) {
        ++static_cast<PersistState*>(user)->saves;
    };
    if (with_reset) reg.reset_defaults = [](const char*, void* user) {
        auto& s = *static_cast<PersistState*>(user);
        ++s.resets;
        for (std::size_t i = 0; i < kExtra; ++i) s.extra_values[i] = cmm::OwnedSettingValue::FromC(s.extra[i].default_value);
    };
    return TestApi().register_mod(&reg) != 0;
}

bool SameValue(const cmm::OwnedSettingValue& a, const cmm::OwnedSettingValue& b) {
    if (a.type != b.type) return false;
    switch (a.type) {
    case CRIMSON_VALUE_BOOL: return a.bool_val == b.bool_val;
    case CRIMSON_VALUE_INT: return a.int_val == b.int_val;
    case CRIMSON_VALUE_FLOAT: return a.float_val == b.float_val;
    case CRIMSON_VALUE_STRING: return a.str_val == b.str_val;
    case CRIMSON_VALUE_COLOR: return std::memcmp(&a.color_val, &b.color_val, sizeof(a.color_val)) == 0;
    default: return true;
    }
}
}

int TestHostPersistence() {
    using namespace cmm;
#define PERSIST_CHECK(x) do { if (!(x)) { std::printf("[FAIL] HostPersistence:%d: %s\n", __LINE__, #x); return 1; } } while (false)
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const auto dir = std::filesystem::path(exe).parent_path() / L"cmm_test_persistence.mods";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    auto& store = ModPersistenceStore::Instance();
    auto& registry = ModRegistry::Instance();
    store.Clear();
    store.SetDirectory(dir.wstring());
    const auto file = dir / L"persist_test.ini";
    PERSIST_CHECK(std::filesystem::path(store.PathFor(kModId)) == file);
    PERSIST_CHECK(std::filesystem::path(store.PathFor("con")).filename() == L"_con.ini");
    PERSIST_CHECK(std::filesystem::path(store.PathFor("LPT1")).filename() == L"_LPT1.ini");
    PERSIST_CHECK(std::filesystem::path(store.PathFor("CONSOLE")).filename() == L"CONSOLE.ini");

    // 编码层：每种类型往返，字符串含分隔符、换行、反斜杠、首尾空格、Unicode 与非法 UTF-8。
    // Encoding layer: every type round-trips, strings include delimiters, line breaks, backslashes, edge spaces, Unicode and invalid UTF-8.
    {
        const char* strings[] = {"", "a=b;c#[d]", "line1\nline2\r\n\tend\\", "  padded  ", "中文 äöü 🎮 日本語", "\xFF\xFE bad", "x\\n"};
        std::vector<OwnedSettingValue> values;
        for (const char* text : strings) values.push_back(OwnedSettingValue::FromC(crimson::Value(text)));
        values.push_back(OwnedSettingValue::FromC(crimson::Value(true)));
        values.push_back(OwnedSettingValue::FromC(crimson::Value(false)));
        values.push_back(OwnedSettingValue::FromC(crimson::Value(INT32_MIN)));
        values.push_back(OwnedSettingValue::FromC(crimson::Value(INT32_MAX)));
        values.push_back(OwnedSettingValue::FromC(crimson::Value(0.1f)));
        values.push_back(OwnedSettingValue::FromC(crimson::Value(-3.4028235e38f)));
        values.push_back(OwnedSettingValue::FromC(crimson::Value(1.0e-38f)));
        values.push_back(OwnedSettingValue::FromC(crimson::Value(CrimsonColorRGBA{1, 0xAB, 0xCD, 0})));
        for (const auto& value : values) {
            const auto encoded = ModPersistenceStore::EncodeValue(value);
            OwnedSettingValue decoded;
            PERSIST_CHECK(encoded.find_first_of("\r\n") == std::string::npos && encoded.back() != ' ');
            PERSIST_CHECK(ModPersistenceStore::DecodeValue(encoded, decoded) && SameValue(decoded, value));
        }
        OwnedSettingValue bad;
        for (const char* text : {"", "x", "q:1", "b:2", "i:1.5", "i:99999999999", "f:nan", "f:inf", "c:12345", "c:GG000000",
                                 "s:\\", "s:\\q", "s:\\x4", "s:\\x00"})
            PERSIST_CHECK(!ModPersistenceStore::DecodeValue(text, bad));
    }

    // 启用前提与非法参数。
    // Enabling preconditions and invalid arguments.
    PERSIST_CHECK(CrimsonModMenu_EnableHostPersistence(nullptr, 0) == 0);
    PERSIST_CHECK(CrimsonModMenu_EnableHostPersistence("bad id", 0) == 0);
    PERSIST_CHECK(CrimsonModMenu_EnableHostPersistence(kModId, 0x80u) == 0);
    PERSIST_CHECK(!store.IsEnabled(kModId));
    CrimsonSettingValue out{};
    char text[256]{};
    uint32_t bytes = 99;
    PERSIST_CHECK(CrimsonModMenu_GetStoredValue(kModId, "general", "count", &out, text, sizeof(text), &bytes) ==
                  CRIMSON_STORED_VALUE_MISSING && out.type == CRIMSON_VALUE_NONE && bytes == 0);

    // 已有文件：未加载页签、未知键与注释必须在合并后保留。
    // Existing file: unloaded tabs, unknown keys and comments must survive the merge.
    std::filesystem::create_directories(dir);
    WriteAll(file, "; my note\r\n[general]\r\nlegacy=i:5\r\n\r\n[extra]\r\nlevel=i:7\r\nmotto=s:keep = me; ok\r\n");
    PERSIST_CHECK(CrimsonModMenu_EnableHostPersistence(kModId, CRIMSON_HOST_PERSISTENCE_DEFAULT) == 1);
    PERSIST_CHECK(store.IsEnabled(kModId));

    registry.Clear();
    PersistState state;
    g_state = &state;
    PERSIST_CHECK(Register(false, false));
    registry.EnsureModTabsLoaded(0, "eng");
    registry.EnsureTabContentLoaded(0, 0, "eng");
    PERSIST_CHECK(state.notified.empty());
    auto change = [&](const char* key, CrimsonSettingValue value) {
        return registry.ApplySettingChange(kModId, "general", key, OwnedSettingValue::FromC(value));
    };
    const char* kName = "Ünïcødé = name; [x] #1 ";
    const char* kNotes = "first line\nsecond = line;\r\n\\ trailing\\";
    PERSIST_CHECK(change("enabled", crimson::Value(true)));
    PERSIST_CHECK(change("count", crimson::Value(7)));
    PERSIST_CHECK(change("scale", crimson::Value(1.25f)));
    PERSIST_CHECK(change("quality", crimson::Value(2)));
    PERSIST_CHECK(change("name", crimson::Value(kName)));
    PERSIST_CHECK(change("notes", crimson::Value(kNotes)));
    PERSIST_CHECK(change("tint", crimson::Value(CrimsonColorRGBA{10, 20, 30, 40})));
    PERSIST_CHECK(change("hotkey", crimson::Value("Ctrl+F6")));
    // 无 on_save_config 时宿主保存仍然成功。
    // Host saving succeeds without an on_save_config.
    PERSIST_CHECK(registry.SaveMod(0) && !registry.HasUnsavedChanges(0));
    {
        const auto content = ReadAll(file);
        PERSIST_CHECK(content.find("; my note") != std::string::npos);
        PERSIST_CHECK(content.find("legacy=i:5") != std::string::npos);
        PERSIST_CHECK(content.find("level=i:7") != std::string::npos);
        PERSIST_CHECK(content.find("motto=s:keep = me; ok") != std::string::npos);
        PERSIST_CHECK(content.find("count=i:7") != std::string::npos);
        PERSIST_CHECK(content.find("tint=c:0A141E28") != std::string::npos);
        PERSIST_CHECK(content.find("locked=") == std::string::npos && content.find("run=") == std::string::npos);
        PERSIST_CHECK(!std::filesystem::exists(dir / L"persist_test.ini.tmp"));
    }

    // 新会话：菜单从未打开、模组尚未注册时即可读取全部类型。
    // New session: every type is readable before the menu ever opens and before the mod registers.
    registry.Clear();
    store.Clear();
    PERSIST_CHECK(CrimsonModMenu_GetStoredValue(kModId, "general", "count", &out, nullptr, 0, &bytes) == CRIMSON_STORED_VALUE_FOUND &&
                  out.type == CRIMSON_VALUE_INT && out.int_val == 7 && bytes == 0);
    PERSIST_CHECK(CrimsonModMenu_GetStoredValue(kModId, "general", "enabled", &out, nullptr, 0, nullptr) == 1 &&
                  out.type == CRIMSON_VALUE_BOOL && out.bool_val == 1);
    PERSIST_CHECK(CrimsonModMenu_GetStoredValue(kModId, "general", "scale", &out, nullptr, 0, nullptr) == 1 &&
                  out.type == CRIMSON_VALUE_FLOAT && out.float_val == 1.25f);
    PERSIST_CHECK(CrimsonModMenu_GetStoredValue(kModId, "general", "tint", &out, nullptr, 0, nullptr) == 1 &&
                  out.type == CRIMSON_VALUE_COLOR && out.color_val.r == 10 && out.color_val.a == 40);
    PERSIST_CHECK(CrimsonModMenu_GetStoredValue(kModId, "extra", "level", &out, nullptr, 0, nullptr) == 1 && out.int_val == 7);
    char tiny[4]{};
    PERSIST_CHECK(CrimsonModMenu_GetStoredValue(kModId, "general", "name", &out, tiny, sizeof(tiny), &bytes) ==
                  CRIMSON_STORED_VALUE_BUFFER_TOO_SMALL && bytes == std::strlen(kName) + 1 && !out.str_val);
    PERSIST_CHECK(CrimsonModMenu_GetStoredValue(kModId, "general", "name", &out, text, sizeof(text), &bytes) == 1 &&
                  out.type == CRIMSON_VALUE_STRING && out.str_val == text && std::strcmp(text, kName) == 0);
    {
        CrimsonSettingValue value{};
        std::string owned;
        PERSIST_CHECK(crimson::GetStoredValue(kModId, "general", "notes", value, owned, GetModuleHandleW(nullptr)) &&
                      owned == kNotes && value.str_val == owned.c_str());
        PERSIST_CHECK(!crimson::GetStoredValue(kModId, "general", "missing", value, owned, GetModuleHandleW(nullptr)) &&
                      value.type == CRIMSON_VALUE_NONE && owned.empty());
        PERSIST_CHECK(crimson::EnableHostPersistence(kModId, 0, GetModuleHandleW(nullptr)));
    }

    // 加载页签时存储值覆盖模组提供的默认值，并逐项通知模组。
    // Loading a tab overrides the mod's defaults with stored values and notifies the mod per item.
    state = PersistState{};
    PERSIST_CHECK(Register(true, true));
    registry.EnsureModTabsLoaded(0, "eng");
    registry.EnsureTabContentLoaded(0, 0, "eng");
    {
        const auto mods = registry.GetModsSnapshot();
        PERSIST_CHECK(FindItem(mods, "general", "count")->current_value.int_val == 7);
        PERSIST_CHECK(FindItem(mods, "general", "name")->current_value.str_val == kName);
        PERSIST_CHECK(FindItem(mods, "general", "notes")->current_value.str_val == kNotes);
        PERSIST_CHECK(FindItem(mods, "general", "hotkey")->current_value.str_val == "Ctrl+F6");
        PERSIST_CHECK(FindItem(mods, "general", "scale")->current_value.float_val == 1.25f);
        PERSIST_CHECK(state.notified.size() == 8 && state.notified["general/quality"] == 1);
        PERSIST_CHECK(state.general_values[1].int_val == 7 && state.general_values[4].str_val == kName);
        PERSIST_CHECK(!registry.HasUnsavedChanges(0));
    }

    // 刷新或切换语言不会再次套用，未保存的编辑保持不变。
    // Refreshing or switching language does not reapply, so unsaved edits stay.
    PERSIST_CHECK(change("count", crimson::Value(3)));
    PERSIST_CHECK(registry.RefreshTab(kModId, "general"));
    registry.EnsureTabContentLoaded(0, 0, "zho-cn");
    PERSIST_CHECK(FindItem(registry.GetModsSnapshot(), "general", "count")->current_value.int_val == 3);
    PERSIST_CHECK(state.notified["general/count"] == 2);
    // 放弃修改后重新载入恢复存储值，并通知模组。
    // Discarding reloads the stored value and notifies the mod.
    PERSIST_CHECK(registry.DiscardModChanges(0));
    registry.EnsureTabContentLoaded(0, 0, "eng");
    PERSIST_CHECK(FindItem(registry.GetModsSnapshot(), "general", "count")->current_value.int_val == 7);
    PERSIST_CHECK(state.general_values[1].int_val == 7 && state.notified["general/count"] == 3);

    // 同时提供 on_save_config 时两者都会执行。
    // With an on_save_config, both saves run.
    PERSIST_CHECK(change("count", crimson::Value(9)));
    PERSIST_CHECK(registry.SaveMod(0) && state.saves == 1);
    PERSIST_CHECK(ReadAll(file).find("count=i:9") != std::string::npos);

    // 对控件无效的存储值（越界、选项外、类型不符、单行文本换行、非法绑定）被忽略。
    // Stored values invalid for the control (out of range, missing option, wrong type, newline in single-line text, bad binding) are ignored.
    WriteAll(file, "[general]\r\ncount=i:99\r\nquality=i:7\r\nenabled=s:yes\r\nname=s:a\\nb\r\nhotkey=s:NotAKey+\r\n"
                   "scale=i:1\r\ntint=garbage\r\nnotes=s:ok\r\n");
    registry.Clear();
    store.Clear();
    PERSIST_CHECK(CrimsonModMenu_EnableHostPersistence(kModId, 0) == 1);
    state = PersistState{};
    PERSIST_CHECK(Register(false, false));
    registry.EnsureModTabsLoaded(0, "eng");
    registry.EnsureTabContentLoaded(0, 0, "eng");
    {
        const auto mods = registry.GetModsSnapshot();
        PERSIST_CHECK(FindItem(mods, "general", "count")->current_value.int_val == 1);
        PERSIST_CHECK(FindItem(mods, "general", "quality")->current_value.int_val == 0);
        PERSIST_CHECK(FindItem(mods, "general", "enabled")->current_value.type == CRIMSON_VALUE_BOOL);
        PERSIST_CHECK(FindItem(mods, "general", "name")->current_value.str_val == "default");
        PERSIST_CHECK(FindItem(mods, "general", "hotkey")->current_value.str_val == "F6");
        PERSIST_CHECK(FindItem(mods, "general", "scale")->current_value.float_val == 0.5f);
        PERSIST_CHECK(FindItem(mods, "general", "notes")->current_value.str_val == "ok");
        PERSIST_CHECK(state.notified.size() == 1 && state.notified["general/notes"] == 1);
    }

    // 文件存在但无法读取（非 UTF-8）时绝不覆盖，保存失败并保留未保存状态。
    // An existing but unreadable (non-UTF-8) file is never overwritten; the save fails and keeps the unsaved state.
    const std::string unreadable = "[general]\r\ncount=i:4\r\nname=s:\xC0\xAF\xFF\r\n";
    WriteAll(file, unreadable);
    PERSIST_CHECK(change("count", crimson::Value(5)));
    PERSIST_CHECK(!registry.SaveMod(0) && registry.HasUnsavedChanges(0));
    PERSIST_CHECK(ReadAll(file) == unreadable);
    store.Clear();
    PERSIST_CHECK(CrimsonModMenu_EnableHostPersistence(kModId, 0) == 1);
    PERSIST_CHECK(CrimsonModMenu_GetStoredValue(kModId, "general", "count", &out, nullptr, 0, nullptr) == CRIMSON_STORED_VALUE_MISSING);
    PERSIST_CHECK(!registry.SaveMod(0) && ReadAll(file) == unreadable);
    // 修复文件后可以再次保存。
    // Saving works again once the file is repaired.
    WriteAll(file, "[extra]\r\nlevel=i:8\r\n");
    PERSIST_CHECK(registry.SaveMod(0) && !registry.HasUnsavedChanges(0));
    PERSIST_CHECK(ReadAll(file).find("count=i:5") != std::string::npos && ReadAll(file).find("level=i:8") != std::string::npos);

    // 模组重置全部页签后，保存清除未加载页签的存储值，此前加载时也不再套用。
    // After the mod resets all tabs, saving drops stored values of unloaded tabs, and they are not applied before that either.
    registry.Clear();
    store.Clear();
    PERSIST_CHECK(CrimsonModMenu_EnableHostPersistence(kModId, 0) == 1);
    state = PersistState{};
    PERSIST_CHECK(Register(false, true));
    registry.EnsureModTabsLoaded(0, "eng");
    registry.EnsureTabContentLoaded(0, 0, "eng");
    PERSIST_CHECK(registry.ResetToDefaults(0, -1) && state.resets == 1);
    registry.EnsureTabContentLoaded(0, 1, "eng");
    PERSIST_CHECK(FindItem(registry.GetModsSnapshot(), "extra", "level")->current_value.int_val == 3);
    PERSIST_CHECK(registry.SaveMod(0));
    PERSIST_CHECK(ReadAll(file).find("level=i:8") == std::string::npos && ReadAll(file).find("level=i:3") != std::string::npos);

    // 未启用的模组仍需自己的保存回调。
    // Mods without host persistence still need their own save callback.
    registry.Clear();
    store.Clear();
    state = PersistState{};
    PERSIST_CHECK(Register(false, false));
    registry.EnsureModTabsLoaded(0, "eng");
    registry.EnsureTabContentLoaded(0, 0, "eng");
    PERSIST_CHECK(FindItem(registry.GetModsSnapshot(), "general", "count")->current_value.int_val == 1 && state.notified.empty());
    PERSIST_CHECK(change("count", crimson::Value(2)));
    PERSIST_CHECK(!registry.SaveMod(0) && registry.HasUnsavedChanges(0));

    registry.Clear();
    store.Clear();
    store.SetDirectory({});
    g_state = nullptr;
    std::filesystem::remove_all(dir, ec);
    std::printf("[PASS] TestHostPersistence\n");
    return 0;
#undef PERSIST_CHECK
}

#include "mod_discovery/cmm_control_values.h"

// 存储值校验也覆盖范围滑块与文件路径，否则这两类设置在加载时不会被套用。
// Stored-value validation also covers range sliders and file paths; otherwise those settings are never re-applied on load.
int TestStoredRangeAndPathValues() {
#define RANGE_CHECK(x) do { if (!(x)) { std::fprintf(stderr, "Stored range/path check failed at %d: %s\n", __LINE__, #x); return 1; } } while (false)
    cmm::RegisteredItem range;
    range.control_type = CRIMSON_CONTROL_RANGE_SLIDER;
    range.min_value = 0.0f;
    range.max_value = 100.0f;
    range.max_length = 64;
    auto text = [](const char* s) {
        cmm::OwnedSettingValue v;
        v.type = CRIMSON_VALUE_STRING;
        v.str_val = s;
        return v;
    };
    RANGE_CHECK(cmm::ValidValue(range, text("20,80")));
    RANGE_CHECK(cmm::ValidValue(range, text("0,100")));
    RANGE_CHECK(!cmm::ValidValue(range, text("-5,80")));
    RANGE_CHECK(!cmm::ValidValue(range, text("20,180")));
    RANGE_CHECK(!cmm::ValidValue(range, text("garbage")));
    RANGE_CHECK(!cmm::ValidValue(range, text("20,\n80")));
    cmm::OwnedSettingValue number;
    number.type = CRIMSON_VALUE_INT;
    RANGE_CHECK(!cmm::ValidValue(range, number));
    cmm::RegisteredItem path;
    path.control_type = CRIMSON_CONTROL_FILE_PATH;
    path.max_length = 260;
    RANGE_CHECK(cmm::ValidValue(path, text("C:/Games/file.ini")));
    RANGE_CHECK(!cmm::ValidValue(path, text("C:/a\nb")));
#undef RANGE_CHECK
    std::printf("[PASS] TestStoredRangeAndPathValues\n");
    return 0;
}
