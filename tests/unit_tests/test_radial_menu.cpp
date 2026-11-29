// 轮盘快捷菜单：方向选择、分页与返回状态机、控件筛选、经注册表应用修改、触发键与输入隔离，以及离屏渲染预览。
// Radial quick menu: direction selection, paging/back state machine, control filtering, registry-driven changes, trigger and input isolation, and offscreen preview rendering.
#include "crimson_mod_menu.hpp"
#include "crimson_mod_menu_ui_api.h"
#include "test_api_access.h"
#include "mod_discovery/cmm_registry.h"
#include "overlay/ui/cmm_radial_menu.h"
#include "overlay/ui/cmm_ui_controller.h"
#include "overlay/cmm_overlay.h"
#include "overlay/cmm_overlay_renderer.h"
#include "overlay/cmm_overlay_input.h"
#include "overlay/cmm_overlay_assets.h"
#include "overlay/cmm_font_loader.h"
#include "core/cmm_config.h"
#include "bridge/cmm_i18n.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <numbers>
#include <string>
#include <vector>

namespace cmm::ui {
struct RadialTestAccess {
    static void Settle(RadialMenu& r, ULONGLONG now) { r.m_openTick = now - 1000; r.m_hoverTick = now - 1000; }
    static bool Apply(RadialMenu& r, const RadialSlice& slice, int direction) { return r.ApplyItem(slice, direction); }
    static void Hover(RadialMenu& r, int index) { r.m_hovered = index; }
};
}

namespace {

// 模组内容：值在回调中持久化，内容重载时回写当前值，与真实模组一致。
// Mod content: values persist through callbacks and are written back on reload, like a real mod.
struct RadialMod {
    std::string id, name, version, author;
    std::vector<CrimsonModSettingItem> items;
    std::vector<cmm::OwnedSettingValue> values;
    CrimsonModSection section{};
    int saves = 0, buttons = 0, changes = 0;
    std::string lastChanged;
    void Init() {
        values.clear();
        for (const auto& item : items) values.push_back(cmm::OwnedSettingValue::FromC(item.current_value));
    }
};

constexpr const char* kWeatherPresets[] = {"Clear", "Rain", "Storm", "Fog"};
constexpr const char* kSeasons[] = {"Spring", "Summer", "Autumn", "Winter"};
constexpr const char* kQuality[] = {"Low", "Medium", "High"};

CrimsonModRegistration MakeRegistration(RadialMod& mod) {
    CrimsonModRegistration reg{};
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.struct_size = sizeof(reg);
    reg.mod_id = mod.id.c_str();
    reg.fallback_name = mod.name.c_str();
    reg.mod_version = mod.version.c_str();
    reg.mod_author = mod.author.c_str();
    reg.user_data = &mod;
    reg.get_tabs = [](const char*, CrimsonModTabList* out, void*) -> int {
        static CrimsonModTabDescriptor tabs[]{{"main", "Main"}};
        out->tabs = tabs; out->tab_count = 1; return 1;
    };
    reg.get_tab_content = [](const char*, const char*, CrimsonModTabContent* out, void* user) -> int {
        auto& m = *static_cast<RadialMod*>(user);
        for (std::size_t i = 0; i < m.items.size(); ++i) m.items[i].current_value = m.values[i].ToC();
        m.section = {"main", "Main", m.items.data(), static_cast<uint32_t>(m.items.size())};
        out->sections = &m.section; out->section_count = 1; return 1;
    };
    reg.on_setting_changed = [](const char*, const char* key, const CrimsonSettingValue* value, void* user) {
        auto& m = *static_cast<RadialMod*>(user);
        ++m.changes;
        m.lastChanged = key;
        for (std::size_t i = 0; i < m.items.size(); ++i)
            if (std::strcmp(m.items[i].key, key) == 0 && value->type != CRIMSON_VALUE_NONE) m.values[i] = cmm::OwnedSettingValue::FromC(*value);
    };
    reg.on_button_clicked = [](const char*, const char*, void* user) { ++static_cast<RadialMod*>(user)->buttons; };
    reg.on_save_config = [](const CrimsonModConfigEntry*, uint32_t, void* user) { ++static_cast<RadialMod*>(user)->saves; };
    return reg;
}

// 固定 8 格环上第 index 格的中心点（1080p 虚拟坐标）。
// Center of ring slot index on the fixed 8-slot ring (1080p virtual coordinates).
D2D1_POINT_2F SlicePoint(std::size_t index, float radius = 220.0f) {
    const float angle = 2.0f * std::numbers::pi_v<float> * static_cast<float>(index) /
                        static_cast<float>(cmm::ui::RadialMenu::kRingSlots);
    return {960.0f + radius * std::sin(angle), 540.0f - radius * std::cos(angle)};
}

int IndexOf(const cmm::ui::RadialMenu& radial, const char* itemKey) {
    const auto& slices = radial.Slices();
    for (std::size_t i = 0; i < slices.size(); ++i) if (slices[i].item_key == itemKey) return static_cast<int>(i);
    return -1;
}

int IndexOfKind(const cmm::ui::RadialMenu& radial, cmm::ui::RadialSliceKind kind) {
    const auto& slices = radial.Slices();
    for (std::size_t i = 0; i < slices.size(); ++i) if (slices[i].kind == kind) return static_cast<int>(i);
    return -1;
}

const cmm::RegisteredItem* FindRegistered(const char* modId, const char* key) {
    static std::vector<cmm::RegisteredMod> mods;
    mods = cmm::ModRegistry::Instance().GetModsSnapshot();
    for (const auto& mod : mods) if (mod.mod_id == modId)
        for (const auto& tab : mod.tabs) for (const auto& section : tab.sections)
            for (const auto& item : section.items) if (item.key == key) return &item;
    return nullptr;
}

bool SavePng(IWICImagingFactory* wic, IWICBitmap* bitmap, const std::filesystem::path& file) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IWICStream> stream; ComPtr<IWICBitmapEncoder> encoder; ComPtr<IWICBitmapFrameEncode> frame;
    return SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(file.c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
        SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
        SUCCEEDED(frame->WriteSource(bitmap, nullptr)) && SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
}

} // namespace

