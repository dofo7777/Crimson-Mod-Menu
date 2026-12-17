// 轮盘快捷菜单：方向选择、分页与返回状态机、控件筛选、经注册表应用修改、触发键与输入隔离，以及离屏渲染预览。
// Radial quick menu: direction selection, paging/back state machine, control filtering, registry-driven changes, trigger and input isolation, and offscreen preview rendering.
#include "test_surface.h"
#include "crimson_mod_menu.hpp"
#include "test_api_access.h"
#include "test_keyboard_state.h"
#include "mod_discovery/cmm_registry.h"
#include "overlay/ui/cmm_radial_menu.h"
#include "overlay/ui/cmm_ui_controller.h"
#include "overlay/ui/cmm_ui_widgets.h"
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
    static void Settle(RadialMenu& r, ULONGLONG now) { r.m_openTick = now - 1000; r.m_hoverTick = now - 1000; r.UpdateTooltip(now - 1000); }
    static bool Apply(RadialMenu& r, const RadialSlice& slice, int direction) { return r.ApplyItem(slice, direction); }
    static void Hover(RadialMenu& r, int index) { r.m_hovered = index; }
    static void Rewind(RadialMenu& r, ULONGLONG now, ULONGLONG elapsed) { r.m_openTick = now - elapsed; r.m_hoverTick = now - 1000; }
    static float AlphaAt(RadialMenu& r, ULONGLONG now) { return r.Alpha(now); }
    static float DimAt(RadialMenu& r, ULONGLONG now) { return r.DimAlpha(now); }
    static float BoxScale(RadialMenu& r, ULONGLONG now) { return r.BoxScale(now); }
    static float TooltipAt(RadialMenu& r, ULONGLONG now) { r.UpdateTooltip(now); return r.TooltipOpacity(now); }
    static void Guides(RadialMenu& r, const UiTheme& theme, const ViewportMetrics& vp, const std::string& lang) {
        r.LayoutGuides(theme, vp, lang);
    }
    static const std::vector<KeyguideButton>& GetGuides(const RadialMenu& r) { return r.m_guides; }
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
cmm::gfx::Point SlicePoint(std::size_t index, float radius = 220.0f) {
    const float angle = 2.0f * std::numbers::pi_v<float> * static_cast<float>(index) /
                        static_cast<float>(cmm::ui::RadialMenu::kRingSlots);
    return {960.0f + radius * std::sin(angle), 540.0f - radius * std::cos(angle)};
}

int IndexOf(const cmm::ui::RadialMenu& radial, const char* itemKey) {
    const auto& slices = radial.Slices();
    for (std::size_t i = 0; i < slices.size(); ++i) if (slices[i].item_key == itemKey) return static_cast<int>(i);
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
    // [GameHTML] quickslotitem.thtml:112-124：径向指针线、中心点和尖端均来自真实组件层级。
    // [GameHTML] quickslotitem.thtml:112-124: the radial line, center and tip come from the native component hierarchy.
    RADIAL_CHECK(std::fabs(RadialMenu::kRadialCursorTipAnchor - .97f) < .001f);
    const auto cursor = RadialMenu::CursorLayout(100.0f);
    // [GameCSS] itemquickslotview2.css:474：线从中心原点起，高 9px，长度由组件 100px 上限控制。
    // [GameCSS] itemquickslotview2.css:474: the line starts at the center origin, is 9px tall and ends at the component's 100px limit.
    RADIAL_CHECK(cursor.line.left == 0.0f && cursor.line.right == 100.0f);
    RADIAL_CHECK(cursor.line.top == -4.5f && cursor.line.bottom == 4.5f);
    // [GameCSS] itemquickslotview2.css:475：12px 中心点居中在 wrap 原点。
    // [GameCSS] itemquickslotview2.css:475: the 12px center is centered on the wrap origin.
    RADIAL_CHECK(cursor.point.left == -6.0f && cursor.point.right == 6.0f &&
                 cursor.point.top == -6.0f && cursor.point.bottom == 6.0f);
    // [GameCSS] itemquickslotview2.css:476：25px 尖端节点中心与 left:97% 和 top:50% 对齐。
    // [GameCSS] itemquickslotview2.css:476: the 25px tip node is centered on left:97% and top:50%.
    RADIAL_CHECK(std::fabs((cursor.tip.left + cursor.tip.right) * .5f - 97.0f) < .001f);
    RADIAL_CHECK(std::fabs((cursor.tip.top + cursor.tip.bottom) * .5f) < .001f);
    RADIAL_CHECK(cursor.tip.right - cursor.tip.left == 25.0f &&
                 cursor.tip.bottom - cursor.tip.top == 25.0f);
    const auto hiddenCursor = RadialMenu::CursorLayout(0.0f);
    RADIAL_CHECK(hiddenCursor.tip.right == hiddenCursor.tip.left);
    std::vector<cmm::ui::KeyguideButton> responsiveGuides(4);
    responsiveGuides[0].action = cmm::OverlayAction::PrevTab;
    responsiveGuides[1].action = cmm::OverlayAction::NextTab;
    responsiveGuides[2].action = cmm::OverlayAction::Activate;
    responsiveGuides[3].action = cmm::OverlayAction::BackOrClose;
    ViewportMetrics wide;
    wide.viewW = 2100.0f; wide.viewH = 1080.0f;
    RadialMenu::LayoutRadialKeyguides(responsiveGuides, wide, 1050.0f, 540.0f, false);
    RADIAL_CHECK(responsiveGuides[2].bounds.left < responsiveGuides[3].bounds.left);
    RADIAL_CHECK(responsiveGuides[3].bounds.right < 2100.0f);
    // [GameCSS] templatecommon.css:1875 与 tabbar.css:40-41：40×40px 按键命中区完整包围 32×32px 可见图标。
    // [GameCSS] templatecommon.css:1875 and tabbar.css:40-41: each 40x40px button contains its complete 32x32px visible icon.
    const auto containsTabIcon = [](const cmm::gfx::Rect& hit, float iconCenterX) {
        return hit.left <= iconCenterX - 16.0f && hit.right >= iconCenterX + 16.0f &&
               hit.top <= 269.0f && hit.bottom >= 301.0f;
    };
    RADIAL_CHECK(containsTabIcon(responsiveGuides[0].bounds, 1029.0f));
    RADIAL_CHECK(containsTabIcon(responsiveGuides[1].bounds, 1071.0f));
    RADIAL_CHECK(responsiveGuides[0].bounds.right - responsiveGuides[0].bounds.left == 40.0f);
    RADIAL_CHECK(responsiveGuides[1].bounds.right - responsiveGuides[1].bounds.left == 40.0f);
    RADIAL_CHECK(responsiveGuides[0].bounds.bottom - responsiveGuides[0].bounds.top == 40.0f);
    RADIAL_CHECK(responsiveGuides[1].bounds.bottom - responsiveGuides[1].bounds.top == 40.0f);
    RADIAL_CHECK(responsiveGuides[0].bounds.right <= responsiveGuides[1].bounds.left);
    // 交互气泡像素验证：呈现真实 01、02、03、04、06 底板以及默认、聚焦、按下三种状态。
    // Interaction-bubble pixel check: render real 01, 02, 03, 04 and 06 plates in normal, focus and pressed states.
    {
        using Microsoft::WRL::ComPtr;
        struct BubbleComScope {
            HRESULT hr;
            BubbleComScope() : hr(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
            ~BubbleComScope() { if (SUCCEEDED(hr)) CoUninitialize(); }
        } bubbleComScope;
        RADIAL_CHECK(SUCCEEDED(bubbleComScope.hr));
        ComPtr<IWICImagingFactory> wic;
        ComPtr<IWICBitmap> bitmap;
        cmm::test::TestSurface target;
        RADIAL_CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                                IID_PPV_ARGS(&wic))));
        RADIAL_CHECK(SUCCEEDED(wic->CreateBitmap(160, 40, GUID_WICPixelFormat32bppPBGRA,
                                                WICBitmapCacheOnLoad, &bitmap)));
        RADIAL_CHECK(target.Bind(bitmap.Get()));
        auto& assets = OverlayAssets::Instance();
        RADIAL_CHECK(assets.LoadResources(&target, GetModuleHandleW(nullptr)));
        // [GameCSS] templatecommon.css:360-363：中央最小 46×27px，左右 35×27px；测试标签让中央扩展到 70px。
        // [GameCSS] templatecommon.css:360-363: center minimum 46x27px and sides 35x27px; the test label grows the center to 70px.
        const cmm::gfx::Rect center{45, 6, 115, 33};
        const cmm::gfx::Rect left{10, 6, 45, 33};
        const cmm::gfx::Rect right{115, 6, 150, 33};
        const auto render = [&](bool pressed, bool focus, std::vector<BYTE>& pixels) {
            target.BeginDraw();
            target.Clear(cmm::gfx::MakeColor(0, 0, 0, 0));
            assets.DrawInteractionBubble(&target, center, left, right, pressed, focus);
            return SUCCEEDED(target.EndDraw()) &&
                SUCCEEDED(bitmap->CopyPixels(nullptr, 160 * 4, 160 * 4 * 40, pixels.data()));
        };
        const auto alphaAt = [](const std::vector<BYTE>& pixels, int x, int y) {
            return pixels[(y * 160 + x) * 4 + 3];
        };
        const auto colorAt = [](const std::vector<BYTE>& pixels, int x, int y) {
            const auto* p = pixels.data() + (y * 160 + x) * 4;
            return std::array<int, 3>{p[2], p[1], p[0]};
        };
        std::vector<BYTE> normal(160 * 40 * 4), focus(160 * 40 * 4);
        std::vector<BYTE> pressed(160 * 40 * 4), interfaceRender(160 * 40 * 4);
        RADIAL_CHECK(render(false, false, normal));
        RADIAL_CHECK(render(false, true, focus));
        RADIAL_CHECK(render(true, true, interfaceRender));
        pressed = interfaceRender;
        RADIAL_CHECK(alphaAt(normal, 80, 20) > 0 && alphaAt(normal, 27, 20) > 0 && alphaAt(normal, 132, 20) > 0);
        RADIAL_CHECK(colorAt(normal, 80, 20)[0] < 20 && colorAt(focus, 80, 20)[0] > 60);
        RADIAL_CHECK(alphaAt(pressed, 80, 20) == 0 && alphaAt(pressed, 27, 20) > 0 && alphaAt(pressed, 132, 20) > 0);
        RADIAL_CHECK(alphaAt(normal, 80, 1) == 0 && alphaAt(normal, 9, 20) == 0 && alphaAt(normal, 151, 20) == 0);
        assets.ReleaseResources();
    }
    // 轮盘底部提示位于底栏安全区且互不重叠，不压在轮盘或中心详情上。
    // Radial footer prompts sit in the bottom-right safe area without overlapping each other or the wheel.
    {
        cmm::ui::UiTheme theme;
        cmm::ui::RadialMenu menu;
        cmm::ui::ViewportMetrics viewport;
        viewport.viewW = 1920.0f; viewport.viewH = 1080.0f;
        cmm::ui::RadialTestAccess::Guides(menu, theme, viewport, "en");
        const auto& guides = cmm::ui::RadialTestAccess::GetGuides(menu);
        RADIAL_CHECK(!guides.empty());
        for (std::size_t i = 0; i < guides.size(); ++i) {
            RADIAL_CHECK(guides[i].bounds.top >= viewport.KeyguideY() - 0.5f);
            RADIAL_CHECK(guides[i].bounds.right <= viewport.viewW - 125.0f + 0.5f);
            if (i + 1 < guides.size()) {
                RADIAL_CHECK(guides[i].bounds.right <= guides[i + 1].bounds.left + 0.5f);
            }
        }
    }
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
                     ok(CRIMSON_CONTROL_ENUM_BUTTON) && ok(CRIMSON_CONTROL_SLIDER) && ok(CRIMSON_CONTROL_NUMBER) &&
                     ok(CRIMSON_CONTROL_KEYBIND) && ok(CRIMSON_CONTROL_GAMEPAD_BIND));
        RADIAL_CHECK(!ok(CRIMSON_CONTROL_TEXT) && !ok(CRIMSON_CONTROL_MULTILINE_TEXT) && !ok(CRIMSON_CONTROL_COLOR) &&
                     !ok(CRIMSON_CONTROL_LONG_TEXT) &&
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
    const auto entriesBefore = config.GetSnapshot().radial_entries;
    for (const auto& entry : entriesBefore) config.RemoveRadialEntry(entry);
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
    // 首次打开为空，不再占用固定菜单格；按轮盘打开菜单快捷键（Tab / 左摇杆）可请求打开完整菜单。
    // The first opening is empty with no fixed menu slot; pressing the radial open-menu shortcut requests the full menu.
    {
        RadialMenu empty;
        empty.Open(false, 1);
        empty.Update({}, "eng", ComputeViewportMetrics(1920, 1080), 2);
        RADIAL_CHECK(empty.Slices().empty());
        RadialInput addMod;
        addMod.actions = {OverlayAction::RadialAdd};
        empty.Update(addMod, "eng", ComputeViewportMetrics(1920, 1080), 3);
        RADIAL_CHECK(!empty.IsOpen() && empty.ConsumeAddRequest() && !empty.ConsumeAddRequest());
        empty.Reset();
        // 按住打开后，同帧松开与添加快捷项必须优先进入添加流程。
        // After hold-to-open, opening the add-to-wheel picker must win over a trigger release in the same frame.
        empty.Open(true, 4);
        addMod.triggerHeld = false;
        empty.Update(addMod, "eng", ComputeViewportMetrics(1920, 1080), 5);
        RADIAL_CHECK(empty.ConsumeAddRequest());
        empty.Reset();
    }
    for (const auto& mod : mods) RADIAL_CHECK(config.AddRadialEntry({mod.id, "", ""}));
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
    move.mouse.x = 965; move.mouse.y = 545;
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
    RADIAL_CHECK(radial.Hovered() == down && !radial.HoldActive());
    radial.Open(true, ++now);
    radial.Update(idle, lang, vp, ++now);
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
    // 第二层每页完整容纳8个控件，导航不会挤走控件。
    // Level 2 fits eight controls per page without navigation displacing controls.
    RADIAL_CHECK(radial.PageCount() == 2 && radial.Slices().size() == RadialMenu::kRingSlots);
    RADIAL_CHECK(IndexOf(radial, "reset_all") < 0 && IndexOf(radial, "label") < 0);
    RADIAL_CHECK(std::all_of(radial.Slices().begin(), radial.Slices().end(), [](const auto& slice) { return slice.kind == RadialSliceKind::Item; }));
    // 开关修改后立即保存并保留槽位置，无需额外保存确认。
    // Toggle changes save immediately and preserve slot positions without save confirmation.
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
    RADIAL_CHECK(w.lastChanged == "lock_weather" && w.values[0].bool_val && w.saves == 1);
    RADIAL_CHECK(!registry.HasUnsavedChanges(0));
    RADIAL_CHECK(radial.Slices().size() == RadialMenu::kRingSlots);
    // 下拉点击切换到下一项，方向键切回上一项，均立即保存。
    // Clicking a dropdown advances its option and a direction key moves back, saving immediately.
    config.UpdateAutoSave(true);
    index = IndexOf(radial, "preset");
    clickAt(index);
    RADIAL_CHECK(FindRegistered("weather_control", "preset")->current_value.int_val == 1 && w.saves == 2);
    RADIAL_CHECK(radial.Slices()[static_cast<std::size_t>(IndexOf(radial, "preset"))].value == "Rain");
    RadialInput previousValue;
    previousValue.actions = {OverlayAction::NavLeft};
    radial.Update(previousValue, lang, vp, ++now);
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
    bumper.actions = {OverlayAction::NavLeft, OverlayAction::NavLeft};
    radial.Update(bumper, lang, vp, ++now);
    RADIAL_CHECK(FindRegistered("weather_control", "wind")->current_value.int_val == 45);
    RadialInput keys;
    keys.actions = std::vector<OverlayAction>(20, OverlayAction::NavRight);
    radial.Update(keys, lang, vp, ++now);
    RADIAL_CHECK(FindRegistered("weather_control", "wind")->current_value.int_val == 100);
    RADIAL_CHECK(radial.Slices()[static_cast<std::size_t>(IndexOf(radial, "wind"))].value == "100%" &&
                 radial.Slices()[static_cast<std::size_t>(IndexOf(radial, "wind"))].gauge == 1.0f);
    // 十字键调整数值，摇杆由输入层独立处理角度。
    // The d-pad adjusts values while the input layer handles stick angle independently.
    RadialInput padNav;
    padNav.gamepad = true;
    padNav.actions = {OverlayAction::NavLeft};
    radial.Update(padNav, lang, vp, ++now);
    RADIAL_CHECK(FindRegistered("weather_control", "wind")->current_value.int_val == 95);
    // 枚举按钮切换到下一项而不触发按钮；普通按钮经 InteractWithItem 触发回调。
    // The enum button cycles to the next option without firing; the plain button fires through InteractWithItem.
    RadialTestAccess::Hover(radial, IndexOf(radial, "season"));
    RadialInput nextValue;
    nextValue.actions = {OverlayAction::NavRight};
    radial.Update(nextValue, lang, vp, ++now);
    RADIAL_CHECK(FindRegistered("weather_control", "season")->current_value.int_val == 2 && w.buttons == 0);
    clickAt(IndexOf(radial, "season"));
    RADIAL_CHECK(FindRegistered("weather_control", "season")->current_value.int_val == 2 && w.buttons == 1);
    RadialTestAccess::Hover(radial, IndexOf(radial, "refresh"));
    RadialInput apply;
    apply.gamepad = true;
    apply.actions = {OverlayAction::Activate};
    radial.Update(apply, lang, vp, ++now);
    RADIAL_CHECK(w.buttons == 2 && w.lastChanged == "refresh");
    config.UpdateAutoSave(false);
    // 分页：肩键始终翻页，控件不会因保存状态改变而跨页移动。
    // Paging: bumpers always page, and save state cannot move controls between pages.
    RadialTestAccess::Hover(radial, -1);
    RadialInput next;
    next.actions = {OverlayAction::NextTab};
    radial.Update(next, lang, vp, ++now);
    RADIAL_CHECK(radial.Page() == 1 && IndexOf(radial, "sandstorms") >= 0 && IndexOf(radial, "lock_weather") < 0);
    RADIAL_CHECK(IndexOf(radial, "snow") >= 0);
    radial.Update(next, lang, vp, ++now);
    RADIAL_CHECK(radial.Page() == 0 && IndexOf(radial, "lock_weather") >= 0);
    // 身份校验：条目在轮盘打开期间消失或变为只读时拒绝应用。
    // Identity check: applying is refused when the item disappears or becomes read-only while the ring is open.
    const RadialSlice stale = radial.Slices()[static_cast<std::size_t>(IndexOf(radial, "lightning"))];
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
    // 分页边界：8个设置为一页，9个设置为两页。
    // Paging boundary: eight settings fit one page; nine need two.
    for (const std::size_t count : {10u, 11u}) {
        std::vector<CrimsonModSettingItem> subset(w.items.begin(), w.items.begin() + count);
        for (std::size_t i = 0; i < subset.size(); ++i) subset[i].current_value = w.values[i].ToC();
        CrimsonModSection subsetSection{"main", "Main", subset.data(), static_cast<uint32_t>(subset.size())};
        CrimsonModTabContent subsetContent{&subsetSection, 1};
        RADIAL_CHECK(TestApi().update_tab_content("weather_control", "main", &subsetContent));
        radial.Update(released, lang, vp, ++now);
        RADIAL_CHECK(radial.PageCount() == (count == 10u ? 1u : 2u) && radial.Slices().size() == RadialMenu::kRingSlots);
    }
    // 扩展导出：HIDE 从轮盘移除、PIN 置顶，非法标志被拒绝。
    // Extension export: HIDE removes from the radial, PIN moves to the front, invalid flags are rejected.
    RADIAL_CHECK(TestApi().set_item_radial("weather_control", "main", "fog_density", CRIMSON_RADIAL_PIN) == 1);
    RADIAL_CHECK(TestApi().set_item_radial("weather_control", "main", "wind", CRIMSON_RADIAL_HIDE) == 1);
    RADIAL_CHECK(TestApi().set_item_radial("weather_control", "main", "wind", 8u) == 0);
    RADIAL_CHECK(TestApi().set_item_radial("missing_mod", "main", "wind", 0u) == 0);
    RADIAL_CHECK(TestApi().set_item_radial(nullptr, "main", "wind", 0u) == 0);
    radial.Update(released, lang, vp, ++now);
    RADIAL_CHECK(IndexOf(radial, "fog_density") == 0 && IndexOf(radial, "wind") < 0);
    // 标志在内容刷新后保留。
    // Flags survive a content refresh.
    RADIAL_CHECK(registry.RefreshTab("weather_control", "main"));
    radial.Update(released, lang, vp, ++now);
    RADIAL_CHECK(IndexOf(radial, "fog_density") == 0 && IndexOf(radial, "wind") < 0 && IndexOf(radial, "lightning") >= 0);
    RADIAL_CHECK(TestApi().set_item_radial("weather_control", "main", "wind", 0u) == 1);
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
    RADIAL_CHECK(radial.Level() == 2 && radial.ActiveModId() == "horse_stamina" && radial.Slices().size() == 2);
    RadialInput rightEmpty;
    rightEmpty.mouse.valid = true; rightEmpty.mouse.x = 960; rightEmpty.mouse.y = 540; rightEmpty.mouse.rightClicked = true;
    radial.Update(rightEmpty, lang, vp, ++now);
    RADIAL_CHECK(radial.Level() == 1);
    // 返回操作不占用物品槽。
    // The Back action does not consume an item slot.
    clickAt(1);
    radial.Update(padBack, lang, vp, ++now);
    RADIAL_CHECK(radial.Level() == 1 && radial.IsOpen());
    // 菜单开关键请求打开完整菜单并关闭轮盘。
    // The menu toggle requests the full menu and closes the radial.
    RadialInput toggle;
    toggle.actions = {OverlayAction::ToggleOpen};
    radial.Update(toggle, lang, vp, ++now);
    RADIAL_CHECK(!radial.IsOpen() && radial.IsVisible() && radial.ConsumeMenuRequest() && !radial.ConsumeMenuRequest());
    RADIAL_CHECK(radial.Update(released, lang, vp, now + 10));
    RADIAL_CHECK(!radial.Update(released, lang, vp, now + RadialMenu::kDisappearMs + 1) && !radial.IsVisible());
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
    RADIAL_CHECK(radial.IsOpen() && radial.Level() == 1);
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

    // 指针切层、分页与按住释放不得执行同位置的新控件，屏幕外侧点击也不得命中环槽。
    // Pointer transitions, paging and hold release must not execute a replacement control; clicks outside the ring must miss.
    radial.Open(true, ++now);
    radial.Update(idle, lang, vp, ++now);
    RadialInput heldClick = idle;
    heldClick.mouse.valid = heldClick.mouse.leftClicked = true;
    heldClick.mouse.x = SlicePoint(0).x; heldClick.mouse.y = SlicePoint(0).y;
    radial.Update(heldClick, lang, vp, ++now);
    RADIAL_CHECK(radial.Level() == 2 && radial.Hovered() < 0);
    const auto beforeRelease = w.changes;
    radial.Update(released, lang, vp, ++now);
    RADIAL_CHECK(!radial.IsOpen() && w.changes == beforeRelease);
    radial.Reset();
    radial.Open(false, now += 1000);
    radial.Update(released, lang, vp, ++now);
    clickAt(0);
    RadialInput outside;
    outside.mouse.valid = outside.mouse.leftClicked = true;
    outside.mouse.x = 960; outside.mouse.y = 0;
    radial.Update(outside, lang, vp, ++now);
    RADIAL_CHECK(w.changes == beforeRelease);
    // 滚轮保留小数增量，两个半格只步进一次。
    // Fractional wheel deltas accumulate so two half ticks step exactly once.
    index = IndexOf(radial, "wind");
    RadialTestAccess::Hover(radial, index);
    const auto beforeWheel = FindRegistered("weather_control", "wind")->current_value.int_val;
    RadialInput halfWheel;
    halfWheel.mouse.wheelDelta = -0.5f;
    radial.Update(halfWheel, lang, vp, ++now);
    RADIAL_CHECK(FindRegistered("weather_control", "wind")->current_value.int_val == beforeWheel);
    radial.Update(halfWheel, lang, vp, ++now);
    RADIAL_CHECK(FindRegistered("weather_control", "wind")->current_value.int_val == beforeWheel - 5);
    // 滑条拖动使用显示比例并在松开时自动保存一次。
    // Slider dragging uses the displayed scale and autosaves once on release.
    config.UpdateAutoSave(true);
    const int dragSaves = w.saves;
    RadialTestAccess::Settle(radial, now);
    const auto sliderCenter = SlicePoint(static_cast<std::size_t>(index), RadialMenu::kSlotRadius);
    RadialInput drag;
    drag.mouse.valid = drag.mouse.leftClicked = drag.mouse.leftDown = true;
    drag.mouse.x = sliderCenter.x; drag.mouse.y = sliderCenter.y + RadialMenu::kGaugeOffsetY;
    radial.Update(drag, lang, vp, ++now);
    RADIAL_CHECK(FindRegistered("weather_control", "wind")->current_value.int_val == 50 && w.saves == dragSaves);
    drag.mouse.leftClicked = false; drag.mouse.x += RadialMenu::kGaugeWidth * 0.5f;
    radial.Update(drag, lang, vp, ++now);
    RADIAL_CHECK(FindRegistered("weather_control", "wind")->current_value.int_val == 100 && w.saves == dragSaves);
    drag.mouse.leftDown = false; drag.mouse.leftReleased = true;
    radial.Update(drag, lang, vp, ++now);
    RADIAL_CHECK(w.saves == dragSaves + 1);
    radial.Reset();
    config.UpdateAutoSave(false);

    // 单控件快捷项与整模组并存，作者HIDE生效，删除仅移除收藏而不修改控件值。
    // Individual controls coexist with whole-mod shortcuts, author HIDE takes effect and removal changes only the shortcut.
    {
        const auto originalEntries = config.GetSnapshot().radial_entries;
        for (const auto& entry : originalEntries) config.RemoveRadialEntry(entry);
        RADIAL_CHECK(config.AddRadialEntry({"weather_control", "main", "lock_weather"}));
        RadialMenu direct;
        direct.Open(false, now += 1000);
        direct.Update(released, lang, vp, ++now);
        RADIAL_CHECK(direct.Slices().size() == 1 && direct.Slices()[0].kind == RadialSliceKind::Item);
        const bool before = FindRegistered("weather_control", "lock_weather")->current_value.bool_val;
        RadialTestAccess::Hover(direct, 0);
        RadialInput activate;
        activate.actions = {OverlayAction::Activate};
        direct.Update(activate, lang, vp, ++now);
        RADIAL_CHECK(FindRegistered("weather_control", "lock_weather")->current_value.bool_val != before);
        RadialInput toggleDirection;
        toggleDirection.actions = {OverlayAction::NavLeft};
        direct.Update(toggleDirection, lang, vp, ++now);
        RADIAL_CHECK(FindRegistered("weather_control", "lock_weather")->current_value.bool_val == before && direct.Hovered() == 0);
        RADIAL_CHECK(TestApi().set_item_radial("weather_control", "main", "lock_weather", CRIMSON_RADIAL_HIDE));
        direct.Update(released, lang, vp, ++now);
        RADIAL_CHECK(direct.Slices().empty());
        RADIAL_CHECK(TestApi().set_item_radial("weather_control", "main", "lock_weather", CRIMSON_RADIAL_ONLY));
        direct.Update(released, lang, vp, ++now);
        RADIAL_CHECK(direct.Slices().size() == 1 && IndexOf(direct, "lock_weather") == 0);
        RadialTestAccess::Hover(direct, 0);
        RadialInput remove;
        remove.actions = {OverlayAction::RadialRemove};
        direct.Update(remove, lang, vp, ++now);
        RADIAL_CHECK(config.GetSnapshot().radial_entries.empty() && direct.Slices().empty());
        RadialInput add;
        add.actions = {OverlayAction::RadialAdd};
        direct.Update(add, lang, vp, ++now);
        RADIAL_CHECK(!direct.IsOpen() && direct.ConsumeAddRequest() && !direct.ConsumeAddRequest() && direct.ConsumeMenuRequest());
        // 键盘 T 在轮盘内一键两用：悬停条目时删除，未悬停时打开完整菜单添加。
        // The keyboard's T does both inside the wheel: it removes a hovered entry and opens the full menu otherwise.
        RADIAL_CHECK(config.AddRadialEntry({"weather_control", "main", "lock_weather"}));
        direct.Open(false, now += 1000);
        direct.Update(released, lang, vp, ++now);
        RADIAL_CHECK(direct.Slices().size() == 1);
        RadialTestAccess::Hover(direct, 0);
        RadialInput combinedRemove;
        combinedRemove.actions = {OverlayAction::RadialAddOrRemove};
        direct.Update(combinedRemove, lang, vp, ++now);
        RADIAL_CHECK(config.GetSnapshot().radial_entries.empty() && direct.Slices().empty());
        RadialInput combinedAdd;
        combinedAdd.actions = {OverlayAction::RadialAddOrRemove};
        direct.Update(combinedAdd, lang, vp, ++now);
        RADIAL_CHECK(!direct.IsOpen() && direct.ConsumeAddRequest());
        RADIAL_CHECK(TestApi().set_item_radial("weather_control", "main", "lock_weather", CRIMSON_RADIAL_DEFAULT));
        // 热键绑定控件支持轮盘触发，按钮与热键支持转换 ON/OFF 开关或多状态渲染与实时更新。
        // Keybind controls trigger on the wheel, and buttons/keybinds support ON/OFF or multi-state conversion and live state updates.
        {
            static int hotkeyTriggers = 0;
            hotkeyTriggers = 0;
            RadialMod ext;
            ext.id = "radial_ext"; ext.name = "Radial Ext"; ext.version = "1.0.0"; ext.author = "Tester";
            ext.items = {
                crimson::Keybind("toggle_key", "Toggle Hotkey", "F7"),
                crimson::GamepadBind("pad_action", "Pad Action", "A"),
                crimson::Button("mode_btn", "Mode Button", "Cycle"),
            };
            ext.Init();
            auto extReg = MakeRegistration(ext);
            RADIAL_CHECK(TestApi().register_mod(&extReg));
            CrimsonHotkeyListener hk{sizeof(hk), nullptr, 0, "main", "toggle_key",
                [](const CrimsonHotkeyEvent*, void*) { ++hotkeyTriggers; }, nullptr, 0, 1};
            RADIAL_CHECK(TestApi().set_hotkey_listener("radial_ext", "hk_toggle", &hk));

            const char* toggleLabels[2] = {"Disabled", "Enabled"};
            CrimsonRadialItemOptions toggleOpts{};
            toggleOpts.struct_size = sizeof(toggleOpts);
            toggleOpts.state_mode = CRIMSON_RADIAL_STATE_TOGGLE;
            toggleOpts.states = toggleLabels;
            toggleOpts.state_count = 2;
            toggleOpts.active_state = 1;
            toggleOpts.is_active = -1;
            RADIAL_CHECK(TestApi().set_item_radial_options("radial_ext", "main", "toggle_key", &toggleOpts));

            const char* multiLabels[3] = {"Off", "Low", "High"};
            CrimsonRadialItemOptions multiOpts{};
            multiOpts.struct_size = sizeof(multiOpts);
            multiOpts.state_mode = CRIMSON_RADIAL_STATE_MULTI;
            multiOpts.states = multiLabels;
            multiOpts.state_count = 3;
            multiOpts.active_state = 2;
            multiOpts.is_active = -1;
            RADIAL_CHECK(TestApi().set_item_radial_options("radial_ext", "main", "mode_btn", &multiOpts));

            RADIAL_CHECK(config.AddRadialEntry({"radial_ext", "main", "toggle_key"}));
            RADIAL_CHECK(config.AddRadialEntry({"radial_ext", "main", "pad_action"}));
            RADIAL_CHECK(config.AddRadialEntry({"radial_ext", "main", "mode_btn"}));

            RadialMenu extWheel;
            extWheel.Open(false, now += 100);
            extWheel.Update(released, lang, vp, ++now);
            RADIAL_CHECK(extWheel.Slices().size() == 3);
            RADIAL_CHECK(extWheel.Slices()[0].optionCount == 2 && extWheel.Slices()[0].optionIndex == 1 &&
                         extWheel.Slices()[0].checked && extWheel.Slices()[0].value == "Enabled");
            RADIAL_CHECK(extWheel.Slices()[1].control == CRIMSON_CONTROL_GAMEPAD_BIND && extWheel.Slices()[1].value == "A");
            RADIAL_CHECK(extWheel.Slices()[2].optionCount == 3 && extWheel.Slices()[2].optionIndex == 2 &&
                         extWheel.Slices()[2].checked && extWheel.Slices()[2].value == "High");

            RadialTestAccess::Hover(extWheel, 0);
            RadialInput act;
            act.actions = {OverlayAction::Activate};
            extWheel.Update(act, lang, vp, ++now);
            RADIAL_CHECK(hotkeyTriggers == 1);

            CrimsonRadialItemState nextToggle{};
            nextToggle.struct_size = sizeof(nextToggle);
            nextToggle.active_state = 0;
            nextToggle.is_active = -1;
            RADIAL_CHECK(TestApi().set_item_radial_state("radial_ext", "main", "toggle_key", &nextToggle));

            CrimsonRadialItemState nextMulti{};
            nextMulti.struct_size = sizeof(nextMulti);
            nextMulti.active_state = 0;
            nextMulti.is_active = -1;
            RADIAL_CHECK(TestApi().set_item_radial_state("radial_ext", "main", "mode_btn", &nextMulti));

            extWheel.Update(released, lang, vp, ++now);
            RADIAL_CHECK(!extWheel.Slices()[0].checked && extWheel.Slices()[0].optionIndex == 0 && extWheel.Slices()[0].value == "Disabled");
            RADIAL_CHECK(!extWheel.Slices()[2].checked && extWheel.Slices()[2].optionIndex == 0 && extWheel.Slices()[2].value == "Off");

            RADIAL_CHECK(TestApi().set_item_radial_options("radial_ext", "main", "toggle_key", nullptr));
            extWheel.Update(released, lang, vp, ++now);
            RADIAL_CHECK(extWheel.Slices()[0].optionCount == 0 && !extWheel.Slices()[0].checked && extWheel.Slices()[0].value == "F7");

            extWheel.Reset();
            config.RemoveRadialEntry({"radial_ext", "main", "toggle_key"});
            config.RemoveRadialEntry({"radial_ext", "main", "pad_action"});
            config.RemoveRadialEntry({"radial_ext", "main", "mode_btn"});
            RADIAL_CHECK(TestApi().unregister_mod("radial_ext"));
        }

        direct.Reset();
        for (const auto& entry : originalEntries) config.AddRadialEntry(entry);
    }

    // 4. 宿主与其他模组一样，必须由用户添加才能出现在轮盘。
    // 4. Like any other mod, the host appears only after the user adds it.
    {
        static RadialMod host;
        host.id = "CrimsonModMenu"; host.name = "Crimson Mod Menu"; host.version = "1.0.0"; host.author = "dofo7777";
        host.items = {crimson::LongText("about", "About", "Text only")};
        host.Init();
        auto reg = MakeRegistration(host);
        RADIAL_CHECK(TestApi().register_mod(&reg));
        radial.Open(false, now);
        radial.Update(released, lang, vp, ++now);
        RADIAL_CHECK(radial.Slices().size() == 5 && radial.Slices()[0].mod_id == "weather_control");
        radial.Reset();
        RADIAL_CHECK(TestApi().unregister_mod("CrimsonModMenu"));
        host.items = {crimson::Toggle("General.AutoSave", "Auto-Save on Change", false)};
        host.Init();
        reg = MakeRegistration(host);
        RADIAL_CHECK(TestApi().register_mod(&reg));
        radial.Open(false, now);
        radial.Update(released, lang, vp, ++now);
        RADIAL_CHECK(radial.Slices().size() == 5 && radial.Slices()[0].mod_id == "weather_control");
        RADIAL_CHECK(config.AddRadialEntry({"CrimsonModMenu", "", ""}));
        radial.Update(released, lang, vp, ++now);
        RADIAL_CHECK(radial.Slices().size() == 6 && radial.Slices()[5].mod_id == "CrimsonModMenu");
        RADIAL_CHECK(config.RemoveRadialEntry({"CrimsonModMenu", "", ""}));
        radial.Reset();
        RADIAL_CHECK(TestApi().unregister_mod("CrimsonModMenu"));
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
    {
        cmm::test::ScopedKeyboardState keyboard;
        for (const auto modifier : {MOD_CONTROL, MOD_SHIFT, MOD_ALT}) {
            keyboard.SetModifiers(modifier);
            RADIAL_CHECK(!input.MatchesRadialKey(VK_F6) && !input.MatchesToggleKey(VK_F5));
        }
        keyboard.SetModifiers(0);
        RADIAL_CHECK(input.MatchesRadialKey(VK_F6) && !input.MatchesRadialKey(VK_F5) && !input.MatchesToggleKey(VK_F6));
        input.SetRadialBindings("F5", "Back,LeftShoulder");
        RADIAL_CHECK(!input.MatchesRadialKey(VK_F5) && input.MatchesToggleKey(VK_F5));
        input.SetRadialBindings("", "");
        RADIAL_CHECK(!input.MatchesRadialKey(VK_F6) && input.GetRadialPadMask() == 0);
    }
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
        RADIAL_CHECK(!live.Update(released, lang, vp, t + RadialMenu::kDisappearMs + 1));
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
        cmm::test::TestSurface target;
        RADIAL_CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))));
        RADIAL_CHECK(SUCCEEDED(wic->CreateBitmap(1920, 1080, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)));
        RADIAL_CHECK(target.Bind(bitmap.Get()));
        const char* dump = std::getenv("CMM_DUMP_RADIAL");
        if (dump) {
            const char* root = std::getenv("CMM_BENCH_GAME_ROOT");
            FontLoader::Instance().Initialize(nullptr,
                std::filesystem::path(root ? root : "C:/Program Files (x86)/Steam/steamapps/common/Crimson Desert"));
        }
        UiController controller;
        RADIAL_CHECK(controller.Initialize(&target, GetModuleHandleW(nullptr)));
        auto& preview = controller.Radial();
        // 一万选项也只绘制当前十项圆点，像素范围不能超过原生控件宽度。
        // Ten thousand options still draw only the current ten dots within the native control width.
        {
            UiTheme dotsTheme;
            dotsTheme.EnsureResources(&target, GetModuleHandleW(nullptr), lang);
            RADIAL_CHECK(dotsTheme.White() && dotsTheme.DotGray());
            RenderContext dots{};
            dots.dc = &target; dots.theme = &dotsTheme;
            target.BeginDraw();
            target.Clear(cmm::gfx::MakeColor(0, 0, 0, 0));
            Widgets::RenderSelectionDots(dots, 960, 540, 10000, 9999);
            RADIAL_CHECK(SUCCEEDED(target.EndDraw()));
            const WICRect row{0, 532, 1920, 16};
            std::vector<BYTE> pixels(1920 * 16 * 4);
            RADIAL_CHECK(SUCCEEDED(bitmap->CopyPixels(&row, 1920 * 4, static_cast<UINT>(pixels.size()), pixels.data())));
            int groups = 0;
            bool previousColumn = false;
            for (int x = 0; x < 1920; ++x) {
                bool painted = false;
                for (int y = 0; y < 16; ++y) painted |= pixels[(y * 1920 + x) * 4 + 3] != 0;
                RADIAL_CHECK(!painted || (x >= 914 && x <= 1006));
                if (painted && !previousColumn) ++groups;
                previousColumn = painted;
            }
            RADIAL_CHECK(groups == 10);
        }
        const auto draw = [&](const char* name) -> bool {
            target.BeginDraw();
            // 模拟游戏画面的暗色渐变背景，便于检查半透明扇区。
            // A dark gradient backdrop standing in for the game, so translucent slices can be inspected.
            target.Clear(cmm::gfx::MakeColor(0.30f, 0.27f, 0.22f, 1.0f));
            ComPtr<cmm::gfx::Brush> brush;
            target.CreateSolidColorBrush(cmm::gfx::MakeColor(0.12f, 0.16f, 0.20f, 1.0f), &brush);
            for (int band = 0; band < 12; ++band) {
                brush->SetColor(cmm::gfx::MakeColor(0.10f + band * 0.02f, 0.13f + band * 0.015f, 0.16f + band * 0.01f, 1.0f));
                target.FillRectangle(cmm::gfx::MakeRect(0, band * 45.0f, 1920, band * 45.0f + 46.0f), brush.Get());
            }
            const bool ok = controller.RenderRadial(&target, 1920, 1080, lang);
            const bool drawn = SUCCEEDED(target.EndDraw());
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
        // 出现中途帧：缩放轨道在 100ms 处（OutQuart 后约 97.7%），用于目检缩放与淡入的合成。
        // Mid-appear frame: the scale track at 100 ms (about 97.7% after OutQuart), to inspect the composed scale and fade.
        if (dump) {
            RadialTestAccess::Rewind(preview, GetTickCount64(), 100);
            RADIAL_CHECK(draw("radial-appear-100ms.png"));
            RadialTestAccess::Settle(preview, GetTickCount64());
        }
        RADIAL_CHECK(preview.IsOpen() && preview.Level() == 1 && preview.Slices().size() == 5);
        // 第二层：恢复完整内容，混合开关、下拉、滑块、按钮并分页。
        // Level 2: restore the full content mixing toggle, dropdown, slider and button with pages.
        for (std::size_t i = 0; i < w.items.size(); ++i) w.items[i].current_value = w.values[i].ToC();
        CrimsonModSection fullSection{"main", "Main", w.items.data(), static_cast<uint32_t>(w.items.size())};
        CrimsonModTabContent fullContent{&fullSection, 1};
        RADIAL_CHECK(TestApi().update_tab_content("weather_control", "main", &fullContent));
        RADIAL_CHECK(TestApi().set_item_radial("weather_control", "main", "fog_density", 0u) == 1);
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
        // [GameSeq] 中心说明独立淡入与离开淡出：换值不重启说明，离开槽后保留上一条说明直到117ms结束。
        // [GameSeq] The center tooltip fades independently: value changes preserve it and leaving a slot retains its content until the 117ms exit ends.
        const auto tooltipTime = GetTickCount64() + 1000;
        RADIAL_CHECK(RadialTestAccess::TooltipAt(preview, tooltipTime) > .999f);
        RadialTestAccess::Hover(preview, -1);
        RADIAL_CHECK(RadialTestAccess::TooltipAt(preview, tooltipTime) > .999f);
        const auto tooltipMid = RadialTestAccess::TooltipAt(preview, tooltipTime + 50);
        RADIAL_CHECK(tooltipMid > 0 && tooltipMid < .1f);
        RADIAL_CHECK(RadialTestAccess::TooltipAt(preview, tooltipTime + 117) == 0);
        RadialTestAccess::Hover(preview, IndexOf(preview, "wind"));
        RADIAL_CHECK(RadialTestAccess::TooltipAt(preview, tooltipTime + 200) == 0);
        RADIAL_CHECK(RadialTestAccess::TooltipAt(preview, tooltipTime + 300) < .1f);
        RADIAL_CHECK(RadialTestAccess::TooltipAt(preview, tooltipTime + 417) > .999f);
        preview.Reset();
        controller.Release();
        if (dump) FontLoader::Instance().Shutdown();
    }

    // 8. 出现/离开序列：核对两条 sequencer 轨道的端点、先后与合成值（时长见 cmm_radial_menu.h 的 [GameSeq] 注释）。
    // 8. Appear/disappear sequences: check both sequencer tracks' endpoints, ordering and composed values (durations: the [GameSeq] notes in cmm_radial_menu.h).
    {
        RadialMenu seq;
        const ULONGLONG open = 100000;
        seq.Open(false, open);
        RADIAL_CHECK(std::fabs(RadialTestAccess::BoxScale(seq, open) - RadialMenu::kAppearBoxScale) < 0.0001f);
        RADIAL_CHECK(RadialTestAccess::AlphaAt(seq, open) <= 0.0001f);
        // 视图根 17ms 内到全，轮盘本体的 weight 轨道仍要走完 317ms。
        // The view root is complete within 17 ms while the body's weight track still runs to 317 ms.
        RADIAL_CHECK(std::fabs(RadialTestAccess::DimAt(seq, open + RadialMenu::kAppearBoxOpacityMs) - 1.0f) < 0.0001f);
        const float mid = RadialTestAccess::AlphaAt(seq, open + 100);
        RADIAL_CHECK(mid > 0.3f && mid < 1.0f);
        // 缩放轨道（267ms）先于透明度轨道结束。
        // The scale track (267 ms) ends before the opacity track.
        RADIAL_CHECK(RadialTestAccess::BoxScale(seq, open + RadialMenu::kAppearBoxScaleMs) > 0.999f);
        RADIAL_CHECK(RadialTestAccess::AlphaAt(seq, open + RadialMenu::kAppearBoxScaleMs) < 1.0f);
        RADIAL_CHECK(std::fabs(RadialTestAccess::AlphaAt(seq, open + RadialMenu::kAppearMs) - 1.0f) < 0.0001f);
        RADIAL_CHECK(std::fabs(RadialTestAccess::BoxScale(seq, open + RadialMenu::kAppearMs) - 1.0f) < 0.0001f);
        // 离开从自身轨道起点起算：1 → 0.9 与 1 → 0 都落在 167ms，183ms 才是序列总长。
        // The disappear starts from its own track head: 1 -> 0.9 / 0 both inside 167 ms, 183 ms being the sequence end.
        const ULONGLONG close = 200000;
        seq.Close(close);
        RADIAL_CHECK(std::fabs(RadialTestAccess::BoxScale(seq, close) - 1.0f) < 0.0001f);
        RADIAL_CHECK(std::fabs(RadialTestAccess::DimAt(seq, close) - 1.0f) < 0.0001f);
        RADIAL_CHECK(RadialTestAccess::AlphaAt(seq, close + RadialMenu::kDisappearBoxMs) <= 0.0001f);
        RADIAL_CHECK(std::fabs(RadialTestAccess::BoxScale(seq, close + RadialMenu::kDisappearBoxMs) - RadialMenu::kDisappearBoxScale) < 0.0001f);
        RADIAL_CHECK(RadialTestAccess::DimAt(seq, close + RadialMenu::kDisappearBoxMs) <= 0.0001f);
        seq.Reset();
        // 打开尚未完成时关闭与淡出途中重开，缩放和透明度必须连续。
        // Closing before appear finishes and reopening during exit must preserve scale and opacity continuity.
        seq.Open(false, open);
        const float openingAlpha = RadialTestAccess::AlphaAt(seq, open + 30);
        const float openingScale = RadialTestAccess::BoxScale(seq, open + 30);
        seq.Close(open + 30);
        RADIAL_CHECK(std::fabs(RadialTestAccess::AlphaAt(seq, open + 30) - openingAlpha) < .0001f);
        RADIAL_CHECK(std::fabs(RadialTestAccess::BoxScale(seq, open + 30) - openingScale) < .0001f);
        const float closingAlpha = RadialTestAccess::AlphaAt(seq, open + 60);
        const float closingScale = RadialTestAccess::BoxScale(seq, open + 60);
        seq.Open(false, open + 60);
        RADIAL_CHECK(std::fabs(RadialTestAccess::AlphaAt(seq, open + 60) - closingAlpha) < .0001f);
        RADIAL_CHECK(std::fabs(RadialTestAccess::BoxScale(seq, open + 60) - closingScale) < .0001f);
        RADIAL_CHECK(RadialTestAccess::AlphaAt(seq, open + 100) > closingAlpha);
        seq.Reset();
    }

    input.Reset();
    input.ConsumePendingActions();
    for (const auto& entry : config.GetSnapshot().radial_entries) config.RemoveRadialEntry(entry);
    for (const auto& entry : entriesBefore) config.AddRadialEntry(entry);
    config.UpdateAutoSave(autoSaveBefore);
    I18nManager::Instance().SetManualLanguageOverride("Auto");
    registry.Clear();
    OverlayAssets::Instance().ReleaseResources();
    std::printf("[PASS] TestRadialMenu\n");
    return 0;
#undef RADIAL_CHECK
}