int TestRadialMenu() {
    using namespace cmm;
    using namespace cmm::ui;
#define RADIAL_CHECK(x) do { if (!(x)) { std::printf("[FAIL] Radial:%d: %s\n", __LINE__, #x); std::fflush(stdout); return 1; } } while (false)
    // 先构造贴图资源单例再构造渲染器单例，单独运行本测试时静态析构顺序与完整运行一致。
    // Construct the asset singleton before the renderer singleton so static destruction order matches a full run when this test runs alone.
    (void)OverlayAssets::Instance();
    (void)OverlayRenderer::Instance();

    // 1. 方向到扇区：正上方为 0、顺时针、死区与扇区边界。
    // 1. Direction to slice: 12 o'clock is 0, clockwise, deadzone and slice boundaries.
    RADIAL_CHECK(RadialMenu::SliceFromVector(0, -100, 4, 10) == 0);
    RADIAL_CHECK(RadialMenu::SliceFromVector(100, 0, 4, 10) == 1);
    RADIAL_CHECK(RadialMenu::SliceFromVector(0, 100, 4, 10) == 2);
    RADIAL_CHECK(RadialMenu::SliceFromVector(-100, 0, 4, 10) == 3);
    RADIAL_CHECK(RadialMenu::SliceFromVector(5, 5, 4, 10) == -1);
    RADIAL_CHECK(RadialMenu::SliceFromVector(100, 0, 0, 10) == -1);
    const auto at = [](float degrees) {
        const float r = degrees * std::numbers::pi_v<float> / 180.0f;
        return RadialMenu::SliceFromVector(100 * std::sin(r), -100 * std::cos(r), 8, 0);
    };
    RADIAL_CHECK(at(22.0f) == 0 && at(23.0f) == 1 && at(-22.0f) == 0 && at(-23.0f) == 7 && at(359.0f) == 0);

    // 2. 控件筛选：只收录可快速操作的类型。
    // 2. Control filtering: only quick-actionable types qualify.
    {
        RegisteredSection section;
        RegisteredItem item;
        const auto ok = [&](CrimsonControlType type) { item.control_type = type; return RadialMenu::IsQuickActionable(section, item); };
        item.options = {"A", "B"};
        RADIAL_CHECK(ok(CRIMSON_CONTROL_TOGGLE) && ok(CRIMSON_CONTROL_BUTTON) && ok(CRIMSON_CONTROL_DROPDOWN) &&
                     ok(CRIMSON_CONTROL_ENUM_BUTTON) && ok(CRIMSON_CONTROL_SLIDER) && ok(CRIMSON_CONTROL_NUMBER));
        RADIAL_CHECK(!ok(CRIMSON_CONTROL_TEXT) && !ok(CRIMSON_CONTROL_MULTILINE_TEXT) && !ok(CRIMSON_CONTROL_COLOR) &&
                     !ok(CRIMSON_CONTROL_KEYBIND) && !ok(CRIMSON_CONTROL_GAMEPAD_BIND) && !ok(CRIMSON_CONTROL_LONG_TEXT) &&
                     !ok(CRIMSON_CONTROL_CUSTOM_ROW) && !ok(CRIMSON_CONTROL_TABLE) && !ok(CRIMSON_CONTROL_REORDER_ITEM) &&
                     !ok(CRIMSON_CONTROL_EMPTY_ROW) && !ok(CRIMSON_CONTROL_FILE_PATH));
        item.options.clear();
        RADIAL_CHECK(!ok(CRIMSON_CONTROL_DROPDOWN) && !ok(CRIMSON_CONTROL_ENUM_BUTTON));
        item.confirm_message = "Really?";
        RADIAL_CHECK(!ok(CRIMSON_CONTROL_BUTTON));
        item.confirm_message.clear();
        item.read_only = true; RADIAL_CHECK(!ok(CRIMSON_CONTROL_TOGGLE)); item.read_only = false;
        item.hidden = true; RADIAL_CHECK(!ok(CRIMSON_CONTROL_TOGGLE)); item.hidden = false;
        section.hidden = true; RADIAL_CHECK(!ok(CRIMSON_CONTROL_TOGGLE)); section.hidden = false;
        item.radial_flags = CRIMSON_RADIAL_HIDE; RADIAL_CHECK(!ok(CRIMSON_CONTROL_TOGGLE));
        item.radial_flags = CRIMSON_RADIAL_PIN; RADIAL_CHECK(ok(CRIMSON_CONTROL_TOGGLE));
    }

    // 3. 注册五个真实命名的模组，经状态机与注册表验证完整流程。
    // 3. Register five realistically named mods and drive the full flow through the state machine and registry.
    auto& registry = ModRegistry::Instance();
    registry.Clear();
    auto& config = HostConfigStore::Instance();
    const bool autoSaveBefore = config.GetSnapshot().auto_save;
    config.UpdateAutoSave(false);
    std::array<RadialMod, 5> mods;
    mods[0].id = "weather_control"; mods[0].name = "Weather Control"; mods[0].version = "2.1.0"; mods[0].author = "Skyward";
    mods[1].id = "horse_stamina"; mods[1].name = "Better Horse Stamina"; mods[1].version = "1.4.2"; mods[1].author = "Pywel Riders";
    mods[2].id = "photo_mode_plus"; mods[2].name = "Photo Mode Plus"; mods[2].version = "0.9.5"; mods[2].author = "Lensmith";
    mods[3].id = "loot_magnet"; mods[3].name = "Loot Magnet"; mods[3].version = "3.0.0"; mods[3].author = "Kliff";
    mods[4].id = "day_night_speed"; mods[4].name = "Day & Night Cycle Speed Adjuster"; mods[4].version = "1.0.1"; mods[4].author = "Hernand";
    auto& w = mods[0];
    w.items = {
        crimson::Toggle("lock_weather", "Lock Weather", false, "Keep the current weather until unlocked."),
        crimson::Dropdown("preset", "Weather Preset", 0, kWeatherPresets),
        crimson::IntSlider("wind", "Wind Strength", 50, 0, 100, 5, "%d%%"),
        crimson::Button("refresh", "Refresh Sky", "Apply"),
        crimson::EnumButton("season", "Season", 1, kSeasons, "Set"),
        crimson::Number("fog_density", "Fog Density", 0.5f, 0.0f, 1.0f, 0.1f, false, "%.1f"),
        crimson::Button("reset_all", "Reset Everything", "Reset"),
        crimson::Text("label", "Custom Label", "sky"),
        crimson::Toggle("lightning", "Lightning", true),
        crimson::Toggle("rainbows", "Rainbows", true),
        crimson::Toggle("auroras", "Auroras", false),
        crimson::Dropdown("cloud_quality", "Cloud Quality", 2, kQuality),
        crimson::Toggle("sandstorms", "Sandstorms", false),
        crimson::Toggle("snow", "Snow Cover", false),
    };
    w.items[6].constraints.confirm_message = "Reset all weather settings?";
    mods[1].items = {crimson::Toggle("infinite", "Infinite Stamina", false), crimson::Slider("regen", "Regen Rate", 1.0f, 0.5f, 3.0f, 0.25f, "%.2fx")};
    mods[2].items = {crimson::Toggle("hide_hud", "Hide HUD", true), crimson::IntSlider("fov", "Field of View", 60, 30, 110, 5)};
    mods[3].items = {crimson::IntSlider("radius", "Pickup Radius", 8, 1, 30, 1, "%d m")};
    mods[4].items = {crimson::Slider("speed", "Time Scale", 1.0f, 0.1f, 10.0f, 0.1f, "%.1fx")};
    for (auto& mod : mods) {
        mod.Init();
        auto reg = MakeRegistration(mod);
        RADIAL_CHECK(TestApi().register_mod(&reg));
    }
    const auto vp = ComputeViewportMetrics(1920, 1080);
    // 与叠加层相同使用当前界面语言，使模组推送的内容不被按语言重新加载。
    // Use the active UI language like the overlay does, so content pushed by the mod is not reloaded per language.
    I18nManager::Instance().SetManualLanguageOverride("eng");
    const std::string lang = I18nManager::Instance().GetActiveLanguage();
    ULONGLONG now = 1000000;
    RadialMenu radial;
    RadialInput idle;
    idle.triggerHeld = true;
    radial.Open(true, now);
    RADIAL_CHECK(radial.IsOpen() && radial.IsVisible() && radial.HoldActive());
    RADIAL_CHECK(radial.Update(idle, lang, vp, now));
    RADIAL_CHECK(radial.Level() == 1 && radial.Slices().size() == 5 && radial.PageCount() == 1);
    RADIAL_CHECK(radial.Slices()[0].title == "Weather Control" && radial.Slices()[0].value == "v2.1.0");
    // 鼠标角度选择与死区取消。
    // Mouse angle selection and deadzone clearing.
    RadialInput move = idle;
    move.mouse.valid = move.mouse.moved = true;
    const auto p2 = SlicePoint(2);
    move.mouse.x = p2.x; move.mouse.y = p2.y;
    radial.Update(move, lang, vp, ++now);
    RADIAL_CHECK(radial.Hovered() == 2);
    move.mouse.x = 970; move.mouse.y = 545;
    radial.Update(move, lang, vp, ++now);
    RADIAL_CHECK(radial.Hovered() == -1);
    // 8 格环上未占用的格（5 个模组时为第 5-7 格）不可选中。
    // Unused slots of the 8-slot ring (slots 5-7 with five mods) cannot be hovered.
    move.mouse.x = SlicePoint(2).x; move.mouse.y = SlicePoint(2).y;
    radial.Update(move, lang, vp, ++now);
    move.mouse.x = SlicePoint(6).x; move.mouse.y = SlicePoint(6).y;
    radial.Update(move, lang, vp, ++now);
    RADIAL_CHECK(radial.Hovered() == -1);
    // 手柄摇杆：超出死区选择，回中保持。
    // Gamepad stick: selects beyond the deadzone and keeps the selection when centered.
    RadialInput stick = idle;
    stick.gamepad = true;
    stick.stickX = 0.0f; stick.stickY = -0.9f;
    radial.Update(stick, lang, vp, ++now);
    const int down = RadialMenu::SliceFromVector(0, 1, RadialMenu::kRingSlots, 0);
    RADIAL_CHECK(radial.Hovered() == down);
    stick.stickY = -0.2f;
    radial.Update(stick, lang, vp, ++now);
    RADIAL_CHECK(radial.Hovered() == down);
    // 被弹窗阻塞时不响应。
    // A blocking dialog freezes input.
    RadialInput blocked = move;
    blocked.blocked = true;
    blocked.mouse.x = SlicePoint(0).x; blocked.mouse.y = SlicePoint(0).y;
    radial.Update(blocked, lang, vp, ++now);
    RADIAL_CHECK(radial.Hovered() == down);
    // 在 Weather Control 上松开触发键：进入第二层并保持打开。
    // Releasing the trigger on Weather Control opens level 2, which stays open.
    move.mouse.x = SlicePoint(0).x; move.mouse.y = SlicePoint(0).y;
    radial.Update(move, lang, vp, ++now);
    RADIAL_CHECK(radial.Hovered() == 0);
    RadialInput released;
    radial.Update(released, lang, vp, ++now);
    RADIAL_CHECK(radial.IsOpen() && radial.Level() == 2 && radial.ActiveModId() == "weather_control" && !radial.HoldActive());
    radial.Update(released, lang, vp, ++now);
    RADIAL_CHECK(radial.IsOpen() && radial.Level() == 2);
    // 第二层：12 个可快速调整的条目（跳过需确认的按钮与文本），8 格环每页 6 个 + 更多 + 返回。
    // Level 2: 12 quick items (the confirm button and text are skipped), on the 8-slot ring 6 per page plus More and Back.
    RADIAL_CHECK(radial.PageCount() == 2 && radial.Slices().size() == RadialMenu::kRingSlots);
    RADIAL_CHECK(IndexOf(radial, "reset_all") < 0 && IndexOf(radial, "label") < 0);
    RADIAL_CHECK(IndexOfKind(radial, RadialSliceKind::More) == 6 && IndexOfKind(radial, RadialSliceKind::Back) == 7);
    // 开关：点击翻转，经 on_setting_changed 通知，未开启自动保存时只标记未保存并出现保存扇区。
    // Toggle: a click flips it through on_setting_changed; without auto-save it is only marked unsaved and a Save slice appears.
    const auto clickAt = [&](int index, bool right = false) {
        RadialInput click;
        click.mouse.valid = true;
        const auto p = SlicePoint(static_cast<std::size_t>(index));
        click.mouse.x = p.x; click.mouse.y = p.y;
        (right ? click.mouse.rightClicked : click.mouse.leftClicked) = true;
        radial.Update(click, lang, vp, ++now);
    };
    int index = IndexOf(radial, "lock_weather");
    RADIAL_CHECK(index >= 0);
    clickAt(index);
    RADIAL_CHECK(FindRegistered("weather_control", "lock_weather")->current_value.bool_val);
    RADIAL_CHECK(w.lastChanged == "lock_weather" && w.values[0].bool_val && w.saves == 0);
    RADIAL_CHECK(registry.HasUnsavedChanges(0));
    RADIAL_CHECK(IndexOfKind(radial, RadialSliceKind::Save) >= 0 && radial.Slices().size() == RadialMenu::kRingSlots);
    clickAt(IndexOfKind(radial, RadialSliceKind::Save));
    RADIAL_CHECK(w.saves == 1 && !registry.HasUnsavedChanges(0) && IndexOfKind(radial, RadialSliceKind::Save) < 0);
    // 自动保存：下拉点击切换到下一项并立即保存；右键切换回上一项。
    // Auto-save: a dropdown click cycles to the next option and saves at once; right-click cycles back.
    config.UpdateAutoSave(true);
    index = IndexOf(radial, "preset");
    clickAt(index);
    RADIAL_CHECK(FindRegistered("weather_control", "preset")->current_value.int_val == 1 && w.saves == 2);
    RADIAL_CHECK(radial.Slices()[static_cast<std::size_t>(IndexOf(radial, "preset"))].value == "Rain");
    clickAt(IndexOf(radial, "preset"), true);
    RADIAL_CHECK(FindRegistered("weather_control", "preset")->current_value.int_val == 0 && w.saves == 3);
    // 滑块：滚轮、肩键与左右键按条目步长调整，并在边界处钳制。
    // Slider: wheel, bumpers and left/right step by the item's step and clamp at the bounds.
    index = IndexOf(radial, "wind");
    RadialTestAccess::Hover(radial, index);
    RadialInput wheel;
    wheel.mouse.wheelDelta = 1.0f;
    radial.Update(wheel, lang, vp, ++now);
    RADIAL_CHECK(FindRegistered("weather_control", "wind")->current_value.int_val == 55);
    RadialInput bumper;
    bumper.gamepad = true;
    bumper.actions = {OverlayAction::PrevTab, OverlayAction::PrevTab};
    radial.Update(bumper, lang, vp, ++now);
    RADIAL_CHECK(FindRegistered("weather_control", "wind")->current_value.int_val == 45);
    RadialInput keys;
    keys.actions = std::vector<OverlayAction>(20, OverlayAction::NavRight);
    radial.Update(keys, lang, vp, ++now);
    RADIAL_CHECK(FindRegistered("weather_control", "wind")->current_value.int_val == 100);
    RADIAL_CHECK(radial.Slices()[static_cast<std::size_t>(IndexOf(radial, "wind"))].value == "100%" &&
                 radial.Slices()[static_cast<std::size_t>(IndexOf(radial, "wind"))].gauge == 1.0f);
    // 手柄方向键生成的导航动作被忽略（方向来自摇杆）。
    // Navigation actions from the gamepad are ignored (direction comes from the stick).
    RadialInput padNav;
    padNav.gamepad = true;
    padNav.actions = {OverlayAction::NavLeft};
    radial.Update(padNav, lang, vp, ++now);
    RADIAL_CHECK(FindRegistered("weather_control", "wind")->current_value.int_val == 100);
    // 枚举按钮切换到下一项而不触发按钮；普通按钮经 InteractWithItem 触发回调。
    // The enum button cycles to the next option without firing; the plain button fires through InteractWithItem.
    clickAt(IndexOf(radial, "season"));
    RADIAL_CHECK(FindRegistered("weather_control", "season")->current_value.int_val == 2 && w.buttons == 0);
    RadialTestAccess::Hover(radial, IndexOf(radial, "refresh"));
    RadialInput apply;
    apply.gamepad = true;
    apply.actions = {OverlayAction::SaveSettings};
    radial.Update(apply, lang, vp, ++now);
    RADIAL_CHECK(w.buttons == 1 && w.lastChanged == "refresh");
    config.UpdateAutoSave(false);
    // 分页：未悬停可步进扇区时肩键翻页，“更多”扇区循环翻页。
    // Paging: bumpers page when no stepping slice is hovered, and the More slice wraps around.
    RadialTestAccess::Hover(radial, -1);
    RadialInput next;
    next.actions = {OverlayAction::NextTab};
    radial.Update(next, lang, vp, ++now);
    RADIAL_CHECK(radial.Page() == 1 && IndexOf(radial, "sandstorms") >= 0 && IndexOf(radial, "lock_weather") < 0);
    RADIAL_CHECK(IndexOf(radial, "lightning") >= 0);
    const RadialSlice stale = radial.Slices()[static_cast<std::size_t>(IndexOf(radial, "lightning"))];
    clickAt(IndexOfKind(radial, RadialSliceKind::More));
    RADIAL_CHECK(radial.Page() == 0 && IndexOf(radial, "lock_weather") >= 0);
    // 身份校验：条目在轮盘打开期间消失或变为只读时拒绝应用。
    // Identity check: applying is refused when the item disappears or becomes read-only while the ring is open.
    const int changesBefore = w.changes;
    auto readOnly = w.items[8];
    readOnly.read_only = 1;
    readOnly.current_value = w.values[8].ToC();
    RADIAL_CHECK(TestApi().update_item("weather_control", "main", "lightning", &readOnly));
    RADIAL_CHECK(!RadialTestAccess::Apply(radial, stale, 0) && w.changes == changesBefore);
    std::vector<CrimsonModSettingItem> fewer(w.items.begin(), w.items.begin() + 8);
    for (std::size_t i = 0; i < fewer.size(); ++i) fewer[i].current_value = w.values[i].ToC();
    CrimsonModSection fewerSection{"main", "Main", fewer.data(), static_cast<uint32_t>(fewer.size())};
    CrimsonModTabContent fewerContent{&fewerSection, 1};
    RADIAL_CHECK(TestApi().update_tab_content("weather_control", "main", &fewerContent));
    RADIAL_CHECK(!RadialTestAccess::Apply(radial, stale, 0) && w.changes == changesBefore);
    radial.Update(released, lang, vp, ++now);
    RADIAL_CHECK(IndexOf(radial, "lightning") < 0 && radial.PageCount() == 1);
    // 分页边界：7 个设置加返回占满 8 格为一页，8 个设置分两页。
    // Paging boundary: 7 settings plus Back fill the 8 slots on one page, 8 settings need two.
    for (const std::size_t count : {9u, 10u}) {
        std::vector<CrimsonModSettingItem> subset(w.items.begin(), w.items.begin() + count);
        for (std::size_t i = 0; i < subset.size(); ++i) subset[i].current_value = w.values[i].ToC();
        CrimsonModSection subsetSection{"main", "Main", subset.data(), static_cast<uint32_t>(subset.size())};
        CrimsonModTabContent subsetContent{&subsetSection, 1};
        RADIAL_CHECK(TestApi().update_tab_content("weather_control", "main", &subsetContent));
        radial.Update(released, lang, vp, ++now);
        RADIAL_CHECK(radial.PageCount() == (count == 9u ? 1u : 2u) && radial.Slices().size() == RadialMenu::kRingSlots);
    }
    // 扩展导出：HIDE 从轮盘移除、PIN 置顶，非法标志被拒绝。
    // Extension export: HIDE removes from the radial, PIN moves to the front, invalid flags are rejected.
    RADIAL_CHECK(CrimsonModMenu_SetItemRadial("weather_control", "main", "fog_density", CRIMSON_RADIAL_PIN) == 1);
    RADIAL_CHECK(CrimsonModMenu_SetItemRadial("weather_control", "main", "wind", CRIMSON_RADIAL_HIDE) == 1);
    RADIAL_CHECK(CrimsonModMenu_SetItemRadial("weather_control", "main", "wind", 4u) == 0);
    RADIAL_CHECK(CrimsonModMenu_SetItemRadial("missing_mod", "main", "wind", 0u) == 0);
    RADIAL_CHECK(CrimsonModMenu_SetItemRadial(nullptr, "main", "wind", 0u) == 0);
    radial.Update(released, lang, vp, ++now);
    RADIAL_CHECK(IndexOf(radial, "fog_density") == 0 && IndexOf(radial, "wind") < 0);
    // 标志在内容刷新后保留。
    // Flags survive a content refresh.
    RADIAL_CHECK(registry.RefreshTab("weather_control", "main"));
    radial.Update(released, lang, vp, ++now);
    RADIAL_CHECK(IndexOf(radial, "fog_density") == 0 && IndexOf(radial, "wind") < 0 && IndexOf(radial, "lightning") >= 0);
    RADIAL_CHECK(CrimsonModMenu_SetItemRadial("weather_control", "main", "wind", 0u) == 1);
    radial.Update(released, lang, vp, ++now);
    RADIAL_CHECK(IndexOf(radial, "wind") >= 0);
    // 返回：手柄 B 在第二层返回第一层并定位到原模组；右键空白处同样返回。
    // Back: gamepad B returns from level 2 to level 1 on the same mod; right-click on empty space also goes back.
    RadialInput padBack;
    padBack.gamepad = true;
    padBack.actions = {OverlayAction::BackOrClose};
    radial.Update(padBack, lang, vp, ++now);
    RADIAL_CHECK(radial.IsOpen() && radial.Level() == 1 && radial.Hovered() == 0);
    clickAt(1);
    RADIAL_CHECK(radial.Level() == 2 && radial.ActiveModId() == "horse_stamina" && radial.Slices().size() == 3);
    RadialInput rightEmpty;
    rightEmpty.mouse.valid = true; rightEmpty.mouse.x = 960; rightEmpty.mouse.y = 540; rightEmpty.mouse.rightClicked = true;
    radial.Update(rightEmpty, lang, vp, ++now);
    RADIAL_CHECK(radial.Level() == 1);
    // 返回扇区。
    // The Back slice.
    clickAt(1);
    clickAt(IndexOfKind(radial, RadialSliceKind::Back));
    RADIAL_CHECK(radial.Level() == 1 && radial.IsOpen());
    // 菜单开关键请求打开完整菜单并关闭轮盘。
    // The menu toggle requests the full menu and closes the radial.
    RadialInput toggle;
    toggle.actions = {OverlayAction::ToggleOpen};
    radial.Update(toggle, lang, vp, ++now);
    RADIAL_CHECK(!radial.IsOpen() && radial.IsVisible() && radial.ConsumeMenuRequest() && !radial.ConsumeMenuRequest());
    RADIAL_CHECK(radial.Update(released, lang, vp, now + 10));
    RADIAL_CHECK(!radial.Update(released, lang, vp, now + RadialMenu::kFadeOutMs + 1) && !radial.IsVisible());
    // Esc（键盘）在第二层直接关闭；再次按下触发键关闭；第一层未选中时松开触发键关闭。
    // Esc (keyboard) closes from level 2; pressing the trigger again closes; releasing with nothing hovered on level 1 closes.
    now += 1000;
    radial.Open(false, now);
    radial.Update(released, lang, vp, ++now);
    clickAt(0);
    RADIAL_CHECK(radial.Level() == 2);
    RadialInput esc;
    esc.actions = {OverlayAction::BackOrClose};
    radial.Update(esc, lang, vp, ++now);
    RADIAL_CHECK(!radial.IsOpen());
    now += 1000;
    radial.Update(released, lang, vp, now);
    radial.Open(true, now);
    RadialInput again = idle;
    again.actions = {OverlayAction::RadialTrigger};
    radial.Update(again, lang, vp, ++now);
    RADIAL_CHECK(!radial.IsOpen());
    now += 1000;
    radial.Update(released, lang, vp, now);
    radial.Open(true, now);
    radial.Update(idle, lang, vp, ++now);
    radial.Update(released, lang, vp, ++now);
    RADIAL_CHECK(!radial.IsOpen());
    now += 1000;
    radial.Update(released, lang, vp, now);

    // 4. 宿主只有在存在快速设置时出现，并与完整菜单一样置顶。
    // 4. The host appears only when it has quick settings, pinned first like in the full menu.
    {
        static RadialMod host;
        host.id = "CDModMenu"; host.name = "Crimson Mod Menu"; host.version = "1.0.0"; host.author = "dofo7777";
        host.items = {crimson::LongText("about", "About", "Text only")};
        host.Init();
        auto reg = MakeRegistration(host);
        RADIAL_CHECK(TestApi().register_mod(&reg));
        radial.Open(false, now);
        radial.Update(released, lang, vp, ++now);
        RADIAL_CHECK(radial.Slices().size() == 5 && radial.Slices()[0].mod_id == "weather_control");
        radial.Reset();
        RADIAL_CHECK(TestApi().unregister_mod("CDModMenu"));
        host.items = {crimson::Toggle("General.AutoSave", "Auto-Save on Change", false)};
        host.Init();
        reg = MakeRegistration(host);
        RADIAL_CHECK(TestApi().register_mod(&reg));
        radial.Open(false, now);
        radial.Update(released, lang, vp, ++now);
        RADIAL_CHECK(radial.Slices().size() == 6 && radial.Slices()[0].mod_id == "CDModMenu");
        radial.Reset();
        RADIAL_CHECK(TestApi().unregister_mod("CDModMenu"));
    }

    // 5. 触发键与前台规则、手柄组合与摇杆、与菜单开关的冲突处理。
    // 5. Trigger and foreground rules, pad combo and stick, and conflicts with the menu toggle.
    auto& input = OverlayInput::Instance();
    input.SetToggleBindings("F5", "Back,LeftShoulder");
    input.SetRadialBindings("F6", "LeftShoulder,RightShoulder");
    input.SetMenuOpen(false);
    input.SetRadialActive(false);
    input.Reset();
    input.ConsumePendingActions();
    const auto pendingRadial = [&] {
        const auto actions = input.ConsumePendingActions();
        return static_cast<int>(std::count(actions.begin(), actions.end(), OverlayAction::RadialTrigger));
    };
    input.ProcessRadialKeyState(true, false);
    RADIAL_CHECK(pendingRadial() == 0 && !input.IsRadialTriggerHeld());
    input.ProcessRadialKeyState(true, true);
    RADIAL_CHECK(pendingRadial() == 1 && input.IsRadialTriggerHeld());
    input.ProcessRadialKeyState(true, true);
    RADIAL_CHECK(pendingRadial() == 0 && input.IsRadialTriggerHeld());
    input.ProcessRadialKeyState(false, true);
    RADIAL_CHECK(!input.IsRadialTriggerHeld());
    // 完整菜单打开时不触发；轮盘自身打开时再次按下可产生关闭用的触发。
    // No trigger while the full menu is open; while the radial itself is open another press emits the closing trigger.
    input.SetMenuOpen(true);
    input.ProcessRadialKeyState(true, true);
    RADIAL_CHECK(pendingRadial() == 0);
    input.ProcessRadialKeyState(false, true);
    input.SetRadialActive(true);
    input.ProcessRadialKeyState(true, true);
    RADIAL_CHECK(pendingRadial() == 1);
    input.ProcessRadialKeyState(false, true);
    input.SetRadialActive(false);
    input.SetMenuOpen(false);
    input.StartKeybindCapture();
    input.ProcessRadialKeyState(true, true);
    RADIAL_CHECK(pendingRadial() == 0);
    input.CancelKeybindCapture();
    input.ProcessRadialKeyState(false, true);
    RADIAL_CHECK(input.MatchesRadialKey(VK_F6) && !input.MatchesRadialKey(VK_F5) && !input.MatchesToggleKey(VK_F6));
    input.SetRadialBindings("F5", "Back,LeftShoulder");
    RADIAL_CHECK(!input.MatchesRadialKey(VK_F5) && input.MatchesToggleKey(VK_F5));
    input.SetRadialBindings("", "");
    RADIAL_CHECK(!input.MatchesRadialKey(VK_F6) && input.GetRadialPadMask() == 0);
    input.SetRadialBindings("F6", "LeftShoulder,RightShoulder");
    if (!input.GetAttachedWindow()) {
        XINPUT_GAMEPAD pad{};
        pad.wButtons = XINPUT_GAMEPAD_LEFT_SHOULDER;
        input.SetVirtualGamepadState(pad);
        RADIAL_CHECK(pendingRadial() == 0 && !input.IsRadialTriggerHeld());
        pad.wButtons = XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_RIGHT_SHOULDER;
        pad.sThumbRX = 32767;
        input.SetVirtualGamepadState(pad);
        RADIAL_CHECK(pendingRadial() == 1 && input.IsRadialTriggerHeld() && input.GetActiveDevice() == InputDevice::Gamepad);
        RADIAL_CHECK(input.GetRadialStick().x > 0.99f && std::fabs(input.GetRadialStick().y) < 0.01f);
        pad.wButtons = XINPUT_GAMEPAD_RIGHT_SHOULDER;
        pad.sThumbRX = 0; pad.sThumbLY = -32767;
        input.SetVirtualGamepadState(pad);
        RADIAL_CHECK(!input.IsRadialTriggerHeld() && input.GetRadialStick().y < -0.99f);
        // 菜单开关组合（LB + View）不会产生轮盘触发。
        // The menu toggle combo (LB + View) never emits the radial trigger.
        pad = {};
        input.SetVirtualGamepadState(pad);
        pad.wButtons = XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_BACK;
        input.SetVirtualGamepadState(pad);
        const auto toggleActions = input.ConsumePendingActions();
        RADIAL_CHECK(std::count(toggleActions.begin(), toggleActions.end(), OverlayAction::ToggleOpen) == 1 &&
                     std::count(toggleActions.begin(), toggleActions.end(), OverlayAction::RadialTrigger) == 0);
        pad = {};
        input.SetVirtualGamepadState(pad);
        input.ConsumePendingActions();
    }

    // 6. 输入隔离：轮盘打开即捕获，淡出期间保持，结束后交还。
    // 6. Input isolation: captured while open, kept through the fade-out, handed back afterwards.
    {
        auto& overlay = Overlay::Instance();
        auto& live = OverlayRenderer::Instance().Controller().Radial();
        RADIAL_CHECK(!input.IsMenuOpen() && !overlay.IsRadialVisible());
        overlay.OpenRadial();
        RADIAL_CHECK(input.IsMenuOpen() && input.IsRadialActive() && overlay.IsRadialVisible() && overlay.BlocksModHotkeys());
        overlay.PrepareDialogs();
        RADIAL_CHECK(input.IsMenuOpen());
        const ULONGLONG t = GetTickCount64();
        live.Close(t);
        overlay.PrepareDialogs();
        RADIAL_CHECK(input.IsMenuOpen() && overlay.IsRadialVisible());
        RADIAL_CHECK(!live.Update(released, lang, vp, t + RadialMenu::kFadeOutMs + 1));
        overlay.FinishRadialClose();
        RADIAL_CHECK(!input.IsMenuOpen() && !input.IsRadialActive() && !overlay.IsRadialVisible());
        overlay.PrepareDialogs();
        RADIAL_CHECK(!input.IsMenuOpen());
        input.Reset();
        input.ConsumePendingActions();
    }

    // 7. 离屏渲染预览（CMM_DUMP_RADIAL=<目录> 时写出 radial-l1.png 与 radial-l2.png）。
    // 7. Offscreen preview rendering (writes radial-l1.png and radial-l2.png when CMM_DUMP_RADIAL=<directory>).
    {
        using Microsoft::WRL::ComPtr;
        RADIAL_CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
        struct ComScope { ~ComScope() { CoUninitialize(); } } comScope;
        ComPtr<IWICImagingFactory> wic;
        ComPtr<IWICBitmap> bitmap;
        ComPtr<ID2D1Factory> factory;
        ComPtr<ID2D1RenderTarget> target;
        ComPtr<IDWriteFactory> dwrite;
        RADIAL_CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))));
        RADIAL_CHECK(SUCCEEDED(wic->CreateBitmap(1920, 1080, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)));
        RADIAL_CHECK(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())));
        const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        RADIAL_CHECK(SUCCEEDED(factory->CreateWicBitmapRenderTarget(bitmap.Get(), props, &target)));
        RADIAL_CHECK(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))));
        const char* dump = std::getenv("CMM_DUMP_RADIAL");
        if (dump) {
            const char* root = std::getenv("CMM_BENCH_GAME_ROOT");
            FontLoader::Instance().Initialize(nullptr, dwrite.Get(),
                std::filesystem::path(root ? root : "C:/Program Files (x86)/Steam/steamapps/common/Crimson Desert"));
        }
        UiController controller;
        RADIAL_CHECK(controller.Initialize(target.Get(), dwrite.Get(), GetModuleHandleW(nullptr)));
        auto& preview = controller.Radial();
        const auto draw = [&](const char* name) -> bool {
            target->BeginDraw();
            // 模拟游戏画面的暗色渐变背景，便于检查半透明扇区。
            // A dark gradient backdrop standing in for the game, so translucent slices can be inspected.
            target->Clear(D2D1::ColorF(0.30f, 0.27f, 0.22f, 1.0f));
            ComPtr<ID2D1SolidColorBrush> brush;
            target->CreateSolidColorBrush(D2D1::ColorF(0.12f, 0.16f, 0.20f, 1.0f), &brush);
            for (int band = 0; band < 12; ++band) {
                brush->SetColor(D2D1::ColorF(0.10f + band * 0.02f, 0.13f + band * 0.015f, 0.16f + band * 0.01f, 1.0f));
                target->FillRectangle(D2D1::RectF(0, band * 45.0f, 1920, band * 45.0f + 46.0f), brush.Get());
            }
            const bool ok = controller.RenderRadial(target.Get(), 1920, 1080, lang);
            const bool drawn = SUCCEEDED(target->EndDraw());
            if (!ok || !drawn) return false;
            if (!dump) return true;
            std::filesystem::create_directories(dump);
            return SavePng(wic.Get(), bitmap.Get(), std::filesystem::path(dump) / name);
        };
        input.Reset();
        input.ConsumePendingActions();
        preview.Open(false, GetTickCount64());
        RadialInput none;
        preview.Update(none, lang, vp, GetTickCount64());
        RadialTestAccess::Hover(preview, 1);
        RadialTestAccess::Settle(preview, GetTickCount64());
        RADIAL_CHECK(draw("radial-l1.png"));
        RADIAL_CHECK(preview.IsOpen() && preview.Level() == 1 && preview.Slices().size() == 5);
        // 第二层：恢复完整内容，混合开关、下拉、滑块、按钮并分页。
        // Level 2: restore the full content mixing toggle, dropdown, slider and button with pages.
        for (std::size_t i = 0; i < w.items.size(); ++i) w.items[i].current_value = w.values[i].ToC();
        CrimsonModSection fullSection{"main", "Main", w.items.data(), static_cast<uint32_t>(w.items.size())};
        CrimsonModTabContent fullContent{&fullSection, 1};
        RADIAL_CHECK(TestApi().update_tab_content("weather_control", "main", &fullContent));
        RADIAL_CHECK(CrimsonModMenu_SetItemRadial("weather_control", "main", "fog_density", 0u) == 1);
        RadialTestAccess::Hover(preview, 0);
        RadialInput select;
        select.actions = {OverlayAction::Activate};
        preview.Update(select, lang, vp, GetTickCount64());
        RADIAL_CHECK(preview.Level() == 2 && preview.PageCount() == 2);
        RadialTestAccess::Hover(preview, IndexOf(preview, "wind"));
        // 摇杆斜指右下但仍在第 2 格内，预览同时绘制旋转后的指针线。
        // The stick points right and slightly down, still inside slot 2, so the preview also draws the rotated cursor line.
        const bool virtualPad = !input.GetAttachedWindow();
        if (virtualPad) {
            XINPUT_GAMEPAD pad{};
            pad.sThumbLX = 32767;
            pad.sThumbLY = -9000;
            input.SetVirtualGamepadState(pad);
        }
        RadialTestAccess::Settle(preview, GetTickCount64());
        RADIAL_CHECK(draw("radial-l2.png"));
        RADIAL_CHECK(preview.Hovered() == IndexOf(preview, "wind"));
        if (virtualPad) {
            input.SetVirtualGamepadState(XINPUT_GAMEPAD{});
            input.ConsumePendingActions();
        }
        preview.Reset();
        controller.Release();
        if (dump) FontLoader::Instance().Shutdown();
    }

    input.Reset();
    input.ConsumePendingActions();
    config.UpdateAutoSave(autoSaveBefore);
    I18nManager::Instance().SetManualLanguageOverride("Auto");
    registry.Clear();
    OverlayAssets::Instance().ReleaseResources();
    std::printf("[PASS] TestRadialMenu\n");
    return 0;
#undef RADIAL_CHECK
}
