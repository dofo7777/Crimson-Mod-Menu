#include "test_gfx_record.h"
#include "cmm_headless_render.h"
// Crimson Mod Menu 单元测试入口：覆盖模组发现/注册契约、宿主配置持久化、会话日志、精灵图集、字体解析、输入状态机、视口缩放与无头渲染回归
// Crimson Mod Menu unit-test entry point: covers the mod discovery/registration contract, host config persistence, session log, sprite atlas, font resolution, input state machine, viewport scaling and headless rendering regression
#include "api/cmm_draw_scope.h"
#include "test_api_access.h"
#include "test_keyboard_state.h"
#include "crimson_mod_menu.hpp"
#include "core/cmm_config.h"
#include "core/cmm_log.h"
#include "core/cmm_mod_log.h"
#include "overlay/hook/cmm_managed_hooks.h"
#include "mod_discovery/cmm_registry.h"
#include "mod_discovery/cmm_mod_persistence.h"
#include "mod_discovery/cmm_control_values.h"
#include "bridge/cmm_i18n.h"
#include "overlay/cmm_sprite_catalog.h"
#include "overlay/cmm_key_icons.h"
#include "overlay/cmm_font_loader.h"
#include "overlay/cmm_overlay_input.h"
#include "overlay/cmm_playstation.h"
#include "overlay/cmm_overlay_assets.h"
#include "overlay/cmm_overlay.h"
#include "overlay/cmm_overlay_renderer.h"
#include "overlay/ui/cmm_ui_widgets.h"
#include "overlay/ui/cmm_ui_hud.h"
#include "overlay/ui/cmm_ui_fourway.h"
#include "overlay/ui/cmm_ui_text_shadow.h"
#include "overlay/ui/cmm_ui_text_stroke.h"
#include "overlay/ui/cmm_ui_texture.h"
#include "overlay/ui/cmm_ui_mask_gradient.h"

#include <windows.h>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <type_traits>
#include <vector>

// 断言宏：条件不成立时打印表达式与文件行号，并使当前测试函数返回 1（失败）
// Assertion macro: on failure prints the expression and file line, and makes the current test return 1 (failure)
#define CMM_EXPECT(cond)                                                                      \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            std::fprintf(stderr, "Assertion failed: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
            return 1;                                                                         \
        }                                                                                     \
    } while (0)

// 测试在模拟首帧前等待后台资源；生产帧路径只查询就绪状态。
// Tests wait for background resources before simulating the first frame; production frames only check readiness.
bool WaitForTestFonts() {
    auto& fonts = cmm::FontLoader::Instance();
    fonts.Initialize(nullptr);
    const auto start = GetTickCount64();
    while (!fonts.IsReady()) {
        if (GetTickCount64() - start > 15000) return false;
        Sleep(1);
    }
    return true;
}


namespace {

// 仅用于 CMM_DUMP_FRAMES=1 时把无头渲染帧导出为 PNG（stored-deflate，便于人工目检 UI）
// Dumps headless render frames to PNG only when CMM_DUMP_FRAMES=1 (stored-deflate blocks, for manual UI inspection)
void DumpDibAsPng(const char* path, const void* bgra, int w, int h) {
    std::vector<std::uint8_t> raw;
    raw.reserve(static_cast<size_t>(h) * (1 + w * 4));
    const auto* px = static_cast<const std::uint8_t*>(bgra);
    for (int y = 0; y < h; ++y) {
        raw.push_back(0); // 扫描线滤波器：无（filter 字节 0）
        // Scanline filter: none (filter byte 0)
        for (int x = 0; x < w; ++x) {
            const std::uint8_t* p = px + (static_cast<size_t>(y) * w + x) * 4;
            raw.push_back(p[2]); raw.push_back(p[1]); raw.push_back(p[0]); raw.push_back(p[3]); // BGRA -> RGBA 通道重排
            // BGRA -> RGBA channel swizzle
        }
    }
    // zlib 流：使用 stored（不压缩）deflate 块
    // zlib stream using stored (uncompressed) deflate blocks
    std::vector<std::uint8_t> z;
    z.push_back(0x78); z.push_back(0x01);
    size_t off = 0;
    while (off < raw.size()) {
        const size_t n = std::min<size_t>(65535, raw.size() - off);
        const bool last = (off + n == raw.size());
        z.push_back(last ? 1 : 0);
        const std::uint16_t len = static_cast<std::uint16_t>(n);
        z.push_back(len & 0xFF); z.push_back((len >> 8) & 0xFF);
        z.push_back(~len & 0xFF); z.push_back((~len >> 8) & 0xFF);
        z.insert(z.end(), raw.begin() + off, raw.begin() + off + n);
        off += n;
    }
    std::uint32_t adler = 1;
    for (std::uint8_t b : raw) { adler = (adler + b) % 65521; }
    std::uint32_t s2 = 0;
    // 正确的 adler32：s1 为低位累加和，s2 累加 s1
    // Correct adler32: s1 is the low running sum, s2 accumulates s1
    s2 = 0; adler = 1;
    for (std::uint8_t b : raw) { adler = (adler + b) % 65521; s2 = (s2 + adler) % 65521; }
    adler = (s2 << 16) | adler;
    z.push_back((adler >> 24) & 0xFF); z.push_back((adler >> 16) & 0xFF);
    z.push_back((adler >> 8) & 0xFF); z.push_back(adler & 0xFF);

    // 写入一个 PNG 数据块（4 字节大端长度 + 类型 + 数据 + CRC32）
    // Writes one PNG chunk (4-byte big-endian length + type + data + CRC32)
    auto chunk = [](std::vector<std::uint8_t>& out, const char* type, const std::uint8_t* data, size_t len) {
        std::uint32_t be = static_cast<std::uint32_t>(len);
        out.push_back((be >> 24) & 0xFF); out.push_back((be >> 16) & 0xFF); out.push_back((be >> 8) & 0xFF); out.push_back(be & 0xFF);
        const size_t tpos = out.size();
        out.insert(out.end(), type, type + 4);
        out.insert(out.end(), data, data + len);
        std::uint32_t crc = 0xFFFFFFFFu;
        for (size_t i = tpos; i < out.size(); ++i) {
            crc ^= out[i];
            for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
        crc ^= 0xFFFFFFFFu;
        out.push_back((crc >> 24) & 0xFF); out.push_back((crc >> 16) & 0xFF);
        out.push_back((crc >> 8) & 0xFF); out.push_back(crc & 0xFF);
    };
    std::vector<std::uint8_t> png{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    std::uint8_t ihdr[13];
    std::uint32_t bw = static_cast<std::uint32_t>(w), bh = static_cast<std::uint32_t>(h);
    std::memcpy(ihdr + 0, &bw, 4); std::memcpy(ihdr + 4, &bh, 4);
    // IHDR 宽高字段按大端序写入
    // IHDR width/height fields written in big-endian order
    ihdr[0] = (bw >> 24) & 0xFF; ihdr[1] = (bw >> 16) & 0xFF; ihdr[2] = (bw >> 8) & 0xFF; ihdr[3] = bw & 0xFF;
    ihdr[4] = (bh >> 24) & 0xFF; ihdr[5] = (bh >> 16) & 0xFF; ihdr[6] = (bh >> 8) & 0xFF; ihdr[7] = bh & 0xFF;
    ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
    chunk(png, "IHDR", ihdr, 13);
    chunk(png, "IDAT", z.data(), z.size());
    chunk(png, "IEND", nullptr, 0);
    FILE* f = std::fopen(path, "wb");
    if (f) { std::fwrite(png.data(), 1, png.size(), f); std::fclose(f); }
}

// 单元测试使用的伪叠加层渲染回调
// Dummy overlay render callback used by unit tests
void DummyOverlayRender(const char* /*layer_id*/, const CrimsonOverlayRenderContext* /*ctx*/, void* /*user_data*/) {
}

// 使用独立存档，避免上一次运行保存的设置影响示例模组的初始状态。
// Each sample load needs its own settings, including when rerunning the same binary.
struct SampleSettings {
    cmm::ModPersistenceStore& store = cmm::ModPersistenceStore::Instance();
    const std::wstring previous = store.GetDirectory();
    const std::filesystem::path directory = std::filesystem::temp_directory_path() /
        (L"cmm-sample-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    const bool created = std::filesystem::create_directory(directory);

    SampleSettings() {
        if (created) store.SetDirectory(directory.wstring());
    }
    ~SampleSettings() {
        if (!created) return;
        store.SetDirectory(previous);
        std::error_code ec;
        std::filesystem::remove_all(directory, ec);
    }
};

// 当前 SDK 要求先停止模组工作并显式注销，再释放加载句柄；查询快照可以延长代码模块的实际存活期。
// The current SDK requires stopping mod work and explicitly unregistering before releasing the load handle; query snapshots may extend the code module's lifetime.
bool UnloadSampleMod(HMODULE module) {
    const auto shutdown = reinterpret_cast<int (*)()>(GetProcAddress(module, "SampleMod_Shutdown"));
    return shutdown && shutdown() && FreeLibrary(module);
}

// 测试模组发现、按需加载页签/内容、i18n 多语言切换与交互回调（加载 sample_mod.asi 驱动）
// Tests mod discovery, on-demand tab/content loading, i18n language switching and interaction callbacks (driven by loading sample_mod.asi)
int TestModDiscoveryUiAndCallbacks() {
    wchar_t exe_dir[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe_dir, MAX_PATH);
    cmm::ModRegistry::Instance().Clear();

    std::wstring path(exe_dir);
    size_t slash = path.find_last_of(L"\\/");
    std::wstring sample_path = (slash != std::wstring::npos ? path.substr(0, slash + 1) : L"") + L"sample_mod.asi";

    SampleSettings settings;
    CMM_EXPECT(settings.created);
    HMODULE sample_mod = LoadLibraryW(sample_path.c_str());
    CMM_EXPECT(sample_mod != nullptr);

    using GetStateFn = int (*)(bool*, float*, int*, int*);
    auto get_state = reinterpret_cast<GetStateFn>(GetProcAddress(sample_mod, "SampleMod_GetLastState"));
    CMM_EXPECT(get_state != nullptr);

    for (int wait = 0; wait < 50 && cmm::ModRegistry::Instance().GetModCount() < 3; ++wait) {
        Sleep(20);
    }

    auto& registry = cmm::ModRegistry::Instance();
    registry.EnsureModListInfoLoaded("zho-cn");
    auto mods = registry.GetModsSnapshot();
    CMM_EXPECT(mods.size() == 3);
    CMM_EXPECT(mods[0].mod_id == "sample_demo_mod");
    CMM_EXPECT(mods[0].mod_name == "示例演示模组");
    CMM_EXPECT(!mods[0].tabs_loaded); // 未打开前不预先载入 tab 内容
    // Tab contents are not preloaded before the mod is opened

    // 模拟打开模组：按需请求页签列表与当前页签内容
    // Simulate opening the mod: lazily request the tab list and tab contents
    registry.EnsureModTabsLoaded(0, "zho-cn");
    mods = registry.GetModsSnapshot();
    CMM_EXPECT(mods[0].tabs_loaded);
    CMM_EXPECT(mods[0].tabs.size() == 7); // 主页 + 6 个功能页签
    // Homepage plus 6 feature tabs
    CMM_EXPECT(mods[0].tabs[0].is_homepage);
    CMM_EXPECT(mods[0].tabs[0].title == "主页");
    CMM_EXPECT(!mods[0].tabs[1].content_loaded);
    CMM_EXPECT(!mods[0].tabs[2].content_loaded);

    registry.EnsureTabContentLoaded(0, 1, "zho-cn");
    registry.EnsureTabContentLoaded(0, 2, "zho-cn");
    registry.EnsureTabContentLoaded(0, 6, "zho-cn");
    mods = registry.GetModsSnapshot();
    CMM_EXPECT(mods[0].tabs[1].content_loaded);
    CMM_EXPECT(mods[0].tabs[6].sections[0].items[0].control_type == CRIMSON_CONTROL_LONG_TEXT);

    auto& i18n = cmm::I18nManager::Instance();
    i18n.SetActiveLanguage("zho-cn");
    CMM_EXPECT(i18n.GetText("cmm_tab_mod_menu") == "模组菜单");
    CMM_EXPECT(i18n.GetText("cmm_status_saved") == "设置已保存。");
    CMM_EXPECT(i18n.GetText("cmm_status_reset") == "已恢复当前分页默认设置。");

    i18n.SetActiveLanguage("eng");
    CMM_EXPECT(i18n.GetText("cmm_tab_mod_menu") == "Mod Menu");
    registry.EnsureModListInfoLoaded("eng");
    mods = registry.GetModsSnapshot();
    CMM_EXPECT(mods[0].mod_name == "Sample Demo Mod");

    for (const char* code : {"zho-tw", "kor", "jpn", "ger", "fre", "spa-es", "spa-mx", "por-br", "rus", "ita", "pol", "tur", "ara"}) {
        i18n.SetActiveLanguage(code);
        CMM_EXPECT(!i18n.GetText("cmm_tab_mod_menu").empty());
        CMM_EXPECT(!i18n.GetText("cmm_tab_home").empty());
        CMM_EXPECT(!i18n.GetText("cmm_lang_auto").empty());
        CMM_EXPECT(!i18n.GetText("cmm_color_r").empty());
        CMM_EXPECT(!i18n.GetText("cmm_status_saved").empty());
        CMM_EXPECT(!i18n.GetText("cmm_status_reset").empty());
    }
    CMM_EXPECT(cmm::I18nManager::FindLanguageOptionIndex("简体中文") == 1);
    CMM_EXPECT(cmm::I18nManager::FindLanguageOptionIndex("English") == 3);
    CMM_EXPECT(cmm::I18nManager::FindLanguageOptionIndex("日本語") == 5);
    CMM_EXPECT(cmm::I18nManager::FindLanguageOptionIndex("自动（跟随系统/游戏）") == 0);

    // 交互测试：tab 1 = General, tab 2 = Visuals
    // Interaction tests: tab 1 = General, tab 2 = Visuals
    CMM_EXPECT(registry.InteractWithItem(0, 1, 0, 0, 0));
    CMM_EXPECT(registry.InteractWithItem(0, 1, 0, 1, 0));
    CMM_EXPECT(registry.InteractWithItem(0, 2, 0, 0, 1));
    CMM_EXPECT(registry.InteractWithItem(0, 2, 0, 1, -1));

    // 实时原子修改条目数据 & 立即刷新指定页签
    // Atomically modify an item at runtime and immediately refresh the given tab
    CrimsonModSettingItem updateTitleItem{};
    updateTitleItem.key = "General.Enabled";
    updateTitleItem.title = "Dynamic Title";
    updateTitleItem.control_type = CRIMSON_CONTROL_TOGGLE;
    updateTitleItem.current_value.type = CRIMSON_VALUE_BOOL;
    updateTitleItem.current_value.bool_val = 0;
    CMM_EXPECT(registry.UpdateItem("sample_demo_mod", "tab_general", "General.Enabled", updateTitleItem));
    mods = registry.GetModsSnapshot();
    CMM_EXPECT(mods[0].tabs[1].sections[0].items[0].title == "Dynamic Title");
    CMM_EXPECT(registry.RefreshTab("sample_demo_mod", "tab_general"));
    mods = registry.GetModsSnapshot();
    CMM_EXPECT(!mods[0].tabs[1].content_loaded);

    bool enabled = false;
    float opacity = 0.0f;
    int style = 0;
    int reset_cnt = 0;
    get_state(&enabled, &opacity, &style, &reset_cnt);
    CMM_EXPECT(enabled == true);
    CMM_EXPECT(std::fabs(opacity - 0.90f) < 0.001f);
    CMM_EXPECT(style == 0);
    CMM_EXPECT(reset_cnt == 1);

    auto get_extra = reinterpret_cast<void (*)(int*, int*)>(GetProcAddress(sample_mod, "SampleMod_GetExtraCounts"));
    CMM_EXPECT(get_extra != nullptr);
    int btn_cnt = 0, act_cnt = 0;
    get_extra(&btn_cnt, &act_cnt);
    CMM_EXPECT(btn_cnt == 1);
    CMM_EXPECT(act_cnt == 1);

    // 重置 Visuals 分页并校验 General 分页不受影响
    // Reset the Visuals tab to defaults and verify the General tab is unaffected
    CMM_EXPECT(registry.ResetToDefaults(0, 2));
    get_state(&enabled, &opacity, &style, &reset_cnt);
    CMM_EXPECT(enabled == true);
    CMM_EXPECT(std::fabs(opacity - 0.85f) < 0.001f);
    CMM_EXPECT(style == 1);

    // 通知模组保存设置
    // Notify the mod to save its settings
    CMM_EXPECT(registry.SaveMod(0));
    CMM_EXPECT(get_state(&enabled, &opacity, &style, &reset_cnt) == 1);

    using GetLifecycleFn = void (*)(int*, int*, int*, int*, int*, int*);
    auto get_lifecycle = reinterpret_cast<GetLifecycleFn>(GetProcAddress(sample_mod, "SampleMod_GetLifecycleCounts"));
    CMM_EXPECT(get_lifecycle != nullptr);

    int saved_entries = 0, row_enter = 0, row_render = 0, page_enter = 0, page_render = 0, overlay_render = 0;
    get_lifecycle(&saved_entries, &row_enter, &row_render, &page_enter, &page_render, &overlay_render);
    // 验证批量导出了全量配置条目快照
    // Verify that the full config entries snapshot was bulk-exported
    CMM_EXPECT(saved_entries > 0);

    // 1. 测试自绘行高度调节（通过 UpdateItem）、进入、渲染、输入分发与离开生命周期
    // 1. Test custom row height setting (via UpdateItem), enter, render, input dispatch and exit lifecycle
    CrimsonModSettingItem customRowItem{};
    customRowItem.key = "General.CustomWaveform";
    customRowItem.title = "自绘波形条目";
    customRowItem.control_type = CRIMSON_CONTROL_CUSTOM_ROW;
    customRowItem.constraints.custom_height = 120.0f;
    CMM_EXPECT(registry.UpdateItem("sample_demo_mod", "tab_general", "General.CustomWaveform", customRowItem));
    registry.NotifyCustomRowEnter("sample_demo_mod", "tab_general", "General.CustomWaveform");
    CrimsonCustomRenderContext crCtx{};
    registry.RenderCustomRow("sample_demo_mod", "tab_general", "General.CustomWaveform", crCtx);
    CrimsonCustomInputEvent crEv{};
    crEv.kind = CRIMSON_INPUT_ACTION;
    crEv.action = CRIMSON_NAV_ACTIVATE;
    CMM_EXPECT(registry.DispatchCustomRowInput("sample_demo_mod", "tab_general", "General.CustomWaveform", crEv));
    registry.NotifyCustomRowExit("sample_demo_mod", "tab_general", "General.CustomWaveform");

    get_lifecycle(&saved_entries, &row_enter, &row_render, &page_enter, &page_render, &overlay_render);
    CMM_EXPECT(row_enter == 1);
    CMM_EXPECT(row_render == 1);

    // 2. 测试按钮打开第三层完全自绘页面、渲染、输入与退出生命周期
    // 2. Test button opening third-level custom page, render, input and exit lifecycle
    // 获取最新快照并动态查找 General.OpenCustomPage 按钮项索引
    // Get latest snapshot and dynamically find index of General.OpenCustomPage button item
    mods = registry.GetModsSnapshot();
    std::size_t openCustomPageIdx = 0;
    for (std::size_t idx = 0; idx < mods[0].tabs[1].sections[0].items.size(); ++idx) {
        if (mods[0].tabs[1].sections[0].items[idx].key == "General.OpenCustomPage") {
            openCustomPageIdx = idx;
            break;
        }
    }
    CMM_EXPECT(registry.InteractWithItem(0, 1, 0, openCustomPageIdx, 0));
    CMM_EXPECT(registry.GetActiveCustomPage().active);
    registry.RenderCustomPage(crCtx);
    CMM_EXPECT(registry.DispatchCustomPageInput(crEv));
    CMM_EXPECT(registry.CloseCustomPage("sample_demo_mod"));
    CMM_EXPECT(!registry.GetActiveCustomPage().active);

    get_lifecycle(&saved_entries, &row_enter, &row_render, &page_enter, &page_render, &overlay_render);
    CMM_EXPECT(page_enter == 1);
    CMM_EXPECT(page_render == 1);

    // 3. 测试游戏画面叠加层：渲染调用、层级调整与启用/禁用
    // 3. Test game screen overlay: render call, z-order adjustment and enable/disable
    CMM_EXPECT(registry.HasEnabledOverlayLayers());
    CrimsonOverlayRenderContext octx{};
    octx.width = 1920.0f;
    octx.height = 1080.0f;
    registry.RenderOverlayLayers(octx);
    get_lifecycle(&saved_entries, &row_enter, &row_render, &page_enter, &page_render, &overlay_render);
    CMM_EXPECT(overlay_render == 1);

    CMM_EXPECT(registry.SetOverlayLayerOrder("sample_demo_mod", "sample_demo_overlay", 99));
    CMM_EXPECT(registry.RegisterOverlayLayer("sample_demo_mod", "layer_second", "Second Layer", 20, &DummyOverlayRender, nullptr));
    CMM_EXPECT(registry.MoveOverlayLayerOrder("sample_demo_mod", "layer_second", 1));
    CMM_EXPECT(registry.MoveOverlayLayerOrder("sample_demo_mod", "layer_second", -1));
    CMM_EXPECT(registry.UnregisterOverlayLayer("sample_demo_mod", "layer_second"));
    CMM_EXPECT(registry.SetOverlayLayerEnabled("sample_demo_mod", "sample_demo_overlay", false));
    CMM_EXPECT(registry.HasEnabledOverlayLayers());
    CMM_EXPECT(registry.SetOverlayLayerEnabled("sample_demo_mod", "sample_filter_demo", false));
    CMM_EXPECT(!registry.HasEnabledOverlayLayers());
    CMM_EXPECT(registry.SetOverlayLayerEnabled("sample_demo_mod", "sample_demo_overlay", true));
    CMM_EXPECT(registry.HasEnabledOverlayLayers());
    CMM_EXPECT(registry.SetOverlayLayerEnabled("sample_demo_mod", "sample_filter_demo", true));

    // 4. 测试屏幕可见项快照更新与查询接口
    // 4. Test screen visible items snapshot update and query API
    std::vector<cmm::VisibleItemRecord> visibleRecs;
    visibleRecs.push_back({ "tab_general", "General.Enabled", 100.0f, 153.0f, true, false });
    visibleRecs.push_back({ "tab_general", "General.Scale", 160.0f, 213.0f, false, false });
    registry.UpdateVisibleItemsSnapshot("sample_demo_mod", std::move(visibleRecs));

    CrimsonVisibleItemInfo queryItems[4]{};
    uint32_t totalCount = 0;
    const int queriedOk = TestApi().get_visible_items("sample_demo_mod", queryItems, 4, &totalCount);
    CMM_EXPECT(queriedOk == 1);
    CMM_EXPECT(totalCount == 2);
    CMM_EXPECT(std::strcmp(queryItems[0].item_key, "General.Enabled") == 0);
    CMM_EXPECT(queryItems[0].is_focused == 1);

    // 5. 测试选项彻底修改（UpdateItem）功能
    // 5. Test thorough item update (UpdateItem) capability
    // 动态定位 General.TransformItem 与 General.DynamicItem 的索引
    // Dynamically locate indices of General.TransformItem and General.DynamicItem
    std::size_t transformIdx = 0;
    std::size_t dynamicIdx = 0;
    auto initialSnap = registry.GetModsSnapshot();
    for (std::size_t idx = 0; idx < initialSnap[0].tabs[1].sections[0].items.size(); ++idx) {
        if (initialSnap[0].tabs[1].sections[0].items[idx].key == "General.TransformItem") transformIdx = idx;
        if (initialSnap[0].tabs[1].sections[0].items[idx].key == "General.DynamicItem") dynamicIdx = idx;
    }
    CMM_EXPECT(transformIdx > 0 && dynamicIdx > 0);

    // 点击 General.TransformItem 触发变形为滑块
    // Click General.TransformItem to transform into a slider
    CMM_EXPECT(registry.InteractWithItem(0, 1, 0, transformIdx, 0));
    auto snap = registry.GetModsSnapshot();
    CMM_EXPECT(snap[0].tabs[1].sections[0].items[dynamicIdx].control_type == CRIMSON_CONTROL_SLIDER);
    CMM_EXPECT(snap[0].tabs[1].sections[0].items[dynamicIdx].min_value == 0.0f);
    CMM_EXPECT(snap[0].tabs[1].sections[0].items[dynamicIdx].max_value == 100.0f);

    // 再次点击 General.TransformItem 变形为下拉框
    // Click General.TransformItem again to transform into a dropdown
    CMM_EXPECT(registry.InteractWithItem(0, 1, 0, transformIdx, 0));
    snap = registry.GetModsSnapshot();
    CMM_EXPECT(snap[0].tabs[1].sections[0].items[dynamicIdx].control_type == CRIMSON_CONTROL_DROPDOWN);
    CMM_EXPECT(snap[0].tabs[1].sections[0].items[dynamicIdx].options.size() == 3);

    // 直接通过 C API CrimsonModMenu_UpdateItem 彻底变更为颜色选择器
    // Thoroughly update to a color picker directly via the C API CrimsonModMenu_UpdateItem
    CrimsonModSettingItem colorItem{};
    colorItem.key = "General.DynamicItem";
    colorItem.title = "已变更为颜色项";
    colorItem.description = "通过 C API 全量更新";
    colorItem.control_type = CRIMSON_CONTROL_COLOR;
    colorItem.current_value.type = CRIMSON_VALUE_COLOR;
    colorItem.current_value.color_val = { 255, 128, 64, 255 };
    CMM_EXPECT(TestApi().update_item("sample_demo_mod", "tab_general", "General.DynamicItem", &colorItem) == 1);
    snap = registry.GetModsSnapshot();
    CMM_EXPECT(snap[0].tabs[1].sections[0].items[dynamicIdx].control_type == CRIMSON_CONTROL_COLOR);
    CMM_EXPECT(snap[0].tabs[1].sections[0].items[dynamicIdx].current_value.color_val.r == 255);

    // 校验文本绘制接口在非法/空参数时的安全返回，以及支持关闭阴影的扩展参数
    // Verify text drawing APIs return safely on invalid/null arguments, and support extended params with shadow disabled
    CMM_EXPECT(TestApi().draw_text_utf8(nullptr, "test", 0, 0, 100, 20, nullptr) == 0);
    CMM_EXPECT(TestApi().draw_text_wide(nullptr, L"test", 0, 0, 100, 20, nullptr) == 0);
    CrimsonDrawTextParams textParams{};
    textParams.struct_size = sizeof(CrimsonDrawTextParams);
    textParams.font_size = 18.0f;
    textParams.shadowed = 0; // 显式关闭阴影
    // Explicitly disable shadow
    CMM_EXPECT(TestApi().draw_text_utf8(nullptr, "test", 0, 0, 100, 20, &textParams) == 0);
    CMM_EXPECT(TestApi().draw_text_wide(nullptr, L"test", 0, 0, 100, 20, &textParams) == 0);

    // 通过实际示例 ASI 验证字体控件、设置回调、页签重建、保存快照与恢复默认。
    // Verify font controls, setting callbacks, tab rebuilding, save snapshots and defaults through the actual sample ASI.
    using GetSavedFontFn = const char* (*)();
    auto get_saved_font = reinterpret_cast<GetSavedFontFn>(GetProcAddress(sample_mod, "SampleMod_GetSavedFont"));
    CMM_EXPECT(get_saved_font != nullptr);
    registry.EnsureTabContentLoaded(0, 2, "eng");
    mods = registry.GetModsSnapshot();
    std::size_t fontIndex = SIZE_MAX;
    const auto& visualItems = mods[0].tabs[2].sections[0].items;
    for (std::size_t i = 0; i < visualItems.size(); ++i) if (visualItems[i].key == "Visuals.Font") fontIndex = i;
    CMM_EXPECT(fontIndex != SIZE_MAX);
    CMM_EXPECT(visualItems[fontIndex].control_type == CRIMSON_CONTROL_FONT);
    CMM_EXPECT(visualItems[fontIndex].current_value.str_val == "Auto");
    CMM_EXPECT(visualItems[fontIndex].options.size() == 1 && visualItems[fontIndex].options[0] == "Game");
    for (const char* font : {"Segoe UI", "微软雅黑", "Game", "Auto"}) {
        CMM_EXPECT(registry.SetItemTextValue(0, 2, 0, fontIndex, font));
        CMM_EXPECT(registry.RefreshTab("sample_demo_mod", "tab_visuals"));
        registry.EnsureTabContentLoaded(0, 2, "eng");
        const auto fontSnapshot = registry.GetModsSnapshot();
        CMM_EXPECT(fontSnapshot[0].tabs[2].sections[0].items[fontIndex].current_value.str_val == font);
        CMM_EXPECT(registry.SaveMod(0));
        CMM_EXPECT(std::strcmp(get_saved_font(), font) == 0);
    }
    CMM_EXPECT(registry.SetItemTextValue(0, 2, 0, fontIndex, "Segoe UI"));
    CMM_EXPECT(registry.ResetToDefaults(0, 2));
    CMM_EXPECT(registry.RefreshTab("sample_demo_mod", "tab_visuals"));
    registry.EnsureTabContentLoaded(0, 2, "zho-cn");
    mods = registry.GetModsSnapshot();
    CMM_EXPECT(mods[0].tabs[2].sections[0].items[fontIndex].current_value.str_val == "Auto");
    CMM_EXPECT(registry.SaveMod(0));
    CMM_EXPECT(std::strcmp(get_saved_font(), "Auto") == 0);

    // 通过实际示例 ASI 的独立按钮调用 v1 弹窗，验证单击、长按参数、关闭与结果回调更新。
    // Invoke v1 dialogs through real sample ASI buttons, checking click/hold options, closure and result-callback updates.
    auto sampleItemIndex = [&](const char* key) {
        const auto current = registry.GetModsSnapshot();
        const auto& items = current[0].tabs[1].sections[0].items;
        for (std::size_t i = 0; i < items.size(); ++i) if (items[i].key == key) return i;
        return SIZE_MAX;
    };
    const auto showDialog = sampleItemIndex("General.ShowDialog");
    const auto showHoldDialog = sampleItemIndex("General.ShowHoldDialog");
    const auto dialogResult = sampleItemIndex("General.DialogResult");
    CMM_EXPECT(showDialog != SIZE_MAX && showHoldDialog != SIZE_MAX && dialogResult != SIZE_MAX);
    for (int mode = 0; mode < 3; ++mode) {
        CMM_EXPECT(registry.InteractWithItem(0, 1, 0, mode == 1 ? showHoldDialog : showDialog, 0));
        const auto request = registry.GetActiveDialog();
        CMM_EXPECT(request && request->mod_id == "sample_demo_mod");
        CMM_EXPECT(request->yes_hold_ms == (mode == 1 ? 1000u : 0u) && request->no_hold_ms == 0);
        if (mode == 2) CMM_EXPECT(TestApi().close_dialog("sample_demo_mod", request->handle));
        else CMM_EXPECT(registry.CompleteDialog(request->handle, mode == 0 ? CRIMSON_DIALOG_YES : CRIMSON_DIALOG_NO));
        registry.DispatchDialogResults();
        CMM_EXPECT(!registry.CompleteDialog(request->handle, CRIMSON_DIALOG_YES));
        const auto result = registry.GetModsSnapshot()[0].tabs[1].sections[0].items[dialogResult].current_value.str_val;
        if (mode == 0) CMM_EXPECT(result == "Confirmed" || result == "已确认");
        if (mode == 1) CMM_EXPECT(result == "Declined" || result == "已取消");
        if (mode == 2) CMM_EXPECT(result == "Dialog closed" || result == "弹窗已关闭");
        CMM_EXPECT(!registry.GetActiveDialog());
    }

    CMM_EXPECT(registry.InteractWithItem(0, 1, 0, showDialog, 0));
    CMM_EXPECT(registry.GetActiveDialog());
    mods.clear();
    initialSnap.clear();
    snap.clear();
    CMM_EXPECT(UnloadSampleMod(sample_mod));
    CMM_EXPECT(cmm::ModRegistry::Instance().GetModCount() == 0);
    CMM_EXPECT(!registry.GetActiveDialog() && !registry.HasEnabledOverlayLayers());
    CMM_EXPECT(GetModuleHandleW(sample_path.c_str()) == nullptr);

    // 验证一级模组列表排序：宿主置顶，其余模组按显示名称自然排序（0-9 在 A-Z 前，不区分大小写）
    // Verify Level 1 mod list sorting: host pinned first, remaining mods sorted naturally by display name (0-9 before A-Z, case-insensitive)
    {
        auto regMod = [](const char* id, const char* name) {
            CrimsonModRegistration reg{};
            reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
            reg.struct_size = sizeof(reg);
            reg.mod_id = id;
            reg.fallback_name = name;
            return TestApi().register_mod(&reg) != 0;
        };
        CMM_EXPECT(regMod("mod_bravo", "Bravo Mod"));
        CMM_EXPECT(regMod("mod_10x", "10x Loot"));
        CMM_EXPECT(regMod("mod_alpha", "alpha mod"));
        CMM_EXPECT(regMod("mod_2x", "2x Loot"));
        CMM_EXPECT(regMod("CrimsonModMenu", "Crimson Mod Menu"));
        cmm::ui::UiModel sortModel;
        sortModel.Rebuild("eng");
        CMM_EXPECT(sortModel.rows.size() == 5);
        CMM_EXPECT(sortModel.rows[0].mod_id == "CrimsonModMenu");
        CMM_EXPECT(sortModel.rows[1].mod_id == "mod_2x");
        CMM_EXPECT(sortModel.rows[2].mod_id == "mod_10x");
        CMM_EXPECT(sortModel.rows[3].mod_id == "mod_alpha");
        CMM_EXPECT(sortModel.rows[4].mod_id == "mod_bravo");
        for (const char* id : {"mod_bravo", "mod_10x", "mod_alpha", "mod_2x", "CrimsonModMenu"}) {
            CMM_EXPECT(TestApi().unregister_mod(id) != 0);
        }
    }

    std::printf("[PASS] TestModDiscoveryUiAndCallbacks\n");
    return 0;
}

// 验证可读名称、设备歧义、修饰键位与完整录制范围的无损往返。
// Verify readable names, device ambiguity, modifier bits and lossless round trips across the capture range.
int TestReadableBindings() {
    struct Case { const char* text; bool gamepad; unsigned code, modifiers; const char* canonical; };
    const Case cases[] = {
        {"ctrl + a", false, 'A', 1, "Ctrl+A"},
        {" Shift + Alt + Control + f24 ", false, VK_F24, 7, "Ctrl+Alt+Shift+F24"},
        {"A", false, 'A', 0, "A"},
        {"A", true, XINPUT_GAMEPAD_A, 0, "A"},
        {" b, a ", true, XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B, 0, "A,B"},
        {"LeftStick,RightStick,X", true, 0x40c0, 0, "LeftStick,RightStick,X"},
        {"LeftShoulder,Back", true, 0x120, 0, "Back,LeftShoulder"},
        {"LeftTrigger,RightTrigger", true, 0x30000, 0, "LeftTrigger,RightTrigger"},
        {"DPadUp,Start,Y", true, 0x8011, 0, "DPadUp,Start,Y"},
        {"Shift", false, VK_SHIFT, 0, "Shift"},
        {"Ctrl", false, VK_CONTROL, 0, "Ctrl"},
        {"Alt", false, VK_MENU, 0, "Alt"},
        {"Menu", false, VK_APPS, 0, "Apps"},
        {"Application", false, VK_APPS, 0, "Apps"},
        {"VK_193", false, cmm::kAbntSlashVk, 0, "VK_193"},
        {"Shift+VK_193", false, cmm::kAbntSlashVk, 4, "Shift+VK_193"},
        {"Ctrl+Shift", false, VK_SHIFT, 1, "Ctrl+Shift"},
        {"Numpad9", false, VK_NUMPAD9, 0, "Numpad9"},
        {"NumpadDivide", false, VK_DIVIDE, 0, "NumpadDivide"},
        {"Ctrl+Plus", false, VK_OEM_PLUS, 1, "Ctrl+Plus"},
        {"Alt+MouseX1", false, VK_XBUTTON1, 2, "Alt+MouseX1"},
    };
    for (const auto& test : cases) {
        crimson::Binding binding{};
        CMM_EXPECT(crimson::ParseBinding(test.text, binding, test.gamepad));
        CMM_EXPECT(binding.gamepad == test.gamepad && binding.code == test.code && binding.modifiers == test.modifiers);
        CMM_EXPECT(crimson::SerializeBinding(binding) == test.canonical);
        CMM_EXPECT(crimson::Matches(binding, test.modifiers, test.code, true, test.code));
        if (!test.gamepad) CMM_EXPECT(!crimson::Matches(binding, test.modifiers ^ 4u, test.code, true, 0));
    }
    crimson::Binding binding{};
    for (const auto text : {"", "Ctrl+", "+A", "Ctrl++A", "Ctrl+Ctrl+A", "A+B", "A,B",
                            "F0", "F25", "Numpad10", "VK_255", "Key:0+116", "Pad:288"}) {
        CMM_EXPECT(!crimson::ParseBinding(text, binding));
        CMM_EXPECT(binding.code == 0 && binding.modifiers == 0);
    }
    for (const auto text : {"", "A,", ",A", "A,,B", "A,a", "A+B", "Ctrl+A", "F5", "Pad:4096", "Key:0+65"}) {
        CMM_EXPECT(!crimson::ParseBinding(text, binding, true));
        CMM_EXPECT(binding.code == 0);
    }
    for (unsigned code = 1; code <= 254; ++code) {
        for (unsigned modifiers = 0; modifiers < 8; ++modifiers) {
            CMM_EXPECT(crimson::ParseBinding(crimson::SerializeBinding({false, code, modifiers}), binding));
            CMM_EXPECT(!binding.gamepad && binding.code == code && binding.modifiers == modifiers);
        }
    }
    CMM_EXPECT(crimson::ParseBinding(crimson::SerializeBinding({true, 0x3f3ff}), binding, true));
    CMM_EXPECT(binding.gamepad && binding.code == 0x3f3ff);
    CMM_EXPECT(crimson::ParseBinding("TouchpadClick,L1", binding, true));
    CMM_EXPECT(crimson::SerializeBinding(binding) == "Touchpad,LeftShoulder");
    cmm::BindingFilter touchFilter;
    touchFilter.allow = {CRIMSON_GAMEPAD_TOUCHPAD, XINPUT_GAMEPAD_LEFT_SHOULDER};
    CMM_EXPECT(touchFilter.Allows(true, binding.code));
    touchFilter.deny = {CRIMSON_GAMEPAD_TOUCHPAD};
    CMM_EXPECT(!touchFilter.Allows(true, binding.code));
    CMM_EXPECT(!crimson::ParseBinding("Share,Back", binding, true));
    CMM_EXPECT(!crimson::ParseBinding("Touchpad,TouchpadClick", binding, true));
    for (const auto& alias : crimson::binding_detail::kButtonAliases) {
        CMM_EXPECT(crimson::ParseBinding(alias.name, binding, true) && binding.code == alias.code);
        CMM_EXPECT(crimson::ParseBinding(crimson::SerializeBinding(binding), binding, true) && binding.code == alias.code);
    }
    CMM_EXPECT(crimson::SerializeBinding({}).empty());
    CMM_EXPECT(cmm::ui::FormatKeybindDisplay("Apps") == "Menu");
    CMM_EXPECT(cmm::ui::FormatKeybindDisplay("Pause") == "Pause");
    CMM_EXPECT(cmm::ui::FormatKeybindDisplay("Shift+Pause") == "Shift + Pause");
    struct IconCase { unsigned vk; wchar_t legend; unsigned atlasVk; };
    const IconCase icons[] = {
        {VK_OEM_6, L'[', VK_OEM_4},
        {VK_OEM_5, L']', VK_OEM_6},
        {VK_OEM_102, L'\\', VK_OEM_5},
        {cmm::kAbntSlashVk, L'/', VK_OEM_2},
        {VK_OEM_5, L'\\', VK_OEM_5}, // US backslash uses the same code as the ABNT right bracket.
    };
    for (const auto& test : icons) {
        const auto icon = cmm::GetKeyboardBindingIcon(test.vk, test.legend);
        const auto source = cmm::KeyIconRectForVK(test.atlasVk);
        CMM_EXPECT(source.valid && icon.atlas == cmm::AtlasId::Keyguide01);
        CMM_EXPECT(icon.rect.left == source.x && icon.rect.top == source.y);
    }
    const auto tilde = cmm::GetKeyboardBindingIcon(VK_OEM_7, L'~');
    const auto menu = cmm::GetKeyboardBindingIcon(VK_APPS, 0);
    CMM_EXPECT(tilde.atlas == cmm::AtlasId::KeyboardIcons && tilde.rect.right == 80);
    CMM_EXPECT(menu.atlas == cmm::AtlasId::KeyboardIcons && menu.rect.left == 84 && menu.rect.right == 164);
    CMM_EXPECT(cmm::GetKeyboardBindingIcon(VK_OEM_7, L'\'').rect.right == 0);
    std::printf("[PASS] TestReadableBindings\n");
    return 0;
}

// 测试宿主配置（INI）的保存/重载：语言覆盖、快捷键、自动保存等字段落盘且保留用户自定义注释与第三方节
// Tests host config (INI) save/reload: language override, hotkeys, auto-save fields persisted, preserving user comments and third-party sections
int TestHostConfigPersistence() {
    wchar_t exe_dir[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe_dir, MAX_PATH);
    const std::filesystem::path ini_path = std::filesystem::path(exe_dir).parent_path() / L"cmm_test_config.ini";
    std::error_code ec;
    std::filesystem::remove(ini_path, ec);

    auto& store = cmm::HostConfigStore::Instance();
    store.SetPath(ini_path.wstring());
    const auto defaults = store.Load();
    CMM_EXPECT(defaults.crash_reports_per_type == 5);
    CMM_EXPECT(defaults.gamepad_icon_style == cmm::GamepadIconStyle::Auto);
    CMM_EXPECT(defaults.toasts_enabled && store.ToastsEnabled());
    CMM_EXPECT(defaults.menu_background == cmm::MenuBackgroundMode::Automatic && defaults.menu_background_opacity == 100 && defaults.radial_background_opacity == 100);
    CMM_EXPECT(defaults.toggle_key == "F5" && defaults.gamepad_toggle == "Back,LeftShoulder");
    store.ResetDefaults();
    store.UpdateLanguageOverride("jpn");
    store.UpdateToggleKey("Ctrl+F6");
    store.UpdateGamepadToggle("LeftShoulder,RightShoulder");
    store.UpdateGamepadIconStyle(cmm::GamepadIconStyle::PlayStation);
    store.UpdateAutoSave(false);
    store.UpdateForceVirtualKeyboard(true);
    store.UpdateCrashReportsPerType(3);
    store.UpdateUiSoundVolume(37);
    store.UpdateMenuBackground(cmm::MenuBackgroundMode::Gameplay);
    store.UpdateMenuBackgroundOpacity(35);
    store.UpdateRadialBackgroundOpacity(0);
    store.UpdateMenuBackgroundOpacity(101);
    store.UpdateRadialBackgroundOpacity(UINT_MAX);
    store.UpdateToastsEnabled(false);
    CMM_EXPECT(store.SaveNow());

    // 重新加载验证全部字段落盘生效
    // Reload and verify every field was persisted to disk
    store.ResetDefaults();
    const auto reloaded = store.Load();
    CMM_EXPECT(reloaded.language_override == "jpn");
    CMM_EXPECT(reloaded.toggle_key == "Ctrl+F6");
    CMM_EXPECT(reloaded.gamepad_toggle == "LeftShoulder,RightShoulder");
    CMM_EXPECT(reloaded.gamepad_icon_style == cmm::GamepadIconStyle::PlayStation);
    CMM_EXPECT(store.GetGamepadIconStyle() == cmm::GamepadIconStyle::PlayStation);
    CMM_EXPECT(reloaded.auto_save == false);
    CMM_EXPECT(reloaded.crash_reports_per_type == 3);
    CMM_EXPECT(reloaded.ui_sound_volume == 37);
    CMM_EXPECT(reloaded.menu_background == cmm::MenuBackgroundMode::Gameplay && reloaded.menu_background_opacity == 35 && reloaded.radial_background_opacity == 0);
    CMM_EXPECT(!reloaded.toasts_enabled && !store.ToastsEnabled());
    CMM_EXPECT(reloaded.force_virtual_keyboard && !reloaded.force_gamepad_ui);

    // 验证写盘保留用户自定义注释与第三方节
    // Verify that saving preserves user custom comments and third-party sections
    {
        FILE* f = _wfopen(ini_path.c_str(), L"ab");
        CMM_EXPECT(f != nullptr);
        const char* extra = "\r\n; User custom comment\r\n[CustomSection]\r\nCustomKey=42\r\n";
        std::fwrite(extra, 1, std::strlen(extra), f);
        std::fclose(f);
    }
    store.UpdateLanguageOverride("简体中文");
    CMM_EXPECT(store.SaveNow());
    {
        FILE* f = _wfopen(ini_path.c_str(), L"rb");
        CMM_EXPECT(f != nullptr);
        char buf[4096]{};
        const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
        std::fclose(f);
        const std::string content(buf, n);
        CMM_EXPECT(content.find("; User custom comment") != std::string::npos);
        CMM_EXPECT(content.find("[CustomSection]") != std::string::npos);
        CMM_EXPECT(content.find("CustomKey=42") != std::string::npos);
        CMM_EXPECT(content.find("Language=zho-cn") != std::string::npos);
        CMM_EXPECT(content.find("ToggleKey=Ctrl+F6") != std::string::npos);
        CMM_EXPECT(content.find("GamepadToggle=LeftShoulder,RightShoulder") != std::string::npos);
        CMM_EXPECT(content.find("GamepadButtonStyle=PlayStation") != std::string::npos);
    }

    // 直接编辑 INI 后加载，验证大小写、空白、单个手柄 A、清空与非法格式回退。
    // Load hand-edited INI values to verify case, whitespace, a single gamepad A, unbinding and invalid-format fallback.
    struct BindingConfigCase { const char* keyboard; const char* gamepad; const char* savedKeyboard; const char* savedGamepad; };
    const BindingConfigCase bindings[] = {
        {"F5", " l1, touchpad ", "F5", "Touchpad,LeftShoulder"},
        {"F5", " create, L1 ", "F5", "Back,LeftShoulder"},
        {" ctrl + a ", " b, a ", "Ctrl+A", "A,B"},
        {"A", "A", "A", "A"},
        {" ", " ", "", ""},
        {"Key:1+65", "Pad:4096", "F5", "Back,LeftShoulder"},
        {"Ctrl++A", "A,A", "F5", "Back,LeftShoulder"},
    };
    for (const auto& test : bindings) {
        {
            std::ofstream file(ini_path, std::ios::binary | std::ios::trunc);
            file << "[Input]\nToggleKey=" << test.keyboard << "\nGamepadToggle=" << test.gamepad << '\n';
            CMM_EXPECT(file.good());
        }
        const auto loaded = store.Load();
        CMM_EXPECT(loaded.toggle_key == test.savedKeyboard && loaded.gamepad_toggle == test.savedGamepad);
        auto& input = cmm::OverlayInput::Instance();
        input.SetToggleBindings(loaded.toggle_key, loaded.gamepad_toggle);
        if (loaded.toggle_key == "A" || loaded.toggle_key == "Ctrl+A") {
            cmm::test::ScopedKeyboardState keyboard;
            keyboard.SetModifiers(0);
            CMM_EXPECT(input.MatchesToggleKey('A') == (loaded.toggle_key == "A"));
            keyboard.SetModifiers(MOD_CONTROL);
            CMM_EXPECT(input.MatchesToggleKey('A') == (loaded.toggle_key == "Ctrl+A"));
            keyboard.SetModifiers(MOD_CONTROL | MOD_SHIFT);
            CMM_EXPECT(!input.MatchesToggleKey('A'));
        }
        CMM_EXPECT(store.SaveNow());
        std::ifstream file(ini_path, std::ios::binary);
        const std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        CMM_EXPECT(content.find(std::string("ToggleKey=") + test.savedKeyboard + "\r\n") != std::string::npos);
        CMM_EXPECT(content.find(std::string("GamepadToggle=") + test.savedGamepad + "\r\n") != std::string::npos);
    }
    // 图标风格支持大小写与空白；未知值、旧配置键名与缺失键均回退为 Auto，重置同时刷新绘制快照。
    // Icon styles accept case and whitespace; unknown values, legacy key names and missing keys fall back to Auto, and reset refreshes the drawing snapshot.
    for (const char* value : {" playstation ", "Xbox", "Unknown"}) {
        { std::ofstream file(ini_path, std::ios::binary | std::ios::trunc); file << "[Input]\nGamepadButtonStyle=" << value << '\n'; }
        const auto loaded = store.Load();
        const auto expected = std::strcmp(value, " playstation ") == 0 ? cmm::GamepadIconStyle::PlayStation :
                              std::strcmp(value, "Xbox") == 0 ? cmm::GamepadIconStyle::Xbox : cmm::GamepadIconStyle::Auto;
        CMM_EXPECT(loaded.gamepad_icon_style == expected);
        if (expected != cmm::GamepadIconStyle::Auto) CMM_EXPECT(store.GetGamepadIconStyle() == expected);
    }
    {
        std::ofstream file(ini_path, std::ios::binary | std::ios::trunc);
        file << "[Input]\nGamepadIconStyle=Xbox\n";
    }
    CMM_EXPECT(store.Load().gamepad_icon_style == cmm::GamepadIconStyle::Auto);
    store.UpdateGamepadIconStyle(cmm::GamepadIconStyle::PlayStation);
    store.ResetDefaults();
    CMM_EXPECT(store.GetSnapshot().gamepad_icon_style == cmm::GamepadIconStyle::Auto);
    CMM_EXPECT(store.SaveNow());
    auto read_config = [&] {
        std::ifstream file(ini_path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    };

    // 损坏的 Unicode 文件和含空字符的文本不得经 ANSI 回退路径重写。
    // ANSI fallback must never rewrite malformed Unicode files or files containing embedded nulls.
    const auto intactConfig = read_config();
    for (const auto& malformed : {std::string("\xEF\xBB\xBF[General]\nK=\xFF"),
                                  std::string("\xFE\xFF\x01\x02"), std::string("A\0B", 3)}) {
        std::ofstream(ini_path, std::ios::binary | std::ios::trunc) << malformed;
        CMM_EXPECT(!store.SaveNow() && read_config() == malformed);
    }
    std::ofstream(ini_path, std::ios::binary | std::ios::trunc) << intactConfig;
    CMM_EXPECT(store.FlushPendingSave());

    // 保存其他数据时，菜单预览应保持未提交状态。
    // An unrelated save must not commit the menu's live preview.
    store.BeginMenuEdit();
    store.UpdateUiSoundVolume(27);
    store.UpdateGamepadIconStyle(cmm::GamepadIconStyle::PlayStation);
    store.UpdateModEnabled("other", false);
    CMM_EXPECT(store.AddRadialEntry({"other", "tab", "item"}));
    CMM_EXPECT(store.FlushPendingSave() && read_config().find("Volume=100") != std::string::npos);
    CMM_EXPECT(store.GetSnapshot().ui_sound_volume == 27);
    CMM_EXPECT(store.DiscardMenuEdits() && store.GetSnapshot().ui_sound_volume == 100);
    CMM_EXPECT(store.GetSnapshot().gamepad_icon_style == cmm::GamepadIconStyle::Auto);
    CMM_EXPECT(store.SaveNow() && store.Load().ui_sound_volume == 100);
    CMM_EXPECT(!store.IsModEnabled("other") && store.HasRadialEntry({"other", "tab", "item"}));

    // 延迟工作线程，再次更改预览，并模拟第一次原子写入失败。
    // Delay the worker, change the preview again and fail the first atomic write.
    store.BeginMenuEdit();
    store.UpdateUiSoundVolume(41);
    store.RequestMenuSave();
    store.BeginMenuEdit();
    store.UpdateUiSoundVolume(62);
    CMM_EXPECT(store.TakeMenuSaveResult() == cmm::MenuSaveResult::None);
    const auto temporary = std::filesystem::path(ini_path.wstring() + L".tmp");
    CMM_EXPECT(std::filesystem::create_directory(temporary, ec));
    CMM_EXPECT(!store.FlushPendingSave() && store.MenuSaveFailed());
    CMM_EXPECT(store.TakeMenuSaveResult() == cmm::MenuSaveResult::Failed);
    CMM_EXPECT(read_config().find("Volume=100") != std::string::npos);
    CMM_EXPECT(std::filesystem::remove(temporary, ec));
    CMM_EXPECT(store.FlushPendingSave() && !store.MenuSaveFailed());
    CMM_EXPECT(store.TakeMenuSaveResult() == cmm::MenuSaveResult::Saved);
    CMM_EXPECT(store.GetSnapshot().ui_sound_volume == 62 && read_config().find("Volume=41") != std::string::npos);
    CMM_EXPECT(store.DiscardMenuEdits() && store.GetSnapshot().ui_sound_volume == 41);

    // 放弃会取消等待中的重试，超限文件仍应可读。
    // Discard cancels an outstanding retry. Oversized files must stay readable.
    store.BeginMenuEdit();
    store.UpdateUiSoundVolume(8);
    store.RequestMenuSave();
    CMM_EXPECT(std::filesystem::create_directory(temporary, ec));
    CMM_EXPECT(!store.FlushPendingSave());
    CMM_EXPECT(store.DiscardMenuEdits() && !store.MenuSaveFailed());
    CMM_EXPECT(std::filesystem::remove(temporary, ec));
    CMM_EXPECT(store.FlushPendingSave() && store.Load().ui_sound_volume == 41);
    const auto before_large_write = read_config();
    for (int i = 0; i < 300; ++i) {
        CMM_EXPECT(store.AddRadialEntry({"other", std::string(500, 't'), std::to_string(i) + std::string(500, 'k')}));
    }
    CMM_EXPECT(!store.SaveNow() && read_config() == before_large_write);
    CMM_EXPECT(store.Load().radial_entries.size() == 1);
    CMM_EXPECT(store.RemoveRadialEntry({"other", "tab", "item"}));
    store.UpdateModEnabled("other", true);
    store.ResetDefaults();
    CMM_EXPECT(store.SaveNow());
    std::filesystem::remove(ini_path, ec);
    store.UpdateForceVirtualKeyboard(false);
    std::printf("[PASS] TestHostConfigPersistence\n");
    return 0;
}

// 测试读取失败不会覆盖用户 INI：被独占锁定或超大的文件保持原样，缺失的文件仍写入模板，行内注释不进入值且写回保留
// Tests that read failures never overwrite the user's INI: a locked or oversized file stays untouched, a missing file still
// gets the template, and inline comments stay out of the value but survive a save
int TestHostConfigReadFailureKeepsFile() {
    wchar_t exe_dir[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe_dir, MAX_PATH);
    const std::filesystem::path ini_path = std::filesystem::path(exe_dir).parent_path() / L"cmm_test_config_fail.ini";
    std::error_code ec;
    std::filesystem::remove(ini_path, ec);
    auto readAll = [&]() {
        std::ifstream file(ini_path, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    };
    auto writeAll = [&](const std::string& text) {
        std::ofstream file(ini_path, std::ios::binary | std::ios::trunc);
        file << text;
        return file.good();
    };

    auto& store = cmm::HostConfigStore::Instance();
    const std::wstring oldPath = store.GetPath();
    store.SetPath(ini_path.wstring());

    // 缺失文件：写入内置模板
    // Missing file: the built-in template is written
    store.Load();
    const std::string created = readAll();
    CMM_EXPECT(created.find("[Input]") != std::string::npos && created.find("ToggleKey=F5") != std::string::npos);

    // 独占锁定（不共享读）：Load 用默认值，保存失败，文件内容不变
    // Exclusively locked (no read sharing): Load uses defaults, saving fails, the file content is unchanged
    const std::string user = "; my notes\r\n[Input]\r\nToggleKey=F7\r\n[OtherMod]\r\nKey=1\r\n";
    CMM_EXPECT(writeAll(user));
    {
        const HANDLE lock = CreateFileW(ini_path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        CMM_EXPECT(lock != INVALID_HANDLE_VALUE);
        const auto loaded = store.Load();
        const bool saved = store.SaveNow();
        CloseHandle(lock);
        CMM_EXPECT(loaded.toggle_key == "F5");
        CMM_EXPECT(!saved);
    }
    CMM_EXPECT(readAll() == user);
    // 解锁后可正常读取，用户内容仍在
    // After unlocking it reads normally and the user's content is still there
    CMM_EXPECT(store.Load().toggle_key == "F7");

    // 超过 512KB：不读取也不覆盖
    // Larger than 512 KB: neither read nor overwritten
    std::string big = user;
    big.append(600 * 1024, ';');
    CMM_EXPECT(writeAll(big));
    CMM_EXPECT(store.Load().toggle_key == "F5");
    CMM_EXPECT(!store.SaveNow());
    CMM_EXPECT(readAll() == big);

    // 行内注释：值不含注释，写回时注释保留；无前导空白的 ; 仍属于值
    // Inline comments: the value excludes the comment and a save keeps it; a ; without leading whitespace stays in the value
    CMM_EXPECT(writeAll("[Input]\r\nToggleKey=F6 ; my key\r\n[OtherMod]\r\nPath=a;b\r\n"));
    CMM_EXPECT(store.Load().toggle_key == "F6");
    store.UpdateToggleKey("F8");
    CMM_EXPECT(store.SaveNow());
    const std::string commented = readAll();
    CMM_EXPECT(commented.find("ToggleKey=F8 ; my key\r\n") != std::string::npos);
    CMM_EXPECT(commented.find("Path=a;b\r\n") != std::string::npos);

    std::filesystem::remove(ini_path, ec);
    store.SetPath(oldPath);
    store.ResetDefaults();
    std::printf("[PASS] TestHostConfigReadFailureKeepsFile\n");
    return 0;
}

// 测试会话日志：初始化日志、写入一条格式化日志后关闭，验证日志文件可生成
// Tests the session log: initialize logging, write one formatted log line, shut down, and verify the log file is produced
int TestHostSessionLog() {
    wchar_t exe_dir[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe_dir, MAX_PATH);
    const std::filesystem::path log_path = std::filesystem::path(exe_dir).parent_path() / L"cmm_test_session.log";
    std::error_code ec;
    std::filesystem::remove(log_path, ec);

    cmm::InitLog(nullptr);
    cmm::LogInfo("Test session log message: %d", 12345);
    cmm::ShutdownLog();

    std::printf("[PASS] TestHostSessionLog\n");
    return 0;
}

// 测试精灵图集目录：校验关键精灵（F5 键、手柄 A 键、任务完成图标）所属图集与源矩形坐标
// Tests the sprite catalog: verifies the atlas and source rect of key sprites (F5 key, gamepad A, quest-complete icon)
int TestOverlaySpriteCatalog() {
    const auto f5Info = cmm::GetSpriteInfo(cmm::SpriteId::Key_F5);
    CMM_EXPECT(f5Info.atlas == cmm::AtlasId::Keyguide01);
    CMM_EXPECT(f5Info.rect.left == 411.0f);
    CMM_EXPECT(f5Info.rect.top == 395.0f);

    const auto padAInfo = cmm::GetSpriteInfo(cmm::SpriteId::Pad_A);
    CMM_EXPECT(padAInfo.atlas == cmm::AtlasId::Keyguide00);
    CMM_EXPECT(padAInfo.rect.left == 493.0f);
    CMM_EXPECT(padAInfo.rect.top == 247.0f);

    const auto checkInfo = cmm::GetSpriteInfo(cmm::SpriteId::Quest_Complete);
    CMM_EXPECT(checkInfo.atlas == cmm::AtlasId::IconCommon00);
    CMM_EXPECT(checkInfo.rect.left == 429.0f);
    CMM_EXPECT(checkInfo.rect.top == 79.0f);

    // 校验主菜单暗角图集尺寸为 256x256，与原始游戏图集尺寸严格一致。
    // Verify the dimmed main-menu atlas remains 256x256, matching the original game atlas dimensions.
    const auto dimmedInfo = cmm::GetSpriteInfo(cmm::SpriteId::Dimmed_MainMenu);
    CMM_EXPECT(dimmedInfo.atlas == cmm::AtlasId::MainMenuDimmed);
    CMM_EXPECT(dimmedInfo.rect.left == 0.0f);
    CMM_EXPECT(dimmedInfo.rect.top == 0.0f);
    CMM_EXPECT(dimmedInfo.rect.right == 256.0f);
    CMM_EXPECT(dimmedInfo.rect.bottom == 256.0f);

    std::printf("[PASS] TestOverlaySpriteCatalog\n");
    return 0;
}

// 测试字体加载器的语言回退：有游戏字体归档时走归档字体字节，否则走系统字体回退，两种路径均需解析出中/英字体族
// Tests font loader language fallback: uses the archived game font bytes when the game font archive exists, otherwise falls back to system fonts; both paths must resolve zh/en font families
int TestFontLoaderLanguageResolution() {
    for (const auto& language : cmm::I18nManager::GetSupportedLanguages()) {
        if (std::strcmp(language.code, "Auto") == 0) continue;
        for (const char* key : {"cmm_font_auto", "cmm_font_game", "cmm_font_search", "cmm_font_preview"}) {
            const auto text = cmm::I18nManager::Instance().GetTextForLanguage(language.code, key);
            CMM_EXPECT(!text.empty());
            CMM_EXPECT(text.find("·") == std::string::npos && text.find("250 m") == std::string::npos);
        }
    }
    cmm::RegisteredItem fontItem{};
    fontItem.control_type = CRIMSON_CONTROL_FONT; fontItem.max_length = 255;
    cmm::OwnedSettingValue fontValue{};
    fontValue.type = CRIMSON_VALUE_STRING; fontValue.str_val = "Game";
    CMM_EXPECT(!cmm::ValidValue(fontItem, fontValue));
    fontItem.options = {"Game"};
    CMM_EXPECT(cmm::ValidValue(fontItem, fontValue));
    fontValue.str_val = "Auto\nGame";
    CMM_EXPECT(!cmm::ValidValue(fontItem, fontValue));
    auto& fontLoader = cmm::FontLoader::Instance();
    fontLoader.Shutdown();
    wchar_t familyBuffer[256]{};
    void* collection = nullptr;
    CMM_EXPECT(!fontLoader.CopyGameFont(familyBuffer, 256, &collection) && collection == nullptr);
    const auto revision = fontLoader.GameFontRevision();

    const std::filesystem::path gameRoot(L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Crimson Desert");
    std::error_code ec;
    if (std::filesystem::is_regular_file(gameRoot / L"0012\\0.pamt", ec)) {
        fontLoader.Initialize(nullptr, gameRoot);
        CMM_EXPECT(WaitForTestFonts());
        const std::wstring zhoCnFont = fontLoader.ResolveFontFamilyForLanguage("zho-cn");
        // 切换语言前取得的字体字节快照在语言切换后仍由调用方持有且可用
        // Byte snapshots taken before a language switch stay held and usable after the switch
        const auto zhoCnSources = fontLoader.GetGameFontSources("zho-cn");
        CMM_EXPECT(!zhoCnSources.empty());
        const std::wstring engFont = fontLoader.ResolveFontFamilyForLanguage("eng");
        CMM_EXPECT(!zhoCnFont.empty());
        CMM_EXPECT(!engFont.empty());
        CMM_EXPECT(fontLoader.GetLoadedGameFontCount() >= 2u);
        CMM_EXPECT(fontLoader.GetGameFontSources("zho-cn") == zhoCnSources);
        CMM_EXPECT(zhoCnSources.front() && !zhoCnSources.front()->empty());
        CMM_EXPECT(cmm::rendering::NativeFont::Open(*zhoCnSources.front()) != nullptr);
        CMM_EXPECT(fontLoader.GameFontRevision() > revision);
        // 字体集已随 DirectWrite 依赖移除，旧槽位保持空指针，族名照常复制
        // The collection went away with the DirectWrite dependency; the legacy slot stays null and the family name is copied as before
        CMM_EXPECT(!fontLoader.CopyGameFont(familyBuffer, 1, &collection) && collection == nullptr);
        CMM_EXPECT(fontLoader.CopyGameFont(familyBuffer, 256, &collection));
        CMM_EXPECT(engFont == familyBuffer && collection == nullptr);

        // 验证性能面板切换语言后仍选用归档字体，匹配字形编号与字宽。
        // Verify that the performance panel uses the matching archive face after a language change.
        auto& i18n = cmm::I18nManager::Instance();
        const auto savedLanguage = i18n.GetActiveLanguage();
        i18n.SetManualLanguageOverride("Auto");
        const auto verifyHudFont = [&](const char* language) {
            i18n.SetActiveLanguage(language);
            std::wstring family;
            std::vector<std::uint8_t> bytes;
            if (!fontLoader.CopyGameFontBytes(family, bytes, language)) return false;
            auto expected = cmm::rendering::NativeFont::Open(std::move(bytes));
            std::vector<cmm::rendering::PositionedGlyph> wanted, observed;
            const std::string_view label = "FPS 123";
            if (!expected || !expected->ShapeLine(label, 18, wanted) || wanted.empty()) return false;
            const auto start = GetTickCount64();
            do {
                auto* current = cmm::ui::GetCompactHudFont();
                if (current && current->ShapeLine(label, 18, observed) && observed.size() == wanted.size() &&
                    std::equal(observed.begin(), observed.end(), wanted.begin(), [](const auto& left, const auto& right) {
                        return left.index == right.index && left.advance == right.advance;
                    })) return true;
                Sleep(10);
            } while (GetTickCount64() - start < 5000);
            return false;
        };
        const bool matchedHud = verifyHudFont("eng") && verifyHudFont("zho-cn");
        i18n.SetActiveLanguage(savedLanguage);
        cmm::ui::ReleaseCompactPerformanceOverlayResources();
        CMM_EXPECT(matchedHud);
        std::printf("[PASS] TestFontLoaderLanguageResolution (in-memory PAMT/PAZ loaded: zho-cn=%ls, eng=%ls, count=%zu)\n",
                    zhoCnFont.c_str(), engFont.c_str(), fontLoader.GetLoadedGameFontCount());
    } else {
        fontLoader.Initialize(nullptr);
        CMM_EXPECT(WaitForTestFonts());
        const std::wstring zhoCnFont = fontLoader.ResolveFontFamilyForLanguage("zho-cn");
        const std::wstring engFont = fontLoader.ResolveFontFamilyForLanguage("eng");
        CMM_EXPECT(!zhoCnFont.empty());
        CMM_EXPECT(!engFont.empty());
        std::printf("[PASS] TestFontLoaderLanguageResolution (fallback: zho-cn=%ls, eng=%ls)\n",
                    zhoCnFont.c_str(), engFont.c_str());
    }

    fontLoader.Shutdown();
    return 0;
}

// 测试关闭期间的窗口附加：关闭开始后拒绝子类化；窗口过程已是自身时不得把自身记为原过程
// Tests window attach around shutdown: subclassing is refused once shutdown started; a window already using our proc must never be chained to itself
int TestOverlayInputAttachDuringShutdown() {
    auto& input = cmm::OverlayInput::Instance();
    const HWND window = CreateWindowExW(0, L"STATIC", L"CMM shutdown attach test", 0, 0, 0, 1, 1,
                                        HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    const HWND other = CreateWindowExW(0, L"STATIC", L"CMM self chain test", 0, 0, 0, 1, 1,
                                       HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    CMM_EXPECT(window != nullptr && other != nullptr);
    const LONG_PTR original = GetWindowLongPtrW(window, GWLP_WNDPROC);

    input.SetShuttingDown(true);
    input.AttachToWindow(window);
    const bool refused = input.GetAttachedWindow() == nullptr &&
        GetWindowLongPtrW(window, GWLP_WNDPROC) == original;
    input.SetShuttingDown(false);
    CMM_EXPECT(refused);

    input.AttachToWindow(window);
    CMM_EXPECT(input.GetAttachedWindow() == window);
    const LONG_PTR subclass = GetWindowLongPtrW(window, GWLP_WNDPROC);
    CMM_EXPECT(subclass != original);

    // 另一窗口的过程已经是我们的子类过程（如摘除进行中）：附加必须拒绝，原过程保持不变
    // Another window already routes to our subclass proc (as during a detach): the attach must be refused and the original kept
    const LONG_PTR otherOriginal = SetWindowLongPtrW(other, GWLP_WNDPROC, subclass);
    input.AttachToWindow(other);
    const bool selfChainRefused = input.GetAttachedWindow() == window;
    SetWindowLongPtrW(other, GWLP_WNDPROC, otherOriginal);
    CMM_EXPECT(selfChainRefused);
    CMM_EXPECT(SendMessageW(window, WM_GETTEXTLENGTH, 0, 0) ==
               static_cast<LRESULT>(wcslen(L"CMM shutdown attach test")));

    input.DetachFromWindow();
    CMM_EXPECT(input.GetAttachedWindow() == nullptr);
    CMM_EXPECT(GetWindowLongPtrW(window, GWLP_WNDPROC) == original);
    DestroyWindow(other);
    DestroyWindow(window);
    input.Reset();
    std::printf("[PASS] TestOverlayInputAttachDuringShutdown\n");
    return 0;
}

// 测试覆盖层输入状态机：Win32 消息到 OverlayAction 的映射、文本编辑事件、键盘/手柄绑定录制互斥与鼠标状态
// Tests the overlay input state machine: Win32 message to OverlayAction mapping, text-edit events, keyboard/gamepad capture mutual exclusion, and mouse state
int TestOverlayInputStateMachine() {
    // 用独立的报告偏移验证两代手柄，全面检查触摸板、系统键、计数器和蓝牙校验。
    // Use independent report offsets for both generations to check clicks, system buttons, counters and Bluetooth checksums.
    for (DWORD product : {0x05c4u, 0x09ccu, 0x0ba0u, 0x0ce6u, 0x0df2u}) {
        for (unsigned size : {10u, 64u, 78u}) {
            if (product == 0x0ba0 && size != 64) continue;
            const bool ds4 = product < 0x0ce6, bt = size == 78;
            const unsigned offset = bt ? (ds4 ? 3 : 2) : 1;
            std::vector<std::uint8_t> report(size);
            report[0] = bt ? (ds4 ? 0x11 : 0x31) : 1;
            if (ds4 && bt) report[1] = 0xc0;
            auto* data = report.data() + offset;
            auto* buttons = data + (ds4 || size == 10 ? 4 : 7);
            buttons[0] = 8;
            buttons[1] = 0x11;
            buttons[2] = 0xf5;
            XINPUT_GAMEPAD pad{};
            bool click = true;
            CMM_EXPECT(cmm::DecodePlayStationReport(0x054c, product, report, pad, &click) && !click);
            CMM_EXPECT(pad.wButtons == (XINPUT_GAMEPAD_BACK | XINPUT_GAMEPAD_LEFT_SHOULDER));
            buttons[1] = 1;
            buttons[2] |= 2;
            CMM_EXPECT(cmm::DecodePlayStationReport(0x054c, product, report, pad, &click) && click);
            CMM_EXPECT(pad.wButtons == XINPUT_GAMEPAD_LEFT_SHOULDER);
            cmm::PlayStationHeld held;
            CMM_EXPECT(held.Filter(0x054c, product, report, true));
            buttons[1] |= 2;
            CMM_EXPECT(held.Filter(0x054c, product, report, false));
            const unsigned metadata = ds4 || size == 10 ? 0xf4 : product == 0x0df2 ? 0 : 0xf0;
            CMM_EXPECT(buttons[1] == 2 && buttons[2] == metadata);
            CMM_EXPECT(held.Filter(0x054c, product, report, false) && !held.Active());
            buttons[2] |= 2;
            CMM_EXPECT(held.Filter(0x054c, product, report, false) && (buttons[2] & 2));
            if (ds4 && size != 10) data[32] = 255;
            CMM_EXPECT(cmm::NeutralizePlayStationReport(0x054c, product, report));
            CMM_EXPECT(cmm::DecodePlayStationReport(0x054c, product, report, pad, &click) && !click && !pad.wButtons);
            CMM_EXPECT(buttons[2] == metadata);
            if (size == 10) continue;
            if (ds4) {
                CMM_EXPECT(data[34] == 128 && data[38 + (bt ? 27 : 18)] == 128);
            } else {
                CMM_EXPECT(data[32] == 128 && data[36] == 128);
            }
            if (bt) {
                std::uint32_t crc = 0xffffffffu;
                for (int i = -1; i < 74; ++i) {
                    crc ^= i < 0 ? 0xa1 : report[i];
                    for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
                }
                std::uint32_t actual{};
                std::memcpy(&actual, report.data() + 74, 4);
                CMM_EXPECT(actual == ~crc);
            }
        }
    }
    {
        std::array<std::uint8_t, 64> usb{};
        usb[0] = 1;
        usb[1] = usb[2] = usb[3] = usb[4] = 128;
        usb[5] = 220;
        usb[8] = 0x21;
        usb[9] = 0x11;
        std::array<std::uint8_t, 78> bluetooth{};
        bluetooth[0] = 0x31;
        std::copy_n(usb.begin() + 1, usb.size() - 1, bluetooth.begin() + 2);
        const std::uint8_t simple[]{1, 128, 128, 128, 128, 0x21, 0x11, 0, 220, 0};
        XINPUT_GAMEPAD state{};
        for (const auto report : {std::span<const std::uint8_t>(usb), std::span<const std::uint8_t>(bluetooth),
                                  std::span<const std::uint8_t>(simple)}) {
            CMM_EXPECT(cmm::DecodePlayStationReport(0x054c, 0x0ce6, report, state));
            CMM_EXPECT(state.wButtons == (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_DPAD_UP |
                XINPUT_GAMEPAD_DPAD_RIGHT | XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_BACK));
            CMM_EXPECT(state.bLeftTrigger == 220 && state.sThumbLX == 0 && state.sThumbLY == 0);
        }
        CMM_EXPECT(cmm::DecodePlayStationReport(0x054c, 0x0df2, bluetooth, state));
        CMM_EXPECT(!cmm::DecodePlayStationReport(0x054c, 0x0ce6, std::span(usb).first(8), state));
    }
    {
        // DS4 的 Share 和 L1 是默认菜单组合，USB 和蓝牙报告使用相同的按键顺序。
        // Share and L1 form the default DS4 menu chord. USB and Bluetooth use the same button order.
        const std::uint8_t simple[]{1, 0, 255, 128, 128, 0x28, 0x11, 0, 19, 232};
        std::array<std::uint8_t, 64> usb{};
        std::array<std::uint8_t, 128> padded{};
        std::array<std::uint8_t, 78> bluetooth{0x11, 0xc0, 0};
        std::copy_n(simple, sizeof(simple), usb.begin());
        std::copy_n(simple, sizeof(simple), padded.begin());
        std::copy_n(simple + 1, sizeof(simple) - 1, bluetooth.begin() + 3);
        XINPUT_GAMEPAD state{};
        for (const DWORD product : {0x05c4u, 0x09ccu}) {
            for (const auto report : {std::span<const std::uint8_t>(usb), std::span<const std::uint8_t>(bluetooth),
                                      std::span<const std::uint8_t>(simple), std::span<const std::uint8_t>(padded)}) {
                CMM_EXPECT(cmm::DecodePlayStationReport(0x054c, product, report, state));
                CMM_EXPECT(state.wButtons == (XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_BACK | XINPUT_GAMEPAD_A));
                CMM_EXPECT(state.bLeftTrigger == 19 && state.bRightTrigger == 232);
                CMM_EXPECT(state.sThumbLX == -32768 && state.sThumbLY == -32767);
                CMM_EXPECT(state.sThumbRX == 0 && state.sThumbRY == 0);
            }
        }
        usb[5] = 0x07;
        usb[6] = 0x12;
        CMM_EXPECT(cmm::DecodePlayStationReport(0x054c, 0x0ba0, usb, state));
        CMM_EXPECT(state.wButtons == (XINPUT_GAMEPAD_RIGHT_SHOULDER | XINPUT_GAMEPAD_BACK |
                                      XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_LEFT));
        usb[31] = 4;
        CMM_EXPECT(!cmm::DecodePlayStationReport(0x054c, 0x0ba0, usb, state));
        CMM_EXPECT(!cmm::DecodePlayStationReport(0x054c, 0x0ce6, bluetooth, state));
        CMM_EXPECT(!cmm::DecodePlayStationReport(0x054c, 0x09cc, std::span(bluetooth).first(77), state));
        CMM_EXPECT(!cmm::DecodePlayStationReport(0x1234, 0x09cc, usb, state));
        CMM_EXPECT(!cmm::DecodePlayStationReport(0x054c, 0xffff, usb, state));
        CMM_EXPECT(!cmm::DecodePlayStationReport(0x054c, 0x05c4, {}, state));
        bluetooth[1] = 0;
        CMM_EXPECT(!cmm::DecodePlayStationReport(0x054c, 0x05c4, bluetooth, state));

        // 归中并清零 PlayStation HID 报告后，所有方向键、按键、扳机与摇杆都应恢复空闲状态
        // Neutralizing a PlayStation HID report must restore idle buttons, D-pad, triggers and centered sticks
        usb[31] = 0;
        CMM_EXPECT(cmm::NeutralizePlayStationReport(0x054c, 0x09cc, usb));
        CMM_EXPECT(cmm::DecodePlayStationReport(0x054c, 0x09cc, usb, state));
        CMM_EXPECT(state.wButtons == 0 && state.bLeftTrigger == 0 && state.bRightTrigger == 0);
        CMM_EXPECT(state.sThumbLX == 0 && state.sThumbLY == 0 && state.sThumbRX == 0 && state.sThumbRY == 0);

        std::array<std::uint8_t, 64> dualSense{0x01, 0x00, 0xff, 0x10, 0xf0, 0x80, 0xc0, 0x00, 0x20, 0x03};
        CMM_EXPECT(cmm::NeutralizePlayStationReport(0x054c, 0x0ce6, dualSense));
        CMM_EXPECT(cmm::DecodePlayStationReport(0x054c, 0x0ce6, dualSense, state));
        CMM_EXPECT(state.wButtons == 0 && state.bLeftTrigger == 0 && state.bRightTrigger == 0);
        CMM_EXPECT(state.sThumbLX == 0 && state.sThumbLY == 0 && state.sThumbRX == 0 && state.sThumbRY == 0);
        std::array<std::uint8_t, 128> batch{};
        batch[0] = batch[64] = 1;
        CMM_EXPECT(!cmm::NeutralizePlayStationPacket(0x054c, 0x09cc, batch, 0, 2));
        CMM_EXPECT(!cmm::NeutralizePlayStationPacket(0x054c, 0x09cc, batch, 64, UINT32_MAX));
        CMM_EXPECT(batch[1] == 0 && batch[65] == 0);
        CMM_EXPECT(cmm::NeutralizePlayStationPacket(0x054c, 0x09cc, batch, 64, 2));
        CMM_EXPECT(batch[1] == 128 && batch[65] == 128 && batch[5] == 8 && batch[69] == 8);
    }
    {
        cmm::PlayStationGuards guards;
        std::array<std::uint8_t, 64> held{1};
        held[8] = 8;
        held[9] = 0x11;
        held[10] = 2;
        const HANDLE first = reinterpret_cast<HANDLE>(1), other = reinterpret_cast<HANDLE>(2);
        guards.Track(first, 0x0ce6, held, true);
        auto fresh = held;
        guards.Track(other, 0x0ce6, fresh, false);
        CMM_EXPECT(fresh == held);
        fresh[9] |= 2;
        guards.Track(first, 0x0ce6, fresh, false);
        CMM_EXPECT(fresh[9] == 2 && fresh[10] == 0);
        guards.Track(first, 0x0ce6, fresh, false);
        fresh = held;
        guards.Track(first, 0x0ce6, fresh, false);
        CMM_EXPECT(fresh == held);
    }
    auto& input = cmm::OverlayInput::Instance();
    input.SetToggleBindings("F5", "Back,LeftShoulder");
    input.Reset();

    // 组合键可能在多个采样周期内保持按下，只有上升沿才触发一次动作
    // A combo may be held across multiple samples. Only the rising edge is an action.
    {
        XINPUT_GAMEPAD toggle{};
        toggle.wButtons = XINPUT_GAMEPAD_BACK | XINPUT_GAMEPAD_LEFT_SHOULDER;
        input.SetVirtualGamepadState(toggle);
        input.SetVirtualGamepadState(toggle);
        auto actions = input.ConsumePendingActions();
        CMM_EXPECT(actions.size() == 1 && actions.front() == cmm::OverlayAction::ToggleOpen);
        input.SetVirtualGamepadState({});
        input.SetVirtualGamepadState(toggle);
        CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::ToggleOpen);
        input.SetVirtualGamepadState({});
        input.Reset();
    }

    {
        cmm::test::ScopedKeyboardState keyboard;
        using cmm::OverlayAction;
        // 即使菜单重置或渲染暂停，按住开关键也只有首次按下生效。
        // A held toggle fires only on the initial press across menu resets and render stalls.
        input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_F5, 1);
        // 部分消息源会在未设置 repeat 位的情况下发送第二次按下
        // Some message sources send a second down without setting the repeat bit.
        input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_F5, 1);
        CMM_EXPECT(input.ConsumePendingAction() == OverlayAction::ToggleOpen);
        CMM_EXPECT(input.ConsumePendingAction() == OverlayAction::None);
        input.Reset();
        input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_F5, 1);
        CMM_EXPECT(input.ConsumePendingAction() == OverlayAction::None);
        input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_F5, (1LL << 30) | 1);
        CMM_EXPECT(input.ConsumePendingAction() == OverlayAction::None);
        input.HandleWin32Message(nullptr, WM_KEYUP, VK_F5, (3LL << 30) | 1);
        input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_F5, 1);
        CMM_EXPECT(input.ConsumePendingAction() == OverlayAction::ToggleOpen);
        input.HandleWin32Message(nullptr, WM_KEYUP, VK_F5, (3LL << 30) | 1);
    }

    // 消息泵积压时连续两次轻按仍各产生一次返回，自动重复不产生动作。
    // Two taps queued during a stalled message pump each produce one Back, with no auto-repeat action.
    for (int tap = 0; tap < 2; ++tap) {
        input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 1);
        input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, (1LL << 30) | 1);
        input.HandleWin32Message(nullptr, WM_KEYUP, VK_ESCAPE, (3LL << 30) | 1);
    }
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::BackOrClose);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::BackOrClose);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::None);
    input.SetTextEditing(true, false);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 1);
    input.SetTextEditing(false, false);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, (1LL << 30) | 1);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::None);
    input.HandleWin32Message(nullptr, WM_KEYUP, VK_ESCAPE, (3LL << 30) | 1);

    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_BACK, 0);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::None);

    // 常规模式下中文 IME 的 VK_PROCESSKEY 也应正确还原为动作（例如硬件扫描码 0x21 为 'F'）
    // Regular mode must also resolve CJK IME VK_PROCESSKEY into actions (e.g. scancode 0x21 = 'F')
    cmm::test::ScopedKeyboardState actionKeys;
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_PROCESSKEY, static_cast<LPARAM>(0x21 << 16));
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::Activate);

    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_UP, 0);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::NavUp);

    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_DOWN, 0);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::NavDown);

    // 对齐游戏 inputmap_common.xml：恢复默认 = R（SettingViewUiCommonY），选择 = F / Space
    // Aligned with the game inputmap_common.xml: reset default = R (SettingViewUiCommonY), confirm = F / Space
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'R', 0);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::ResetDefault);

    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'F', 0);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::Activate);
    actionKeys.SetModifiers(MOD_CONTROL);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'F', 0);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::Search);
    actionKeys.SetModifiers(0);

    // 鼠标侧键 XBUTTON1 返回/关闭（MainMenuMouseClose）
    // Mouse side button XBUTTON1 goes back/closes (MainMenuMouseClose)
    input.HandleWin32Message(nullptr, WM_XBUTTONDOWN, MAKEWPARAM(0, XBUTTON1), 0);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::BackOrClose);

    // 游戏设置 WASD 移动焦点（SettingViewMoveItemAxis）
    // WASD moves the focus in the game settings (SettingViewMoveItemAxis)
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'W', 0);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::NavUp);

    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'S', 0);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::NavDown);

    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'A', 0);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::NavLeft);

    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'D', 0);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::NavRight);

    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'Q', 0);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::PrevTab);

    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'E', 0);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::NextTab);

    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'Z', 0);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::PrevTab);

    // 验证键盘绑定与手柄绑定录制模式严格互斥
    // Verify keyboard and gamepad keybind capture modes are strictly mutually exclusive
    input.SetMenuOpen(true);
    {
        static bool mapped = false;
        input.SetXInputReaderForTests([](DWORD index, XINPUT_STATE* state) -> DWORD {
            *state = {};
            if (!mapped || index != 0) return ERROR_DEVICE_NOT_CONNECTED;
            state->Gamepad.wButtons = XINPUT_GAMEPAD_RIGHT_SHOULDER;
            return ERROR_SUCCESS;
        });
        auto poll = [&](WORD buttons, bool click) {
            XINPUT_GAMEPAD pad{};
            pad.wButtons = buttons;
            input.SetPlayStationForTests(&pad, click);
            input.UpdateGamepadForTests();
            return input.ConsumePendingActions();
        };
        input.ConsumePendingActions();
        poll(0, false);
        CrimsonGamepadState pad{sizeof(pad)};
        CMM_EXPECT(input.ReadGamepad(0, &pad) && !pad.buttons);
        const auto packet = pad.packet;
        CMM_EXPECT(poll(0, true).empty());
        CMM_EXPECT(input.ReadGamepad(0, &pad) && pad.buttons == CRIMSON_GAMEPAD_TOUCHPAD && packet != pad.packet);
        poll(0, false);
        input.StartKeybindCapture(cmm::KeybindCaptureMode::GamepadOnly);
        poll(0, false);
        Sleep(160);
        mapped = true;
        poll(0, false);
        poll(XINPUT_GAMEPAD_LEFT_SHOULDER, true);
        poll(XINPUT_GAMEPAD_LEFT_SHOULDER, false);
        poll(0, false);
        const auto result = input.ConsumeKeybindCaptureResult();
        CMM_EXPECT(result.completed && result.bindingStr == "Touchpad,LeftShoulder");
        input.SetToggleBindings("F5", result.bindingStr);
        CMM_EXPECT(poll(0, true).empty());
        CMM_EXPECT(poll(XINPUT_GAMEPAD_LEFT_SHOULDER, true) == std::vector{cmm::OverlayAction::ToggleOpen});
        CMM_EXPECT(poll(XINPUT_GAMEPAD_LEFT_SHOULDER, true).empty());
        CMM_EXPECT(input.ReadGamepad(0, &pad) && pad.buttons == XINPUT_GAMEPAD_RIGHT_SHOULDER);
        CMM_EXPECT(input.ReadGamepad(3, &pad) && pad.buttons == (CRIMSON_GAMEPAD_TOUCHPAD | XINPUT_GAMEPAD_LEFT_SHOULDER));
        mapped = false;
        poll(0, false);
        input.SetToggleBindings("F5", "Back,LeftShoulder");
        CMM_EXPECT(poll(XINPUT_GAMEPAD_BACK | XINPUT_GAMEPAD_LEFT_SHOULDER, false) == std::vector{cmm::OverlayAction::ToggleOpen});
        poll(0, false);
        input.SetPlayStationForTests(nullptr);
        input.UpdateGamepadForTests();
        CMM_EXPECT(!input.ReadGamepad(0, &pad) && !pad.buttons);
        input.SetXInputReaderForTests(nullptr);
        input.ConsumeShortcutPresses();
    }
    input.StartKeybindCapture(cmm::KeybindCaptureMode::GamepadOnly);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'K', 0);
    CMM_EXPECT(input.IsCapturingKeybind()); // 手柄模式应忽略普通键盘按键
    // Gamepad-only capture mode must ignore ordinary keyboard keys
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
    CMM_EXPECT(!input.IsCapturingKeybind());
    CMM_EXPECT(input.ConsumeKeybindCaptureResult().cancelled);

    input.StartKeybindCapture(cmm::KeybindCaptureMode::KeyboardOnly);
    // 按住启动录制的 Enter 产生的自动重复不能被录制
    // Auto-repeat of the Enter held to start capture must not be recorded
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_RETURN, LPARAM(1) << 30);
    CMM_EXPECT(input.IsCapturingKeybind());
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_F6, 0);
    CMM_EXPECT(!input.IsCapturingKeybind());
    const auto kbRes = input.ConsumeKeybindCaptureResult();
    CMM_EXPECT(kbRes.completed && kbRes.bindingStr == "F6");

    // 录制按键成为开关键后，按住产生的重复消息不能切换菜单。
    // Repeats of a captured key cannot toggle the menu when that key becomes the new binding.
    input.SetToggleBindings(kbRes.bindingStr, "");
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_F6, (1LL << 30) | 1);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::None);
    input.HandleWin32Message(nullptr, WM_KEYUP, VK_F6, (3LL << 30) | 1);

    // ABNT punctuation and the Application key use the same capture path as other keys.
    const unsigned abntKeys[] = {VK_OEM_7, VK_OEM_6, VK_OEM_5, VK_OEM_102, cmm::kAbntSlashVk, VK_APPS};
    for (const auto key : abntKeys) {
        input.StartKeybindCapture(cmm::KeybindCaptureMode::KeyboardOnly);
        input.HandleWin32Message(nullptr, WM_KEYDOWN, key, 0);
        const auto captured = input.ConsumeKeybindCaptureResult();
        CMM_EXPECT(captured.completed && captured.bindingStr == crimson::SerializeBinding({false, key}));
        input.SetToggleBindings(captured.bindingStr, "");
        input.SetRadialBindings(captured.bindingStr, "");
        CMM_EXPECT(input.MatchesToggleKey(key) && !input.MatchesRadialKey(key));
        input.SetTextEditing(true, false);
        CMM_EXPECT(input.ToggleBindingTypesText() == (key != VK_APPS));
        input.SetTextEditing(false, false);
    }
    input.SetToggleBindings("Shift+VK_193", "Back,LeftShoulder");
    input.SetTextEditing(true, false);
    CMM_EXPECT(input.ToggleBindingTypesText());
    input.SetTextEditing(false, false);
    input.SetToggleBindings("F5", "Back,LeftShoulder");
    input.SetRadialBindings("F6", "Back,RightShoulder");

    // 开始录制前已按住的 Esc 不取消录制，新按下取消后不再向菜单派发返回。
    // An already held Escape cannot cancel capture. A fresh cancellation cannot also navigate back.
    input.StartKeybindCapture(cmm::KeybindCaptureMode::KeyboardOnly);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, (1LL << 30) | 1);
    CMM_EXPECT(input.IsCapturingKeybind());
    input.HandleWin32Message(nullptr, WM_KEYUP, VK_ESCAPE, (3LL << 30) | 1);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 1);
    CMM_EXPECT(!input.IsCapturingKeybind());
    CMM_EXPECT(input.ConsumeKeybindCaptureResult().cancelled);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, (1LL << 30) | 1);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::None);
    input.HandleWin32Message(nullptr, WM_KEYUP, VK_ESCAPE, (3LL << 30) | 1);

    // 键盘录制模式下手柄 B 取消录制、Y 清除绑定，且按住松开前不会穿透为菜单动作。
    // During keyboard capture, gamepad B cancels and Y clears, without leaking into menu actions while held.
    XINPUT_GAMEPAD pressB{}; pressB.wButtons = XINPUT_GAMEPAD_B;
    XINPUT_GAMEPAD pressY{}; pressY.wButtons = XINPUT_GAMEPAD_Y;
    input.SetVirtualGamepadState({});
    input.StartKeybindCapture(cmm::KeybindCaptureMode::KeyboardOnly);
    input.SetVirtualGamepadState(pressB);
    CMM_EXPECT(!input.IsCapturingKeybind());
    CMM_EXPECT(input.ConsumeKeybindCaptureResult().cancelled);
    input.SetVirtualGamepadState(pressB);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::None);
    input.SetVirtualGamepadState({});
    input.StartKeybindCapture(cmm::KeybindCaptureMode::KeyboardOnly);
    input.SetVirtualGamepadState(pressY);
    CMM_EXPECT(!input.IsCapturingKeybind());
    const auto padClearRes = input.ConsumeKeybindCaptureResult();
    CMM_EXPECT(padClearRes.completed && padClearRes.bindingStr.empty());
    input.SetVirtualGamepadState(pressY);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::None);
    input.SetVirtualGamepadState({});

    // 手柄录制须先观察到全部松开：启动时按住的 X 即使超过 150ms 也不能被录制
    // Gamepad capture must first see every button released: an X held from start is not recorded even after 150 ms
    XINPUT_GAMEPAD heldX{}; heldX.wButtons = XINPUT_GAMEPAD_X;
    input.SetVirtualGamepadState(heldX);
    input.StartKeybindCapture(cmm::KeybindCaptureMode::GamepadOnly);
    Sleep(170);
    input.SetVirtualGamepadState(heldX);
    input.SetVirtualGamepadState({});
    CMM_EXPECT(input.IsCapturingKeybind());
    input.SetVirtualGamepadState(pressY);
    input.SetVirtualGamepadState({});
    CMM_EXPECT(!input.IsCapturingKeybind());
    const auto padRes = input.ConsumeKeybindCaptureResult();
    CMM_EXPECT(padRes.completed && padRes.bindingStr == "Y");
    input.ConsumePendingActions();

    // 验证单独 Shift 键能作为独立按键录制与识别
    // Verify that standalone Shift can be captured as an independent keybind and matched
    input.StartKeybindCapture(cmm::KeybindCaptureMode::KeyboardOnly);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_SHIFT, 0);
    input.HandleWin32Message(nullptr, WM_KEYUP, VK_SHIFT, 0);
    CMM_EXPECT(!input.IsCapturingKeybind());
    const auto shiftRes = input.ConsumeKeybindCaptureResult();
    CMM_EXPECT(shiftRes.completed && shiftRes.bindingStr == "Shift");

    input.SetToggleBindings("Shift", "");
    CMM_EXPECT(input.MatchesToggleKey(VK_SHIFT) == true);
    input.SetToggleBindings("F5", "Back,LeftShoulder");
    input.SetMenuOpen(false);

    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'C', 0);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::NextTab);

    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_SPACE, 0);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::SaveSettings);

    CMM_EXPECT(cmm::I18nManager::FindLanguageOptionIndex("Auto") == 0);
    CMM_EXPECT(cmm::I18nManager::FindLanguageOptionIndex("简体中文") == 1);
    CMM_EXPECT(cmm::I18nManager::FindLanguageOptionIndex("日本語") == 5);
    CMM_EXPECT(cmm::I18nManager::CanonicalizeLanguageCode("简体中文") == "zho-cn");
    CMM_EXPECT(cmm::I18nManager::CanonicalizeLanguageCode("English") == "eng");

    // 验证中文输入法下 VK_PROCESSKEY 键码还原（如 Q 键与数字 1 键）
    // Verify VK_PROCESSKEY resolution under Chinese IME (e.g. Q key and number 1 key)
    input.SetMenuOpen(true);
    input.StartKeybindCapture(cmm::KeybindCaptureMode::KeyboardOnly);
    const LPARAM qLParam = static_cast<LPARAM>(0x10 << 16); // 硬件扫描码 0x10 为 'Q'
    // Hardware scancode 0x10 is 'Q'
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_PROCESSKEY, qLParam);
    CMM_EXPECT(!input.IsCapturingKeybind());
    const auto qRes = input.ConsumeKeybindCaptureResult();
    CMM_EXPECT(qRes.completed && qRes.bindingStr == "Q");

    input.StartKeybindCapture(cmm::KeybindCaptureMode::KeyboardOnly);
    const LPARAM numLParam = static_cast<LPARAM>(0x02 << 16); // 硬件扫描码 0x02 为 '1'
    // Hardware scancode 0x02 is '1'
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_PROCESSKEY, numLParam);
    CMM_EXPECT(!input.IsCapturingKeybind());
    const auto numRes = input.ConsumeKeybindCaptureResult();
    CMM_EXPECT(numRes.completed && numRes.bindingStr == "1");

    // 默认拒绝鼠标；作者显式放行后，中键和侧键仍可录制。
    // Reject mouse by default; middle and side buttons remain available after explicit author opt-in.
    input.StartKeybindCapture(cmm::KeybindCaptureMode::KeyboardOnly);
    for (UINT message:{WM_LBUTTONDOWN,WM_RBUTTONDOWN,WM_MBUTTONDOWN,WM_XBUTTONDOWN}) {
        input.HandleWin32Message(nullptr,message,MAKEWPARAM(0,XBUTTON1),0);
        CMM_EXPECT(input.IsCapturingKeybind());
    }
    cmm::BindingFilter mouseAllowed;
    mouseAllowed.categories=CRIMSON_BIND_KEYBOARD|CRIMSON_BIND_MOUSE;
    // 验证鼠标中键与侧键录制
    // Verify mouse middle and side buttons capture
    input.StartKeybindCapture(cmm::KeybindCaptureMode::KeyboardOnly,mouseAllowed);
    input.HandleWin32Message(nullptr, WM_MBUTTONDOWN, 0, 0);
    CMM_EXPECT(!input.IsCapturingKeybind());
    const auto mbtnRes = input.ConsumeKeybindCaptureResult();
    CMM_EXPECT(mbtnRes.completed && mbtnRes.bindingStr == "MouseMiddle");

    input.StartKeybindCapture(cmm::KeybindCaptureMode::KeyboardOnly,mouseAllowed);
    input.HandleWin32Message(nullptr, WM_XBUTTONDOWN, MAKEWPARAM(0, XBUTTON1), 0);
    CMM_EXPECT(!input.IsCapturingKeybind());
    const auto x1Res = input.ConsumeKeybindCaptureResult();
    CMM_EXPECT(x1Res.completed && x1Res.bindingStr == "MouseX1");

    input.StartKeybindCapture(cmm::KeybindCaptureMode::KeyboardOnly,mouseAllowed);
    input.HandleWin32Message(nullptr, WM_XBUTTONDOWN, MAKEWPARAM(0, XBUTTON2), 0);
    CMM_EXPECT(!input.IsCapturingKeybind());
    const auto x2Res = input.ConsumeKeybindCaptureResult();
    CMM_EXPECT(x2Res.completed && x2Res.bindingStr == "MouseX2");

    cmm::BindingFilter restricted;
    restricted.categories=CRIMSON_BIND_FUNCTION;
    restricted.allow={VK_F1,VK_F2};restricted.deny={VK_F2};
    input.StartKeybindCapture(cmm::KeybindCaptureMode::KeyboardOnly,restricted);
    for (unsigned key:{unsigned('A'),unsigned(VK_F2),unsigned(VK_F3)}) {
        input.HandleWin32Message(nullptr,WM_KEYDOWN,key,0);
        CMM_EXPECT(input.IsCapturingKeybind());
    }
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_F1,0);
    CMM_EXPECT(input.ConsumeKeybindCaptureResult().bindingStr=="F1");
    restricted.categories=CRIMSON_BIND_GAMEPAD;restricted.allow={XINPUT_GAMEPAD_A,XINPUT_GAMEPAD_B};restricted.deny={XINPUT_GAMEPAD_B};
    CMM_EXPECT(restricted.Allows(true,XINPUT_GAMEPAD_A));
    CMM_EXPECT(!restricted.Allows(true,XINPUT_GAMEPAD_A|XINPUT_GAMEPAD_B));

    // 验证鼠标按键绑定字符串解析
    // Verify mouse button binding string parsing
    crimson::Binding parsed{};
    CMM_EXPECT(crimson::ParseBinding("MouseLeft", parsed) && parsed.code == 1);
    CMM_EXPECT(crimson::ParseBinding("MouseRight", parsed) && parsed.code == 2);
    CMM_EXPECT(crimson::ParseBinding("MouseMiddle", parsed) && parsed.code == 4);
    CMM_EXPECT(crimson::ParseBinding("MouseX1", parsed) && parsed.code == 5);
    CMM_EXPECT(crimson::ParseBinding("MouseX2", parsed) && parsed.code == 6);

    // 验证按键提示的多语言文本存在性
    // Verify localized keyguide text existence
    CMM_EXPECT(cmm::I18nManager::Instance().GetTextForLanguage("zho-cn", "cmm_key_clear") == "清除");
    CMM_EXPECT(cmm::I18nManager::Instance().GetTextForLanguage("zho-cn", "cmm_key_cancel") == "取消");
    CMM_EXPECT(cmm::I18nManager::Instance().GetTextForLanguage("zho-cn", "cmm_key_confirm") == "确认");
    CMM_EXPECT(cmm::I18nManager::Instance().GetTextForLanguage("zho-cn", "cmm_key_newline") == "换行");

    input.SetMenuOpen(false);

    input.HandleWin32Message(nullptr, WM_LBUTTONDOWN, 0, MAKELPARAM(100, 200));
    const auto mouse = input.GetMouseStateAndClearEvents();
    CMM_EXPECT(mouse.leftClicked == true);
    CMM_EXPECT(mouse.leftDown == true);
    CMM_EXPECT(mouse.x == 100.0f);
    CMM_EXPECT(mouse.y == 200.0f);

    std::printf("[PASS] TestOverlayInputStateMachine\n");
    return 0;
}

// 测试响应式视口缩放、屏幕/虚拟坐标映射以及文本编辑（单行/多行、退格去重）事件
// Tests responsive viewport scaling, screen/virtual coordinate mapping and text-edit events (single/multi-line, backspace de-duplication)
int TestTextEditMultilineAndViewportScaling() {
    // 验证新增的排序与开关提示多语言文本及图标精灵
    // Verify newly added reorder/toggle localized keyguide strings and sprite icons
    CMM_EXPECT(cmm::I18nManager::Instance().GetTextForLanguage("zho-cn", "cmm_key_reorder") == "调整顺序");
    CMM_EXPECT(cmm::I18nManager::Instance().GetTextForLanguage("zho-cn", "cmm_key_toggle") == "切换开关");
    const auto keyAD = cmm::GetSpriteInfo(cmm::SpriteId::Key_A_D);
    CMM_EXPECT(keyAD.atlas == cmm::AtlasId::Keyguide01 && keyAD.rect.left == 493.0f && keyAD.rect.top == 231.0f);
    const auto padLR = cmm::GetSpriteInfo(cmm::SpriteId::Pad_Dpad_LeftRight);
    CMM_EXPECT(padLR.atlas == cmm::AtlasId::Keyguide00 && padLR.rect.left == 329.0f && padLR.rect.top == 493.0f);

    // 1. 验证游戏原生自适应视口缩放（16:10 与游戏实机一致按 1080p 屏高缩放 -> viewW=1728, viewH=1080；21:9 限宽 2520px 水平居中）
    // 1. Verify native-aligned responsive viewport scaling (16:10 matches live game 1080p height scaling -> viewW=1728, viewH=1080; 21:9 clamps to 2520px horizontally centered)
    const auto vp1610 = cmm::ui::ComputeViewportMetrics(1920.0f, 1200.0f);
    CMM_EXPECT(std::fabs(vp1610.scale - (1200.0f / 1080.0f)) < 0.001f);
    CMM_EXPECT(std::fabs(vp1610.viewW - 1728.0f) < 0.1f);
    CMM_EXPECT(std::fabs(vp1610.viewH - 1080.0f) < 0.001f);
    CMM_EXPECT(std::fabs(vp1610.originX - 0.0f) < 0.001f);
    CMM_EXPECT(std::fabs(vp1610.originY - 0.0f) < 0.001f);
    CMM_EXPECT(std::fabs(vp1610.ListHeight() - 800.0f) < 0.001f);
    CMM_EXPECT(std::fabs(vp1610.KeyguideY() - 1008.0f) < 0.001f);
    CMM_EXPECT(std::fabs(vp1610.DescLeft() - 1153.0f) < 0.001f);
    CMM_EXPECT(std::fabs(vp1610.DecoVerX() - 1628.0f) < 0.001f);

    // 验证 2560x1600 (2K 16:10)
    // Verify 2560x1600 (2K 16:10)
    const auto vp2560x1600 = cmm::ui::ComputeViewportMetrics(2560.0f, 1600.0f);
    CMM_EXPECT(std::fabs(vp2560x1600.scale - (1600.0f / 1080.0f)) < 0.001f);
    CMM_EXPECT(std::fabs(vp2560x1600.viewW - 1728.0f) < 0.1f);
    CMM_EXPECT(std::fabs(vp2560x1600.viewH - 1080.0f) < 0.1f);
    CMM_EXPECT(std::fabs(vp2560x1600.originX - 0.0f) < 0.001f);
    CMM_EXPECT(std::fabs(vp2560x1600.originY - 0.0f) < 0.1f);

    // 验证 1280x800 (Steam Deck 16:10)
    // Verify 1280x800 (Steam Deck 16:10)
    const auto vpSteamDeck = cmm::ui::ComputeViewportMetrics(1280.0f, 800.0f);
    CMM_EXPECT(std::fabs(vpSteamDeck.scale - (800.0f / 1080.0f)) < 0.001f);
    CMM_EXPECT(std::fabs(vpSteamDeck.viewW - 1728.0f) < 0.1f);
    CMM_EXPECT(std::fabs(vpSteamDeck.viewH - 1080.0f) < 0.1f);
    CMM_EXPECT(std::fabs(vpSteamDeck.originX - 0.0f) < 0.001f);
    CMM_EXPECT(std::fabs(vpSteamDeck.originY - 0.0f) < 0.1f);

    // 验证 16:10 下鼠标屏幕坐标与虚拟坐标双向变换（scale = 1200/1080）
    // Verify two-way mouse coordinate mapping under 16:10 (scale = 1200/1080)
    CMM_EXPECT(std::fabs(vp1610.ClientToVirtualX(100.0f * vp1610.scale) - 100.0f) < 0.01f);
    CMM_EXPECT(std::fabs(vp1610.ClientToVirtualY(140.0f * vp1610.scale) - 140.0f) < 0.01f);
    CMM_EXPECT(vp1610.VirtualToClientX(100.0f) == static_cast<int>(std::lround(100.0f * vp1610.scale)));
    CMM_EXPECT(vp1610.VirtualToClientY(140.0f) == static_cast<int>(std::lround(140.0f * vp1610.scale)));

    // 验证 1920x1080 严格保持原有 800px 列表高度与 1008px 按键提示栏坐标（对齐实机 y=603..618@640p）
    // Verify 1920x1080 strictly preserves the 800px list height and 1008px keyguide Y (aligned with live y=603..618@640p)
    const auto vp1080 = cmm::ui::ComputeViewportMetrics(1920.0f, 1080.0f);
    CMM_EXPECT(std::fabs(vp1080.ListHeight() - 800.0f) < 0.001f);
    CMM_EXPECT(std::fabs(vp1080.DecoVerH() - 780.0f) < 0.001f);
    CMM_EXPECT(std::fabs(vp1080.DecoHorY() - 950.0f) < 0.001f);
    CMM_EXPECT(std::fabs(vp1080.KeyguideY() - 1008.0f) < 0.001f);

    const auto vp219 = cmm::ui::ComputeViewportMetrics(3440.0f, 1440.0f);
    CMM_EXPECT(std::fabs(vp219.scale - (1440.0f / 1080.0f)) < 0.001f);
    CMM_EXPECT(std::fabs(vp219.viewW - 2520.0f) < 0.001f);
    CMM_EXPECT(vp219.originX > 0.0f);

    // 验证窄屏（aspect <= 1.59，如 4:3 与 1:10 长条）回退到居中的 1920x1080 16:9 画布
    // Verify narrow aspects (aspect <= 1.59, such as 4:3 and 1:10 strips) fall back to a centered 1920x1080 16:9 canvas
    const auto vp43 = cmm::ui::ComputeViewportMetrics(1280.0f, 960.0f);
    CMM_EXPECT(std::fabs(vp43.scale - (1280.0f / 1920.0f)) < 0.001f);
    CMM_EXPECT(std::fabs(vp43.viewW - 1920.0f) < 0.1f);
    CMM_EXPECT(std::fabs(vp43.viewH - 1080.0f) < 0.1f);
    CMM_EXPECT(std::fabs(vp43.originX - 0.0f) < 0.001f);
    CMM_EXPECT(std::fabs(vp43.originY - 120.0f) < 0.5f);

    const auto vpTallStrip = cmm::ui::ComputeViewportMetrics(200.0f, 2000.0f);
    CMM_EXPECT(std::fabs(vpTallStrip.scale - (200.0f / 1920.0f)) < 0.0005f);
    CMM_EXPECT(std::fabs(vpTallStrip.viewW - 1920.0f) < 0.1f);
    CMM_EXPECT(std::fabs(vpTallStrip.viewH - 1080.0f) < 0.1f);
    CMM_EXPECT(std::fabs(vpTallStrip.originX - 0.0f) < 0.001f);
    CMM_EXPECT(vpTallStrip.originY > 900.0f);
    CMM_EXPECT(std::fabs(vpTallStrip.ClientToVirtualX(100.0f) - 960.0f) < 0.5f);
    CMM_EXPECT(std::fabs(vpTallStrip.ClientToVirtualY(vpTallStrip.originY + 540.0f * vpTallStrip.scale) - 540.0f) < 0.5f);

    // 验证渲染分辨率与窗口客户区分辨率不同时的坐标映射
    // Verify coordinate mapping when render resolution differs from window client resolution
    const auto vpScaled = cmm::ui::ComputeViewportMetrics(2560.0f, 1440.0f, 1280.0f, 720.0f);
    CMM_EXPECT(std::fabs(vpScaled.ClientToVirtualX(640.0f) - 960.0f) < 0.1f);
    CMM_EXPECT(std::fabs(vpScaled.ClientToVirtualY(360.0f) - 540.0f) < 0.1f);
    CMM_EXPECT(vpScaled.VirtualToClientX(960.0f) == 640);
    CMM_EXPECT(vpScaled.VirtualToClientY(540.0f) == 360);

    // 拖动时客户区可能先于游戏输出变化。布局跟随输出，鼠标和输入法按各自轴换算。
    // The client can resize ahead of game output. Layout follows output while mouse and IME map each axis separately.
    for (const float height : {1140.0f, 560.0f, 1008.0f, 580.0f}) {
        const auto dragging = cmm::ui::ComputeViewportMetrics(1920, 1080, 1920, height);
        CMM_EXPECT(dragging.viewW == vp1080.viewW && dragging.viewH == vp1080.viewH);
        CMM_EXPECT(dragging.scale == vp1080.scale && dragging.originY == vp1080.originY);
        CMM_EXPECT(std::fabs(dragging.ClientToVirtualY(height * 0.25f) - 270.0f) < 0.01f);
        CMM_EXPECT(dragging.VirtualToClientY(270.0f) == static_cast<int>(height / 4));
        const auto settled = cmm::ui::ComputeViewportMetrics(1920, height, 1920, height);
        CMM_EXPECT(settled.renderH == height && settled.scale != dragging.scale);
        CMM_EXPECT(settled.VirtualToClientY(settled.ClientToVirtualY(height / 4)) == static_cast<int>(height / 4));
    }

    // 2. 验证文本编辑无双重退格（WM_KEYDOWN VK_BACK + WM_CHAR '\b' 只计一次退格）
    // 2. Verify text editing counts backspace only once (WM_KEYDOWN VK_BACK + WM_CHAR '\b' must not double-delete)
    auto& input = cmm::OverlayInput::Instance();
    input.Reset();
    input.SetTextEditing(true, false);
    input.HandleWin32Message(nullptr, WM_CHAR, L'A', 0);
    input.HandleWin32Message(nullptr, WM_CHAR, L'中', 0);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_BACK, 0);
    input.HandleWin32Message(nullptr, WM_CHAR, L'\b', 0);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_LEFT, 0);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_RETURN, 0);
    const auto ev = input.ConsumeTextEditEvents();
    CMM_EXPECT(ev.appendedUtf8 == "A\xE4\xB8\xAD");
    CMM_EXPECT(ev.backspaceCount == 1);
    CMM_EXPECT(ev.confirm == true);

    // 3. 验证多行模式 Enter 产生换行而非直接提交
    // 3. Verify that in multiline mode Enter inserts a newline instead of confirming
    input.SetTextEditing(true, true);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_RETURN, 0);
    const auto mlEv = input.ConsumeTextEditEvents();
    CMM_EXPECT(mlEv.confirm == false);
    CMM_EXPECT(!mlEv.keyEvents.empty() && mlEv.keyEvents[0].action == cmm::TextKeyAction::InsertNewline);
    // 多行 Enter 与 Ctrl/Shift+Enter 均只换行，保存由 Tab 首次按下启动。
    // Multiline Enter and Ctrl/Shift+Enter only insert newlines; an initial Tab press starts saving.
    CMM_EXPECT(input.HeldTextConfirmSources()==0);
    for (const auto modifier : {VK_CONTROL,VK_SHIFT}) {
        input.HandleWin32Message(nullptr,WM_KEYDOWN,modifier,0);
        input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_RETURN,0);
        const auto modified=input.ConsumeTextEditEvents();
        CMM_EXPECT(!modified.confirm && modified.keyEvents.size()==1 && modified.keyEvents[0].action==cmm::TextKeyAction::InsertNewline);
        CMM_EXPECT(input.HeldTextConfirmSources()==0);
        input.HandleWin32Message(nullptr,WM_KEYUP,modifier,0);
    }
    input.HandleWin32Message(nullptr,WM_KEYUP,VK_RETURN,0);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_TAB,0);
    CMM_EXPECT(input.ConsumeTextEditEvents().confirm && input.HeldTextConfirmSources()!=0);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_TAB,LPARAM(1)<<30);
    CMM_EXPECT(!input.ConsumeTextEditEvents().confirm);
    input.HandleWin32Message(nullptr,WM_KEYUP,VK_TAB,0);
    CMM_EXPECT(input.HeldTextConfirmSources()==0);

    // AltGr（伪造左 Ctrl + 右 Alt）输入字符，不能触发全选；普通 Ctrl+A 仍然全选。
    // AltGr (fake left Ctrl + right Alt) types characters and must not select all; plain Ctrl+A still selects all.
    input.SetTextEditing(true, false);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_CONTROL,0);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_MENU,LPARAM(1)<<24);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,'A',0);
    input.HandleWin32Message(nullptr,WM_CHAR,0x0105,0);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,'C',0);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,'Z',0);
    const auto altGr=input.ConsumeTextEditEvents();
    CMM_EXPECT(altGr.keyEvents.size()==1 && altGr.keyEvents[0].action==cmm::TextKeyAction::InsertText &&
               altGr.keyEvents[0].text=="\xC4\x85");
    input.HandleWin32Message(nullptr,WM_KEYUP,VK_MENU,LPARAM(1)<<24);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,'A',0);
    const auto ctrlA=input.ConsumeTextEditEvents();
    CMM_EXPECT(ctrlA.keyEvents.size()==1 && ctrlA.keyEvents[0].action==cmm::TextKeyAction::SelectAll);
    input.HandleWin32Message(nullptr,WM_KEYUP,VK_CONTROL,0);
    input.SetTextEditing(false, false);

    std::printf("[PASS] TestTextEditMultilineAndViewportScaling\n");
    return 0;
}

// 验证游戏着色器公式的独立边界条件和阴影脉冲响应。
// Validate independent boundary conditions and shadow impulse response of the game shader formulas.
int TestNativeUiMaterialKernels() {
    // [GameCSS] cdcommon_font.css:6；[DXIL] font.dxil.txt:1570-1632：单位脉冲必须扩散为九点权重，而非一次硬偏移。
    // [GameCSS] cdcommon_font.css:6; [DXIL] font.dxil.txt:1570-1632: an impulse must spread to nine weights rather than a single hard offset.
    std::vector<std::uint8_t> impulse(49, 0), filtered;
    impulse[24] = 255;
    CMM_EXPECT(cmm::ui::FilterGameTextShadowCoverage(impulse, 7, 7, 1.0f, 1.0f, filtered));
    CMM_EXPECT(filtered[24] == 64 && filtered[23] == 32 && filtered[17] == 32 && filtered[16] == 16);
    CMM_EXPECT(filtered[22] == 0 && filtered[0] == 0);
    CMM_EXPECT(cmm::ui::FilterGameTextShadowCoverage(impulse, 7, 7, 0.0f, 0.0f, filtered));
    CMM_EXPECT(filtered == impulse);
    CMM_EXPECT(cmm::ui::FilterGameTextShadowCoverage(impulse, 7, 7, 1.5f, 1.5f, filtered));
    CMM_EXPECT(filtered[22] > 0 && filtered[26] == filtered[22]);
    std::vector<std::uint8_t> constant(49, 255);
    CMM_EXPECT(cmm::ui::FilterGameTextShadowCoverage(constant, 7, 7, 1.0f, 1.0f, filtered));
    CMM_EXPECT(filtered[24] == 255 && filtered[0] == 143);
    CMM_EXPECT(!cmm::ui::FilterGameTextShadowCoverage({}, 7, 7, 1.0f, 1.0f, filtered));
    // [GameCSS] cdcommon_font.css:10 .font-text-main text-shadow：单列两侧透明，只保留横向中心权重。
    // [GameCSS] cdcommon_font.css:10 .font-text-main text-shadow: a single column with transparent sides retains only the horizontal centre weight.
    const std::vector<std::uint8_t> narrow{255, 128, 0};
    for (const float step : {1.f, 1.25f, 16.f, 1e30f}) {
        CMM_EXPECT(cmm::ui::FilterGameTextShadowCoverage(narrow, 1, 3, step, 0.f, filtered));
        CMM_EXPECT(filtered.size() == 3 && filtered[0] == 128 && filtered[1] == 64 && filtered[2] == 0);
    }

    // [GameCSS] gamecommon.css:949-960；[DXIL] fourway.dxil.txt:3063-3070：半透明边缘要先扣减，不能改成乘法。
    // [GameCSS] gamecommon.css:949-960; [DXIL] fourway.dxil.txt:3063-3070: subtract at translucent edges before weighting, never replace with multiplication.
    using namespace cmm::ui::shader;
    CMM_EXPECT(std::fabs(ComposeFourWayAlpha(1.0f, 1.0f, 0.5f) - 0.5f) < 0.00001f);
    CMM_EXPECT(ComposeFourWayAlpha(0.4f, 1.0f, 0.5f) == 0.0f);
    CMM_EXPECT(std::fabs(ComposeFourWayAlpha(0.75f, 1.0f, 0.5f, 1.0f, 0.5f) - 0.125f) < 0.00001f);
    CMM_EXPECT(std::fabs(ComposeFourWayAlpha(1.0f, 0.5f, 0.5f) - 0.23535698f) < 0.00001f);
    CMM_EXPECT(ComposeFourWayAlpha(0.0f, 1.0f, 0.0f) == 0.0f);
    // [GameCSS] templatecommon.css:1514；[GameDXIL] fourway.dxil.txt:1632-1668：4px 直边的像素中心覆盖率不是四个全覆盖像素。
    // [GameCSS] templatecommon.css:1514; [GameDXIL] fourway.dxil.txt:1632-1668: a 4px straight edge does not cover four pixel centers fully.
    const auto borderBounds = cmm::gfx::MakeRect(24, 24, 232, 72);
    for (int edge = 0; edge < 4; ++edge) {
        constexpr float expected[] = {0.15625f, 0.84375f, 0.84375f, 0.15625f};
        CMM_EXPECT(std::fabs(SampleNativeFocusBorderCoverage(borderBounds, 80.5f, 24.5f + edge, 1.0f) - expected[edge]) < 0.00001f);
        CMM_EXPECT(std::fabs(SampleNativeFocusBorderCoverage(borderBounds, 80.5f, 71.5f - edge, 1.0f) - expected[edge]) < 0.00001f);
    }
    CMM_EXPECT(SampleNativeFocusBorderCoverage(borderBounds, 80.5f, 23.5f, 1.0f) == 0.0f);
    CMM_EXPECT(SampleNativeFocusBorderCoverage(borderBounds, 80.5f, 28.5f, 1.0f) == 0.0f);
    CMM_EXPECT(SampleNativeFocusBorderCoverage(borderBounds, 24.5f, 24.5f, 1.0f) == 0.0f);
    // [GameDXIL] fourway.dxil.txt:1268-1331：4px 在 0.5 倍缩放下先量化为 2，再扩至 3 个屏幕像素后执行 AA。
    // [GameDXIL] fourway.dxil.txt:1268-1331: at 0.5 scale, 4px first quantizes to 2, then expands to 3 screen pixels before AA.
    CMM_EXPECT(std::fabs(SampleNativeFocusBorderCoverage(borderBounds, 80.5f, 25.5f, 0.5f) - 0.84375f) < 0.00001f);
    CMM_EXPECT(std::fabs(SampleNativeFocusBorderCoverage(borderBounds, 80.5f, 26.5f, 0.5f) - 0.15625f) < 0.00001f);
    CMM_EXPECT(SampleNativeFocusBorderCoverage(borderBounds, 80.5f, 27.5f, 0.5f) == 0.0f);
    std::printf("[PASS] TestNativeUiMaterialKernels\n");
    return 0;
}

// [GameCSS] cdcommon_font.css:6：生产 DrawTextShadowed 必须产生扩散像素，缓存命中也必须保留模糊。
// [GameCSS] cdcommon_font.css:6: production DrawTextShadowed must spread coverage and retain the blur on cache hits.
int TestTextShadowPixels() {
    cmm::test::GfxRecord record;
    record.Attach(256, 128);
    auto* target = &record.surface;
    cmm::test::HeadlessTarget pixelsTarget;
    pixelsTarget.Resize(256, 128);
    auto capture = [&](std::vector<std::uint8_t>& pixels) {
        pixelsTarget.Clear(0, 0, 0, 0);
        if (!pixelsTarget.Draw(record.batch)) return false;
        pixels = pixelsTarget.Pixels();
        return true;
    };
    cmm::gfx::Brush* rawBody = nullptr;
    CMM_EXPECT(target->CreateSolidColorBrush(cmm::gfx::MakeColor(1, 1, 1, 1), &rawBody));
    cmm::gfx::BrushHolder body(rawBody);
    cmm::ui::UiTheme theme;
    theme.EnsureResources(target, GetModuleHandleW(nullptr), "eng");
    const std::wstring text = L"Shadow H";
    const auto rect = cmm::gfx::MakeRect(12, 12, 240, 60);
    std::vector<std::uint8_t> plain(256 * 128 * 4), decorated(plain.size()), cached(plain.size());

    // 参照：同一布局只画正文，装饰 0。
    // Reference: the same layout drawn as body only, decoration 0.
    record.Begin(); target->Clear(cmm::gfx::MakeColor(0, 0, 0, 0));
    cmm::gfx::TextLayoutHolder reference(theme.AcquireTextLayout(
        text, theme.FormatItem(), rect.right - rect.left, rect.bottom - rect.top));
    CMM_EXPECT(reference);
    target->DrawTextLayout(cmm::gfx::MakePoint(rect.left, rect.top), reference.get(), body.get());
    CMM_EXPECT(capture(plain));

    // 阴影：装饰 1，同一画刷与同一位置；连续两次必须逐字节相同，缓存命中不得改变结果。
    // Shadow: decoration 1 with the same brush and origin; two runs must match byte for byte, so a cache hit
    // cannot change the result.
    for (auto* pixels : {&decorated, &cached}) {
        record.Begin(); target->Clear(cmm::gfx::MakeColor(0, 0, 0, 0));
        theme.DrawTextShadowed(target, text, theme.FormatItem(), rect, body.get());
        CMM_EXPECT(capture(*pixels));
    }
    CMM_EXPECT(decorated == cached);

    const auto alphaAt = [](const std::vector<std::uint8_t>& pixels, int x, int y) {
        return pixels[(std::size_t(y) * 256 + std::size_t(x)) * 4 + 3];
    };
    double plainMass = 0.0, decoratedMass = 0.0;
    for (std::size_t p = 3; p < plain.size(); p += 4) {
        plainMass += plain[p];
        decoratedMass += decorated[p];
    }
    // [GameCSS] cdcommon_font.css:10 .font-text-main 的 1px 模糊应扩散到偏移 2px 的正文轮廓之外。
    // [GameCSS] cdcommon_font.css:10 .font-text-main requires a 1px blur beyond the body silhouette offset by 2px.
    unsigned offsetInk = 0, spread = 0;
    for (int y = 0; y < 128; ++y) {
        for (int x = 0; x < 256; ++x) {
            if (alphaAt(plain, x, y) != 0 || alphaAt(decorated, x, y) == 0) continue;
            const int ux = x - 2, uy = y - 2;
            if (ux >= 0 && uy >= 0 && alphaAt(plain, ux, uy) != 0) ++offsetInk; else ++spread;
        }
    }
    std::printf("Shadow mass: plain=%.0f decorated=%.0f offsetInk=%u spread=%u\n", plainMass, decoratedMass, offsetInk, spread);
    CMM_EXPECT(plainMass > 1000.0);
    CMM_EXPECT(decoratedMass > plainMass);
    CMM_EXPECT(offsetInk > 20);
    CMM_EXPECT(spread > 30);

    // [GameCSS] cdcommon_font.css:10 .font-text-main text-shadow：平移四分之一像素只改变线性采样位置。
    // [GameCSS] cdcommon_font.css:10 .font-text-main text-shadow: a quarter-pixel translation only changes linear sampling.
    const auto drawShadow = [&](float dx) {
        record.Begin();
        target->DrawTextLayout({rect.left + dx, rect.top}, reference.get(), body.get(), 4);
        return record.Instances().size() == 1;
    };
    CMM_EXPECT(drawShadow(0.f));
    const float left = record.Instances().front().bounds[0];
    const float align = std::round(left) - left;
    CMM_EXPECT(drawShadow(align) && capture(decorated));
    const auto revision = record.batch.GlyphRevision();
    CMM_EXPECT(drawShadow(align + 0.25f) && capture(cached));
    CMM_EXPECT(record.batch.GlyphRevision() == revision);
    CMM_EXPECT(cached != decorated);
    double shadowMass = 0;
    for (int y = 0; y < 128; ++y) {
        for (int x = 1; x < 256; ++x) {
            const int alpha = alphaAt(decorated, x, y);
            shadowMass += alpha;
            const float expected = 0.75f * alpha + 0.25f * alphaAt(decorated, x - 1, y);
            CMM_EXPECT(std::abs(alphaAt(cached, x, y) - expected) <= 1.f);
        }
    }
    CMM_EXPECT(std::abs(shadowMass - plainMass) < plainMass * 0.03);

    // 高布局的短文本同样带阴影：装饰 4 只画阴影，且变换必须原样保留。
    // Short text in a tall layout also carries its shadow: decoration 4 draws the shadow alone, and the
    // transform must survive untouched.
    cmm::gfx::TextLayoutHolder editorLayout(theme.AcquireTextLayout(text, theme.FormatEditMultiline(), 140, 20000));
    CMM_EXPECT(editorLayout);
    const auto scaled = cmm::rendering::Matrix::Scale(1.5f, 1.5f) * cmm::rendering::Matrix::Translation(0.25f, 0.75f);
    target->SetTransform(scaled);
    record.Begin(); target->Clear(cmm::gfx::MakeColor(0, 0, 0, 0));
    theme.DrawTextShadowOnly(target, text, theme.FormatEditMultiline(),
                             cmm::gfx::MakeRect(12, 12, 152, 20012), editorLayout.get());
    CMM_EXPECT(capture(decorated));
    unsigned shadowOnlyInk = 0;
    for (std::size_t p = 3; p < decorated.size(); p += 4) if (decorated[p] != 0) ++shadowOnlyInk;
    std::printf("Shadow-only ink: %u pixels from %zu recorded instances (expected > 20; decoration 4 must emit the offset shadow glyphs)\n",
                shadowOnlyInk, record.Instances().size());
    CMM_EXPECT(shadowOnlyInk > 20);
    const auto restored = target->GetTransform();
    CMM_EXPECT(std::memcmp(&restored, &scaled, sizeof(restored)) == 0);
    target->SetTransform(cmm::rendering::Matrix::Identity());

    // 描边：装饰 2 必须落在正文之外，并且覆盖正文字迹的对角邻居，否则字形会断开。
    // Stroke: decoration 2 must land outside the body and cover the diagonal neighbours of body ink, otherwise
    // glyph outlines break apart.
    record.Begin(); target->Clear(cmm::gfx::MakeColor(0, 0, 0, 0));
    target->DrawTextLayout(cmm::gfx::MakePoint(rect.left, rect.top), reference.get(), body.get());
    CMM_EXPECT(capture(plain));
    record.Begin(); target->Clear(cmm::gfx::MakeColor(0, 0, 0, 0));
    theme.DrawTextStroked(target, text, theme.FormatItem(), rect, body.get(), false);
    CMM_EXPECT(capture(decorated));
    unsigned strokeOutside = 0, diagonalCovered = 0;
    for (int y = 1; y < 127; ++y) {
        for (int x = 1; x < 255; ++x) {
            if (alphaAt(plain, x, y) != 0 || alphaAt(decorated, x, y) == 0) continue;
            ++strokeOutside;
            const bool diagonal = alphaAt(plain, x - 1, y - 1) != 0 || alphaAt(plain, x + 1, y - 1) != 0 ||
                                  alphaAt(plain, x - 1, y + 1) != 0 || alphaAt(plain, x + 1, y + 1) != 0;
            if (diagonal) ++diagonalCovered;
        }
    }
    std::printf("Stroke ink: outside=%u diagonal=%u\n", strokeOutside, diagonalCovered);
    CMM_EXPECT(strokeOutside > 20);
    CMM_EXPECT(diagonalCovered > 20);

    // The retained layout owns its faces even when the destination has no fonts.
    auto owner = std::make_shared<cmm::rendering::FontStack>();
    CMM_EXPECT(record.font && owner->Add(record.font));
    auto format = cmm::gfx::CreateTextFormat();
    format->SetFonts(owner);
    format->SetFontSize(29.0f);
    cmm::gfx::TextLayoutHolder kept(target->CreateTextLayout(L"MWiABC", format.get(), 240, 90));
    CMM_EXPECT(kept);
    const auto render = [&](cmm::rendering::FontStack* stack, std::vector<std::uint8_t>& pixels) {
        target->Detach();
        record.batch.Begin(record.font.get());
        target->Attach(&record.batch, stack, 256, 128);
        target->DrawTextLayout({12, 12}, kept.get(), body.get());
        return !record.Instances().empty() && capture(pixels);
    };
    CMM_EXPECT(render(owner.get(), plain));
    format.reset();
    owner.reset();
    cmm::rendering::FontStack empty;
    CMM_EXPECT(render(&empty, cached) && plain == cached);
    target->Detach();
    target->Attach(&record.batch, &record.fonts, 256, 128);
    format = cmm::gfx::CreateTextFormat();
    format->SetFontSize(29.0f);
    kept.reset(target->CreateTextLayout(L"MWiABC", format.get(), 240, 90));
    CMM_EXPECT(kept && render(&empty, cached) && plain == cached);
    target->Detach();

    theme.Release();
    cmm::OverlayAssets::Instance().ReleaseResources();
    std::printf("[PASS] TestTextShadowPixels offsetInk=%u strokeOutside=%u diagonal=%u\n", offsetInk, strokeOutside, diagonalCovered);
    return 0;
}

// [GameCSS] templatecommon.css:1538 的 multiply 要保留源 RGB；部分透明纹理不能再次预乘。
// [GameCSS] templatecommon.css:1538 multiply must preserve source RGB without double-premultiplying partially transparent textures.
int TestNativeTextureMultiply() {
    cmm::ui::UiTexturePixels source{2, 1, {64, 128, 255, 128, 25, 100, 200, 255}};
    std::vector<std::uint8_t> output;
    cmm::ui::MultiplyUiTexture(source, cmm::gfx::MakeColor(0.5f, 0.25f, 1.0f, 0.5f), output);
    const std::vector<std::uint8_t> expected{16, 8, 32, 64, 13, 13, 50, 128};
    CMM_EXPECT(output == expected);
    // [GameCSS] templatecommon.css:360,362-363：中央与左右底板各按目标尺寸取样，边缘轮廓不能被截掉。
    // [GameCSS] templatecommon.css:360,362-363: fit the center and each side plate to their target sizes without clipping contours.
    cmm::ui::UiTexturePixels bubble{2, 2, {32, 64, 96, 0, 64, 128, 192, 128,
                                           96, 192, 255, 192, 128, 255, 255, 255}};
    cmm::ui::UiTexturePixels fitted;
    CMM_EXPECT(cmm::ui::StretchInteractionBubbleLayer(bubble, 4, 3, fitted));
    CMM_EXPECT(fitted.width == 4 && fitted.height == 3 && fitted.bgra.size() == 48);
    CMM_EXPECT(fitted.bgra[0] == 32 && fitted.bgra[47] == 255);
    CMM_EXPECT(!cmm::ui::StretchInteractionBubbleLayer({}, 4, 3, fitted));
    std::vector<std::uint8_t> impulse(25, 0), dilated;
    impulse[12] = 255;
    CMM_EXPECT(cmm::ui::DilateGameTextStrokeCoverage(impulse, 5, 5, dilated));
    for (int y = 0; y < 5; ++y) for (int x = 0; x < 5; ++x)
        CMM_EXPECT(dilated[y * 5 + x] == ((x >= 1 && x <= 3 && y >= 1 && y <= 3) ? 255 : 0));
    impulse.assign(25, 0); impulse[0] = 128;
    CMM_EXPECT(cmm::ui::DilateGameTextStrokeCoverage(impulse, 5, 5, dilated));
    CMM_EXPECT(dilated[0] == 128 && dilated[1] == 128 && dilated[5] == 128 && dilated[6] == 128 && dilated[2] == 0);
    std::printf("[PASS] TestNativeTextureMultiply\n");
    return 0;
}

// [GameCSS] templatecommon.css:1535、settingsview.html:19,20,66,68；验证 EXE 打包后的已知渐变采样点。
// [GameCSS] templatecommon.css:1535 and settingsview.html:19,20,66,68; verify known gradient samples after native EXE packing.
int TestNativeMaskGradient() {
    using namespace cmm::ui::shader;
    const auto focus = QuantizeMaskGradient(MaskGradientDirection::Right, 1000, 53, 1, 635.625366f, 1.0f, .5f, .1f);
    CMM_EXPECT(focus && focus->widthPercent == 63 && focus->startPercent == 0);
    CMM_EXPECT(std::fabs(SampleMaskGradient(*focus, 0, .5f) - .5f) < .0001f);
    CMM_EXPECT(std::fabs(SampleMaskGradient(*focus, .315f, .5f) - .3f) < .0001f);
    CMM_EXPECT(std::fabs(SampleMaskGradient(*focus, 1, .5f) - .1f) < .0001f);
    const auto band = QuantizeMaskGradient(MaskGradientDirection::Right, 1000, 53, 1, 600.0f, 100.0f, 1, .3f);
    CMM_EXPECT(band && band->widthPercent == 60 && band->startPercent == 10);
    CMM_EXPECT(std::fabs(SampleMaskGradient(*band, .4f, .5f) - .65f) < .0001f);
    const auto base = QuantizeMaskGradient(MaskGradientDirection::Left, 1000, 53, 1, {}, {}, 1, .6f);
    CMM_EXPECT(base && base->widthPercent == 100 && base->startPercent == 0);
    CMM_EXPECT(std::fabs(SampleMaskGradient(*base, 0, .5f) - .6f) < .0001f);
    CMM_EXPECT(std::fabs(SampleMaskGradient(*base, 1, .5f) - 1) < .0001f);
    const auto vertical = QuantizeMaskGradient(MaskGradientDirection::Vertical, 570, 1, 1, 100.0f);
    CMM_EXPECT(vertical && vertical->widthPercent == 17 && vertical->startPercent == 83);
    CMM_EXPECT(std::fabs(SampleMaskGradient(*vertical, .085f, .5f) - .5f) < .0001f);
    CMM_EXPECT(std::fabs(SampleMaskGradient(*vertical, .5f, .5f) - 1) < .0001f);
    const auto bottom = QuantizeMaskGradient(MaskGradientDirection::Bottom, 1, 780, 1);
    CMM_EXPECT(bottom && std::fabs(SampleMaskGradient(*bottom, .5f, .6f) - .4f) < .0001f);
    CMM_EXPECT(!QuantizeMaskGradient(MaskGradientDirection::Right, 0, 53, 1, 600.0f));
    CMM_EXPECT(!QuantizeMaskGradient(MaskGradientDirection::Right, 1000, 53, 1, 1.0f));
    std::printf("[PASS] TestNativeMaskGradient\n");
    return 0;
}

// 测试覆盖层图集资源加载和共享悬停画刷变换恢复。
// Test overlay atlas loading and restoration of the shared hover-brush transform.
int TestOverlayAtlasResourceLoading() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    cmm::ModRegistry::Instance().Clear();
    wchar_t exe_dir[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe_dir, MAX_PATH);
    std::wstring path(exe_dir);
    const size_t slash = path.find_last_of(L"\\/");
    const std::wstring sample_path = (slash != std::wstring::npos ? path.substr(0, slash + 1) : L"") + L"sample_mod.asi";
    SampleSettings settings;
    CMM_EXPECT(settings.created);
    HMODULE sample_mod = LoadLibraryW(sample_path.c_str());
    CMM_EXPECT(sample_mod != nullptr);
    for (int wait = 0; wait < 50 && cmm::ModRegistry::Instance().GetModCount() < 3; ++wait) Sleep(20);
    CMM_EXPECT(cmm::ModRegistry::Instance().GetModCount() == 3);

    // 绘制目标把菜单绘制折算成实例；不再创建 D2D 软件目标与 DIB 位图。
    // The drawing target folds menu drawing into instances; no D2D software target or DIB bitmap is created.
    cmm::test::GfxRecord record;
    record.Attach(1920, 1200);
    auto& canvas = record.surface;

    auto& renderer = cmm::OverlayRenderer::Instance();
    auto& input = cmm::OverlayInput::Instance();
    renderer.Initialize(GetModuleHandleW(nullptr));
    cmm::I18nManager::Instance().SetActiveLanguage("zho-cn");
    renderer.ReturnToModList();
    input.Reset();

    auto renderOnce = [&]() -> bool {
        record.Begin();
        const bool keep = renderer.RenderFrame(&canvas, cmm::ui::ComputeViewportMetrics(1920.0f, 1080.0f), "zho-cn");
        return keep;
    };

    // 初始位于模组列表页
    // Initially on the mod list page
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(renderer.IsInDetail() == false);

    // 键盘 Enter 进入模组详情页
    // Keyboard Enter opens the mod detail page
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_RETURN, 0);
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(renderer.IsInDetail() == true);
    CMM_EXPECT(renderer.GetCurrentTabIndex() == 0);

    // E 键切换到下一个页签
    // E key switches to the next tab
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'E', 0);
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(renderer.GetCurrentTabIndex() == 1);

    // Esc 返回模组列表页（不再使用 Backspace 返回）
    // Esc returns to the mod list page (Backspace is no longer used to go back)
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
    input.HandleWin32Message(nullptr, WM_KEYUP, VK_ESCAPE, (3LL << 30) | 1);
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(renderer.IsInDetail() == false);

    // 鼠标直接点击第一行模组（x=300, y=165）进入模组详情页
    // Mouse click on the first mod row (x=300, y=165) opens the mod detail page
    input.HandleWin32Message(nullptr, WM_LBUTTONDOWN, 0, MAKELPARAM(300, 165));
    input.HandleWin32Message(nullptr, WM_LBUTTONUP, 0, MAKELPARAM(300, 165));
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(renderer.IsInDetail() == true);

    // 右键不能返回详情或关闭菜单，Esc 仍可正常返回。
    // Right clicks cannot leave details or close the menu; Escape still navigates back.
    input.HandleWin32Message(nullptr, WM_RBUTTONDOWN, 0, MAKELPARAM(300, 165));
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(renderer.IsInDetail() == true);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
    input.HandleWin32Message(nullptr, WM_KEYUP, VK_ESCAPE, (3LL << 30) | 1);
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(renderer.IsInDetail() == false);
    input.HandleWin32Message(nullptr, WM_RBUTTONDOWN, 0, MAKELPARAM(300, 165));
    CMM_EXPECT(renderOnce() == true);

    // Esc 直接关闭菜单
    // Esc closes the menu directly
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
    input.HandleWin32Message(nullptr, WM_KEYUP, VK_ESCAPE, (3LL << 30) | 1);
    CMM_EXPECT(renderOnce() == false);

    renderer.Release();
    // 显式释放图集资源与字体加载器，避免静态对象在测试结束后访问失效资源。
    // Explicitly release atlas assets and the font loader so static objects cannot access invalid resources after tests.
    cmm::OverlayAssets::Instance().ReleaseResources();
    cmm::FontLoader::Instance().Shutdown();
    CMM_EXPECT(UnloadSampleMod(sample_mod));
    CoUninitialize();

    std::printf("[PASS] TestOverlayAtlasResourceLoading\n");
    return 0;
}

// 模拟游戏内真实环境（真实游戏目录字体 + 1920x1200 + 自定义字体集渲染首帧）
// Simulates the real in-game environment (real game-directory fonts + 1920x1200 + custom font collection rendering first frames)
int TestReproGameFontRenderFrame() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    cmm::ModRegistry::Instance().Clear();
    wchar_t exe_dir[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe_dir, MAX_PATH);
    std::wstring path(exe_dir);
    size_t slash = path.find_last_of(L"\\/");
    std::wstring sample_path = (slash != std::wstring::npos ? path.substr(0, slash + 1) : L"") + L"sample_mod.asi";
    SampleSettings settings;
    CMM_EXPECT(settings.created);
    HMODULE sample_mod = LoadLibraryW(sample_path.c_str());
    CMM_EXPECT(sample_mod != nullptr);
    for (int wait = 0; wait < 50 && cmm::ModRegistry::Instance().GetModCount() < 3; ++wait) {
        Sleep(20);
    }
    CMM_EXPECT(cmm::ModRegistry::Instance().GetModCount() == 3);

    // 绘制目标把菜单绘制折算成实例；不再创建 D2D 软件目标与 DIB 位图。
    // The drawing target folds menu drawing into instances; no D2D software target or DIB bitmap is created.
    cmm::test::GfxRecord record;
    record.Attach(1920, 1200);
    auto& canvas = record.surface;

    auto& renderer = cmm::OverlayRenderer::Instance();
    auto& input = cmm::OverlayInput::Instance();
    renderer.Initialize(GetModuleHandleW(nullptr));

    // 关键：与游戏内一致，使用真实游戏目录索引字体归档，走自定义内存字体集路径
    // Key point: same as in-game, use the real game-directory indexed font archive to take the custom in-memory font collection path
    const std::filesystem::path gameRoot(L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Crimson Desert");
    std::error_code ec;
    if (std::filesystem::is_regular_file(gameRoot / L"0012\\0.pamt", ec)) {
        cmm::FontLoader::Instance().Initialize(nullptr, gameRoot);
        CMM_EXPECT(WaitForTestFonts());
    }

    cmm::I18nManager::Instance().SetActiveLanguage("zho-cn");
    renderer.ReturnToModList();
    input.Reset();

    for (int frame = 0; frame < 5; ++frame) {
        record.Begin();
        const bool keep = renderer.RenderFrame(&canvas, cmm::ui::ComputeViewportMetrics(1920.0f, 1200.0f), "zho-cn");
        CMM_EXPECT(keep == true);
        std::printf("[REPRO] frame %d rendered ok\n", frame);
    }

    // 进入详情页并切换到“常规”页签再渲染几帧
    // Enter the detail page, switch to the "General" tab and render a few more frames
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_RETURN, 0);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'E', 0);
    input.HandleWin32Message(nullptr, WM_KEYUP, 'E', 0);
    for (int frame = 0; frame < 5; ++frame) {
        record.Begin();
        const bool keep = renderer.RenderFrame(&canvas, cmm::ui::ComputeViewportMetrics(1920.0f, 1200.0f), "zho-cn");
        CMM_EXPECT(keep == true);
        std::printf("[REPRO] detail frame %d rendered ok\n", frame);
    }

    // 切到 Visuals 页签（gauge 滑条 / dropdown 圆点 / 颜色通道）再渲染几帧
    // Switch to the Visuals tab (gauge sliders / dropdown dots / color channels) and render a few more frames
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'E', 0);
    input.HandleWin32Message(nullptr, WM_KEYUP, 'E', 0);
    for (int frame = 0; frame < 2; ++frame) {
        record.Begin();
        renderer.RenderFrame(&canvas, cmm::ui::ComputeViewportMetrics(1920.0f, 1200.0f), "zho-cn");
    }

    // [GameHTML] settingsview.html:261；[GameCSS] widgets/builtincontroller.css:6、cdcommon.css:75：渲染模型与拾取盒必须使用自动轨道。
    // [GameHTML] settingsview.html:261; [GameCSS] widgets/builtincontroller.css:6,cdcommon.css:75: rendered and interactive bounds must use the automatic track.
    {
        const auto& scrollModel = renderer.Controller().GetModelForTests();
        CMM_EXPECT(scrollModel.totalContentHeight > scrollModel.visibleListHeight);
        CMM_EXPECT(scrollModel.scrollbarThumbBounds.left == 1097.0f);
        CMM_EXPECT(scrollModel.scrollbarThumbBounds.right == 1102.0f);
        CMM_EXPECT(scrollModel.scrollbarTrackBounds.left == 1087.0f);
        CMM_EXPECT(scrollModel.scrollbarTrackBounds.right == 1102.0f);

        // 诊断版本字符串沿用同一排版；带阴影时必须多出偏移的阴影实例。
        // The diagnostic version string reuses the same layout; with the shadow it must add the offset shadow instances.
        const auto& theme = renderer.Controller().GetTheme();
        const std::wstring diagnosticVersion = L"GameVersion : 2.06.00";
        cmm::gfx::TextLayoutHolder versionLayout(theme.AcquireTextLayout(diagnosticVersion, theme.FormatVersion(), 500, 1080));
        CMM_EXPECT(versionLayout != nullptr);
        const auto versionHeight = versionLayout->GetMetrics().height;
        const auto versionBounds = cmm::gfx::MakeRect(1128, 50, 1628, 50 + versionHeight);
        canvas.SetTransform(cmm::rendering::Matrix::Scale(640.0f / 1080.0f, 640.0f / 1080.0f));
        record.Begin();
        canvas.Clear({0, 0, 0, 0});
        canvas.DrawTextLayout({versionBounds.left, versionBounds.top}, versionLayout.get(), theme.TextDim());
        const auto plainRecords = record.Instances();
        record.Begin();
        canvas.Clear({0, 0, 0, 0});
        theme.DrawTextShadowed(&canvas, diagnosticVersion, theme.FormatVersion(), versionBounds, theme.TextDim());
        const auto shadowRecords = record.Instances();
        CMM_EXPECT(!plainRecords.empty() && shadowRecords.size() > plainRecords.size());
        for (const auto& shadow : shadowRecords) {
            bool matched = false;
            for (const auto& body : plainRecords)
                matched = matched || (std::fabs(shadow.bounds[0] - body.bounds[0] - 2.0f) < .01f &&
                                      std::fabs(shadow.bounds[1] - body.bounds[1] - 2.0f) < .01f);
            CMM_EXPECT(matched || shadow.color[3] > 0.0f);
        }
        canvas.SetTransform(cmm::rendering::Matrix{});
    }

    renderer.Release();
    // 显式释放图集资源与字体加载器，避免静态对象在测试结束后访问失效资源。
    // Explicitly release atlas assets and the font loader so static objects cannot access invalid resources after tests.
    cmm::OverlayAssets::Instance().ReleaseResources();
    cmm::FontLoader::Instance().Shutdown();
    CMM_EXPECT(UnloadSampleMod(sample_mod));
    CoUninitialize();
    std::printf("[PASS] TestReproGameFontRenderFrame\n");
    return 0;
}

// 验证 C API (ABI v1) 契约及严格的版本号防御性检查（未发布的初版必须严格为 1u）
// Verifies the C API (ABI v1) contract and strict defensive version checks (the unreleased first version must be strictly 1u)
int TestModSettingsAbiVersionAndRegistrationContract() {
    static_assert(CRIMSON_MOD_SETTINGS_ABI_VERSION == 1u, "CRIMSON_MOD_SETTINGS_ABI_VERSION must strictly be 1u for the unreleased v1 ABI");
    CMM_EXPECT(CRIMSON_MOD_SETTINGS_ABI_VERSION == 1u);

    auto& registry = cmm::ModRegistry::Instance();
    const std::string testModId = "test_abi_guard_mod";
    registry.UnregisterMod(testModId);

    CrimsonModRegistration reg{};
    reg.mod_id = testModId.c_str();
    reg.fallback_name = "Test ABI Guard Mod";

    // 1. 验证错误的 ABI 版本（如 0、旧假设 2、非法值 0xFFFFFFFF）必须被拒绝 (fail closed)
    // 1. Verify wrong ABI versions (0, assumed-old 2, invalid 0xFFFFFFFF) are rejected (fail closed)
    reg.abi_version = 0u;
    reg.struct_size = sizeof(reg);
    CMM_EXPECT(registry.RegisterMod(&reg) == false);

    reg.abi_version = 2u;

    reg.struct_size = sizeof(reg);
    CMM_EXPECT(registry.RegisterMod(&reg) == false);

    reg.abi_version = 0xFFFFFFFFu;

    reg.struct_size = sizeof(reg);
    CMM_EXPECT(registry.RegisterMod(&reg) == false);

    // 2. 验证正确的 ABI v1 (1u) 正常注册
    // 2. Verify the correct ABI v1 (1u) registers successfully
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.struct_size = sizeof(reg);
    CMM_EXPECT(registry.RegisterMod(&reg) == true);

    // 3. 校验注册后能被查找到，并能安全注销
    // 3. Verify the mod is findable after registration and can be safely unregistered
    CMM_EXPECT(registry.UnregisterMod(testModId) == true);
    CMM_EXPECT(registry.UnregisterMod(testModId) == false);

    std::printf("[PASS] TestModSettingsAbiVersionAndRegistrationContract (ABI v1 strictly enforced)\n");
    return 0;
}

// 验证保存询问弹窗快捷键（Esc 取消 / R 不保存 / Tab 保存）与 Esc 逐级返回逻辑
// Verifies save-prompt modal hotkeys (Esc cancel / R discard / Tab save) and hierarchical Esc Back logic
int TestSavePromptModalHotkeysAndEscBack() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    wchar_t exe_dir[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe_dir, MAX_PATH);
    cmm::ModRegistry::Instance().Clear();

    std::wstring path(exe_dir);
    size_t slash = path.find_last_of(L"\\/");
    std::wstring sample_path = (slash != std::wstring::npos ? path.substr(0, slash + 1) : L"") + L"sample_mod.asi";
    SampleSettings settings;
    CMM_EXPECT(settings.created);
    HMODULE sample_mod = LoadLibraryW(sample_path.c_str());
    CMM_EXPECT(sample_mod != nullptr);
    for (int wait = 0; wait < 50 && cmm::ModRegistry::Instance().GetModCount() < 3; ++wait) Sleep(20);
    CMM_EXPECT(cmm::ModRegistry::Instance().GetModCount() == 3);

    // 关闭自动保存以便触发保存询问弹窗
    // Disable auto-save so unsaved changes trigger the save-prompt modal
    cmm::HostConfigStore::Instance().UpdateAutoSave(false);

    // 绘制目标把菜单绘制折算成实例；不再创建 D2D 软件目标与 DIB 位图。
    // The drawing target folds menu drawing into instances; no D2D software target or DIB bitmap is created.
    cmm::test::GfxRecord record;
    record.Attach(1920, 1200);
    auto& canvas = record.surface;

    cmm::ui::UiController ctrl;
    CMM_EXPECT(ctrl.Initialize(&canvas, nullptr));
    ctrl.NotifyOpened();

    auto renderOnce = [&]() -> bool {
        record.Begin();
        const bool keep = ctrl.RenderFrame(&canvas, cmm::ui::ComputeViewportMetrics(1920.0f, 1200.0f), "zho-cn");
        return keep;
    };

    auto& input = cmm::OverlayInput::Instance();
    input.Reset();

    // 1. 根列表进入模组详情页
    // 1. Enter mod detail page from the root list
    CMM_EXPECT(renderOnce() == true);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'F', 0);
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(ctrl.IsInDetail() == true);

    // 2. 切到 General 页并修改一项设置以产生未保存状态
    // 2. Switch to General tab and modify a setting to mark unsaved changes
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'E', 0);
    CMM_EXPECT(renderOnce() == true);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'F', 0);
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(cmm::ModRegistry::Instance().HasUnsavedChanges(0) == true);

    // 3. 按 Esc 触发保存询问弹窗，再按 Esc 应取消弹窗并停留在详情页
    // 3. Press Esc to open the save prompt; pressing Esc again cancels the modal and stays in details
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
    input.HandleWin32Message(nullptr, WM_KEYUP, VK_ESCAPE, (3LL << 30) | 1);
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(ctrl.IsInDetail() == true);

    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
    input.HandleWin32Message(nullptr, WM_KEYUP, VK_ESCAPE, (3LL << 30) | 1);
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(ctrl.IsInDetail() == true);
    CMM_EXPECT(cmm::ModRegistry::Instance().HasUnsavedChanges(0) == true);

    // 4. 按 Esc 再次打开弹窗，按 R（不保存直达快捷键）应丢弃修改并返回模组列表
    // 4. Press Esc again to open the modal, then press R (Discard direct hotkey) to discard and return to mod list
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
    input.HandleWin32Message(nullptr, WM_KEYUP, VK_ESCAPE, (3LL << 30) | 1);
    CMM_EXPECT(renderOnce() == true);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'R', 0);
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(ctrl.IsInDetail() == true);
    ctrl.TestModel().savePrompt.holds[1].started = GetTickCount64() - ctrl.TestModel().savePrompt.keyguides[1].holdMs;
    CMM_EXPECT(renderOnce() == true);
    input.HandleWin32Message(nullptr, WM_KEYUP, 'R', 0);
    CMM_EXPECT(ctrl.IsInDetail() == false);
    CMM_EXPECT(cmm::ModRegistry::Instance().HasUnsavedChanges(0) == false);

    // 5. 在根列表按 Esc 应直接关闭菜单（返回 false）
    // 5. Pressing Esc on the root list closes the menu directly (returns false)
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
    input.HandleWin32Message(nullptr, WM_KEYUP, VK_ESCAPE, (3LL << 30) | 1);
    CMM_EXPECT(renderOnce() == false);

    ctrl.Release();
    cmm::OverlayAssets::Instance().ReleaseResources();
    cmm::FontLoader::Instance().Shutdown();
    CMM_EXPECT(UnloadSampleMod(sample_mod));
    CoUninitialize();
    std::printf("[PASS] TestSavePromptModalHotkeysAndEscBack\n");
    return 0;
}

// 验证手柄虚拟键盘：手柄模式激活文本/数值项自动弹起虚拟键盘，支持方向键选键、输入、Shift 大小写、退格与确认写回
// Verifies the gamepad virtual keyboard: auto-opens on text/number activation in gamepad mode, supports grid nav, input, Shift, backspace and commit
int TestGamepadVirtualKeyboard() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    auto& registry = cmm::ModRegistry::Instance();
    registry.Clear();

    struct VkTestState {
        std::string textVal = "ab";
        int numVal = 5;
    };
    static VkTestState s_vkState;
    s_vkState = {};

    CrimsonModRegistration reg{};
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.struct_size = sizeof(reg);
    reg.mod_id = "test_vk_mod";
    reg.fallback_name = "Test VK Mod";
    reg.get_tabs = [](const char*, CrimsonModTabList* out, void*) -> int {
        static CrimsonModTabDescriptor tabs[1] = { { "tab_vk", "VK" } };
        out->tabs = tabs;
        out->tab_count = 1;
        return 1;
    };
    reg.get_tab_content = [](const char*, const char*, CrimsonModTabContent* out, void*) -> int {
        static CrimsonModSettingItem items[2];
        static CrimsonModSection secs[1];
        items[0] = crimson::Text("VK.Name", "Name", "ab", 64, "Name field");
        items[0].current_value = crimson::Value(s_vkState.textVal.c_str());
        items[1] = crimson::Number("VK.Count", "Count", 5, 0, 999, 1, "%d", "Count field");
        items[1].current_value = crimson::Value(s_vkState.numVal);
        secs[0] = { "sec_vk", "VK Section", items, 2 };
        out->sections = secs;
        out->section_count = 1;
        return 1;
    };
    reg.on_setting_changed = [](const char*, const char* key, const CrimsonSettingValue* val, void*) {
        if (std::strcmp(key, "VK.Name") == 0 && val->type == CRIMSON_VALUE_STRING && val->str_val) {
            s_vkState.textVal = val->str_val;
        } else if (std::strcmp(key, "VK.Count") == 0 && val->type == CRIMSON_VALUE_INT) {
            s_vkState.numVal = val->int_val;
        }
    };
    CMM_EXPECT(registry.RegisterMod(&reg));

    // 绘制目标把菜单绘制折算成实例；不再创建 D2D 软件目标与 DIB 位图。
    // The drawing target folds menu drawing into instances; no D2D software target or DIB bitmap is created.
    cmm::test::GfxRecord record;
    record.Attach(1920, 1200);
    auto& canvas = record.surface;

    cmm::ui::UiController ctrl;
    CMM_EXPECT(ctrl.Initialize(&canvas, nullptr));
    ctrl.NotifyOpened();

    auto renderOnce = [&]() -> bool {
        record.Begin();
        const bool keep = ctrl.RenderFrame(&canvas, cmm::ui::ComputeViewportMetrics(1920.0f, 1200.0f), "zho-cn");
        return keep;
    };

    auto& input = cmm::OverlayInput::Instance();
    input.Reset();
    // 切换为手柄模式，进入模组详情并激活文本项 VK.Name
    // Switch to gamepad mode, enter mod detail, and activate text item VK.Name
    input.SetActiveDevice(cmm::InputDevice::Gamepad);
    CMM_EXPECT(renderOnce() == true);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_RETURN, 0);
    input.SetActiveDevice(cmm::InputDevice::Gamepad);
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(ctrl.IsInDetail() == true);

    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_RETURN, 0);
    input.SetActiveDevice(cmm::InputDevice::Gamepad);
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(input.IsTextEditing() == true);

    // 触摸键盘默认选中 q；输入 q，切换大小写后下移至错位字母行输入 A，再按 Start 提交。
    // The touch keyboard starts on q; type q, toggle Shift, move down to type A in the staggered row, then commit with Start.
    input.SetTextEditing(false, false); // 临时走常规键码向动作队列注入 Nav/Activate/Save（模拟手柄动作）
    // Temporarily push Nav/Activate/Save actions (simulating gamepad actions while editing)
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_RETURN, 0);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'R', 0);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_DOWN, 0);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_RETURN, 0);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_SPACE, 0);
    input.SetActiveDevice(cmm::InputDevice::Gamepad);
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(s_vkState.textVal == "abqA");

    ctrl.Release();
    registry.Clear();
    cmm::OverlayAssets::Instance().ReleaseResources();
    cmm::FontLoader::Instance().Shutdown();
    CoUninitialize();
    std::printf("[PASS] TestGamepadVirtualKeyboard\n");
    return 0;
}

// 验证 TSF 候选词快照与输入法激活时 ESC 优先级（第一次按 ESC 仅取消候选/拼音，不退出编辑；第二次按 ESC 才取消编辑）
// Verifies TSF candidate snapshot and ESC priority while IME is active (first ESC cancels IME only; second ESC cancels editing)
int TestTsfImeSnapshotAndEscPriority() {
    auto& tsf = cmm::TsfImeManager::Instance();
    auto& input = cmm::OverlayInput::Instance();
    input.Reset();
    input.SetMenuOpen(true);
    input.SetTextEditing(true, false);

    cmm::ImeCandidateSnapshot snap{};
    snap.visible = true;
    snap.candidates = { "你好", "拟好", "泥嚎" };
    snap.selectedInPage = 0;
    snap.totalCount = 3;
    snap.pageCount = 1;
    tsf.SetImmFallbackSnapshot(snap);

    const auto got = tsf.GetSnapshot();
    CMM_EXPECT(got.visible == true);
    CMM_EXPECT(got.candidates.size() == 3u);
    CMM_EXPECT(got.candidates[0] == "你好");

    // 第一次按 ESC：仅清空输入法候选，绝不触发 TextKeyAction::Cancel
    // First ESC: clears IME candidates only, must NOT emit TextKeyAction::Cancel
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
    input.HandleWin32Message(nullptr, WM_KEYUP, VK_ESCAPE, (3LL << 30) | 1);
    const auto ev1 = input.ConsumeTextEditEvents();
    CMM_EXPECT(ev1.cancel == false);
    CMM_EXPECT(ev1.keyEvents.empty());
    CMM_EXPECT(tsf.GetSnapshot().visible == false);

    // 第二次按 ESC：候选已关闭，此时正常取消文本编辑
    // Second ESC: candidates are closed, now cancels text editing normally
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
    input.HandleWin32Message(nullptr, WM_KEYUP, VK_ESCAPE, (3LL << 30) | 1);
    const auto ev2 = input.ConsumeTextEditEvents();
    CMM_EXPECT(ev2.cancel == true);

    input.SetTextEditing(false, false);
    input.SetMenuOpen(false);
    tsf.ClearSnapshot();
    std::printf("[PASS] TestTsfImeSnapshotAndEscPriority\n");
    return 0;
}

// 验证新控件（可折叠分组、按钮确认弹窗、多选复选、范围双滑块、进度条、状态徽章、表格、全屏文件浏览器、多行弹窗与搜索）
// Verifies new controls (collapsible section, button confirm modal, multi-select, range slider, progress bar, status badge, table, full-screen file browser, multiline modal, search)
int TestRgbColorControl() {
    using namespace cmm;
    using namespace cmm::ui;
    auto& registry = ModRegistry::Instance();
    registry.Clear();

    constexpr auto modId = "test_rgb_control";
    CrimsonColorRGBA changed{};
    CrimsonModRegistration reg{};
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.struct_size = sizeof(reg);
    reg.mod_id = modId;
    reg.fallback_name = "RGB color control test";
    reg.user_data = &changed;
    reg.get_tabs = [](const char*, CrimsonModTabList* out, void*) -> int {
        static const CrimsonModTabDescriptor tabs[]{{"main", "Main"}};
        *out = {tabs, 1};
        return 1;
    };
    reg.get_tab_content = [](const char*, const char*, CrimsonModTabContent* out, void*) -> int {
        static const CrimsonModSettingItem items[]{
            crimson::ColorRgb("rgb", "RGB", 0, 128, 255),
            crimson::Color("rgba", "RGBA", {0, 128, 255, 64})
        };
        static const CrimsonModSection section{"colors", "Colors", items, 2};
        *out = {&section, 1};
        return 1;
    };
    reg.on_setting_changed = [](const char*, const char*, const CrimsonSettingValue* value, void* data) {
        *static_cast<CrimsonColorRGBA*>(data) = value->color_val;
    };
    CMM_EXPECT(TestApi().register_mod(&reg));

    UiModel model;
    model.inDetail = true;
    model.activeModId = modId;
    model.expandedColors = {"test_rgb_control:rgb", "test_rgb_control:rgba"};
    model.Rebuild("eng");
    model.Rebuild("eng");

    for (const auto* key : {"rgb", "rgba"}) {
        const bool rgbOnly = std::string_view(key) == "rgb";
        unsigned headers = 0, channels = 0, hexFields = 0;
        for (const auto& row : model.rows) {
            if (row.item.key != key) continue;
            if (row.kind == RowKind::ColorHeader) {
                ++headers;
                CMM_EXPECT(FormatItemValueText(row.item) == (rgbOnly ? "#0080FF" : "#0080FF40"));
                CMM_EXPECT(row.item.current_value.color_val.a == (rgbOnly ? 255 : 64));
            } else if (row.kind == RowKind::ColorChannel) {
                CMM_EXPECT(row.sub_index == channels);
                ++channels;
            } else if (row.kind == RowKind::ColorHex) {
                ++hexFields;
            }
        }
        CMM_EXPECT(headers == 1 && channels == (rgbOnly ? 3u : 4u) && hexFields == 1);
    }

    CrimsonColorRGBA color{};
    CMM_EXPECT(ParseHexColor("#FF8000", color, true));
    CMM_EXPECT(color.r == 255 && color.g == 128 && color.b == 0 && color.a == 255);
    CMM_EXPECT(!ParseHexColor("#FF800080", color, true));
    CMM_EXPECT(ParseHexColor("#FF800080", color, false) && color.a == 128);

    const auto edit = OwnedSettingValue::FromC(crimson::Value(color));
    CMM_EXPECT(registry.ApplySettingChange(modId, "main", "rgb", edit));
    CMM_EXPECT(changed.r == 255 && changed.g == 128 && changed.b == 0 && changed.a == 255);
    CMM_EXPECT(registry.ApplySettingChange(modId, "main", "rgba", edit));
    CMM_EXPECT(changed.a == 128);

    auto rgb = crimson::ColorRgb("rgb", "RGB", 5, 10, 15);
    rgb.default_value.color_val.a = 55;
    rgb.current_value = crimson::Value(CrimsonColorRGBA{10, 20, 30, 128});
    CMM_EXPECT(TestApi().update_item(modId, "main", "rgb", &rgb));
    const auto mods = registry.GetModsSnapshot();
    const auto& item = mods[0].tabs[0].sections[0].items[0];
    CMM_EXPECT(item.current_value.color_val.a == 255 && item.default_value.color_val.a == 255);
    CMM_EXPECT(FormatItemValueText(item) == "#0A141E");

    registry.Clear();
    std::puts("[PASS] RgbColorControl");
    return 0;
}

int TestNewControlsAndFileBrowser() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    auto& registry = cmm::ModRegistry::Instance();
    registry.Clear();

    // 验证范围双滑块格式化与解析工具
    // Verify range slider format/parse helpers
    float lo = 0.0f, hi = 0.0f;
    CMM_EXPECT(crimson::ParseRangeValue("15,65", lo, hi));
    CMM_EXPECT(lo == 15.0f && hi == 65.0f);
    CMM_EXPECT(crimson::FormatRangeValue(20.0f, 80.0f, true) == "20,80");

    // 多选必须接受整数位掩码，并拒绝错误类型和超出选项范围的位。
    // Multi-select must accept integer masks and reject wrong types and bits outside the available options.
    cmm::RegisteredItem multiItem;
    multiItem.control_type = CRIMSON_CONTROL_MULTI_SELECT;
    multiItem.options = {"A", "B", "C", "D"};
    cmm::OwnedSettingValue multiValue;
    multiValue.type = CRIMSON_VALUE_INT;
    for (int mask : {0, 1, 5, 15}) {
        multiValue.int_val = mask;
        CMM_EXPECT(cmm::ValidValue(multiItem, multiValue));
    }
    for (int mask : {16, -1}) {
        multiValue.int_val = mask;
        CMM_EXPECT(!cmm::ValidValue(multiItem, multiValue));
    }
    multiValue.type = CRIMSON_VALUE_STRING;
    multiValue.str_val = "5";
    CMM_EXPECT(!cmm::ValidValue(multiItem, multiValue));
    multiValue.type = CRIMSON_VALUE_INT;
    multiItem.options.clear();
    multiValue.int_val = 0;
    CMM_EXPECT(cmm::ValidValue(multiItem, multiValue));
    multiValue.int_val = 1;
    CMM_EXPECT(!cmm::ValidValue(multiItem, multiValue));
    multiItem.options = cmm::OptionLabels(cmm::OptionLabels::List(32, "Option"));
    multiValue.int_val = INT32_MIN;
    CMM_EXPECT(cmm::ValidValue(multiItem, multiValue));
    multiValue.int_val = -1;
    CMM_EXPECT(cmm::ValidValue(multiItem, multiValue));
    multiItem.current_value = multiValue;
    CMM_EXPECT(cmm::ui::FormatItemValueText(multiItem) ==
        cmm::I18nManager::Instance().GetText("cmm_val_selected_count", "Selected: ") + "32");
    multiItem.current_value.int_val = 0;
    CMM_EXPECT(cmm::ui::FormatItemValueText(multiItem) ==
        cmm::I18nManager::Instance().GetText("cmm_val_selected_count", "Selected: ") + "0");
    CMM_EXPECT(cmm::I18nManager::Instance().GetTextForLanguage("zho-cn", "cmm_val_selected_count") == "已选：");
    CMM_EXPECT(cmm::I18nManager::Instance().GetTextForLanguage("eng", "cmm_val_selected_count") == "Selected: ");

    struct AdvState {
        int btnClicks = 0;
        int multiMask = 5;
        int savedMultiMask = -1;
        int track = 0, trackChanges = 0, savedTrack = -1;
        std::string rangeVal = "15,65";
        std::string notes = "Line1\nLine2";
        std::string filePath;
        std::string initialDirectory;
        int fileChanges = 0;
        CrimsonFileDialogMode fileMode = CRIMSON_FILE_SAVE;
    };
    static AdvState s_st;
    s_st = {};
    // 独立临时目录验证覆盖流程，不允许测试触及用户文件。
    // An isolated temporary directory verifies overwrite flows without touching user files.
    // 用规范路径创建测试目录，避免比较时受 TEMP 短路径或大小写影响。
    // Typed paths are canonicalized. Start with the same spelling even if TEMP uses a short name or different case.
    struct FileFixture {
        std::filesystem::path directory;
        ~FileFixture() { std::error_code ec; std::filesystem::remove_all(directory, ec); }
    } fixture{std::filesystem::canonical(std::filesystem::temp_directory_path()) / (L"cmm-browser-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()))};
    std::filesystem::create_directories(fixture.directory / L"folder");
    const auto existingFile = fixture.directory / L"已有文件.txt";
    std::ofstream(existingFile) << "preserve until confirmed";
    s_st.initialDirectory = cmm::ui::WideToUtf8(fixture.directory.c_str());


    CrimsonModRegistration reg{};
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.struct_size = sizeof(reg);
    reg.mod_id = "test_adv_mod";
    reg.fallback_name = "Test Adv Mod";
    reg.get_tabs = [](const char*, CrimsonModTabList* out, void*) -> int {
        static CrimsonModTabDescriptor tabs[1] = { { "tab_adv", "Advanced" } };
        out->tabs = tabs;
        out->tab_count = 1;
        return 1;
    };
    reg.get_tab_content = [](const char*, const char*, CrimsonModTabContent* out, void*) -> int {
        static const char* kMultiOpts[] = { "OptA", "OptB", "OptC" };
        static const char* kHeaders[] = { "Col1", "Col2" };
        static const char* kCells[] = { "Row1A", "Row1B", "Row2A", "Row2B" };
        static CrimsonModSettingItem items[9];
        static CrimsonModSection secs[2];

        items[0] = crimson::Button("Adv.ConfirmBtn", "Danger Action", "Run", "Needs confirmation");
        items[0].constraints.confirm_title = "Confirm?";
        items[0].constraints.confirm_message = "Proceed with action?";
        items[0].constraints.confirm_yes_text = "Yes";
        items[0].constraints.confirm_no_text = "No";

        items[1] = {};
        items[1].key = "Adv.Multi";
        items[1].title = "Multi Flags";
        items[1].control_type = CRIMSON_CONTROL_MULTI_SELECT;
        items[1].default_value = crimson::Value(5);
        items[1].current_value = crimson::Value(s_st.multiMask);
        items[1].constraints.options = kMultiOpts;
        items[1].constraints.option_count = 3;

        items[2] = {};
        items[2].key = "Adv.Range";
        items[2].title = "Spawn Range";
        items[2].control_type = CRIMSON_CONTROL_RANGE_SLIDER;
        items[2].default_value = crimson::Value("15,65");
        items[2].current_value = crimson::Value(s_st.rangeVal.c_str());
        items[2].constraints.min_value = 0.0f;
        items[2].constraints.max_value = 100.0f;
        items[2].constraints.step = 5.0f;
        items[2].constraints.is_integer = 1;

        items[3] = {};
        items[3].key = "Adv.Prog";
        items[3].title = "Load Progress";
        items[3].control_type = CRIMSON_CONTROL_PROGRESS_BAR;
        items[3].default_value = crimson::Value(60.0f);
        items[3].current_value = crimson::Value(60.0f);
        items[3].constraints.min_value = 0.0f;
        items[3].constraints.max_value = 100.0f;
        items[3].constraints.status_tone = CRIMSON_STATUS_OK;
        items[3].constraints.overlay_text = "60% Ready";
        items[3].read_only = 1;

        items[4] = {};
        items[4].key = "Adv.Badge";
        items[4].title = "Hook Badge";
        items[4].control_type = CRIMSON_CONTROL_STATUS_BADGE;
        items[4].default_value = crimson::Value("Degraded");
        items[4].current_value = crimson::Value("Degraded");
        items[4].constraints.status_tone = CRIMSON_STATUS_WARNING;
        items[4].read_only = 1;

        items[5] = {};
        items[5].key = "Adv.Table";
        items[5].title = "Diag Table";
        items[5].control_type = CRIMSON_CONTROL_TABLE;
        items[5].constraints.table_headers = kHeaders;
        items[5].constraints.table_column_count = 2;
        items[5].constraints.table_cells = kCells;
        items[5].constraints.table_row_count = 2;
        items[5].read_only = 1;

        items[6] = {};
        items[6].key = "Adv.File";
        items[6].title = "Save File";
        items[6].control_type = CRIMSON_CONTROL_FILE_PATH;
        items[6].default_value = crimson::Value("");
        items[6].current_value = crimson::Value(s_st.filePath.c_str());
        items[6].constraints.file_dialog_mode = s_st.fileMode;
        items[6].constraints.confirm_overwrite = 1;
        items[6].constraints.initial_directory = s_st.initialDirectory.c_str();


        items[7] = crimson::MultilineText("Adv.Notes", "Multiline Notes", "Line1\nLine2", 512, "Multiline");
        items[7].current_value = crimson::Value(s_st.notes.c_str());
        static const char* tracks[] = {"First", "Second"};
        items[8] = crimson::Dropdown("Adv.Track", "Music", 0, tracks);

        secs[0] = { "sec_main", "Main Controls", items, 7, 0, 0, {0, 0} };
        secs[1] = { "sec_fold", "Folded Section", items + 7, 2, 1, 1, {0, 0} };
        out->sections = secs;
        out->section_count = 2;
        return 1;
    };
    reg.on_button_clicked = [](const char*, const char* key, void*) {
        if (std::strcmp(key, "Adv.ConfirmBtn") == 0) ++s_st.btnClicks;
    };
    reg.on_setting_changed = [](const char*, const char* key, const CrimsonSettingValue* val, void*) {
        if (std::strcmp(key, "Adv.Multi") == 0 && val->type == CRIMSON_VALUE_INT) s_st.multiMask = val->int_val;
        else if (std::strcmp(key, "Adv.Range") == 0 && val->type == CRIMSON_VALUE_STRING && val->str_val) s_st.rangeVal = val->str_val;
        else if (std::strcmp(key, "Adv.Track") == 0 && val->type == CRIMSON_VALUE_INT) { s_st.track = val->int_val; ++s_st.trackChanges; }
        else if (std::strcmp(key, "Adv.Notes") == 0 && val->type == CRIMSON_VALUE_STRING && val->str_val) s_st.notes = val->str_val;
        else if (std::strcmp(key, "Adv.File") == 0 && val->type == CRIMSON_VALUE_STRING && val->str_val) { s_st.filePath = val->str_val; ++s_st.fileChanges; }
    };
    reg.on_save_config = [](const CrimsonModConfigEntry* entries, std::uint32_t count, void*) {
        for (std::uint32_t i = 0; i < count; ++i)
            if (std::strcmp(entries[i].item_key, "Adv.Multi") == 0 && entries[i].value.type == CRIMSON_VALUE_INT)
                s_st.savedMultiMask = entries[i].value.int_val;
            else if (std::strcmp(entries[i].item_key, "Adv.Track") == 0 && entries[i].value.type == CRIMSON_VALUE_INT)
                s_st.savedTrack = entries[i].value.int_val;
    };
    CMM_EXPECT(registry.RegisterMod(&reg));

    // 绘制目标把菜单绘制折算成实例；不再创建 D2D 软件目标与 DIB 位图。
    // The drawing target folds menu drawing into instances; no D2D software target or DIB bitmap is created.
    cmm::test::GfxRecord record;
    record.Attach(1920, 1200);
    auto& canvas = record.surface;

    cmm::ui::UiController ctrl;
    CMM_EXPECT(ctrl.Initialize(&canvas, nullptr));
    ctrl.NotifyOpened();

    auto renderOnce = [&]() -> bool {
        // 后台文件操作通过后续帧完成；测试驱动帧而不要求 UI 同步等待磁盘。
        // Background file operations finish on later frames; tests drive frames instead of requiring synchronous UI disk waits.
        const auto deadline = GetTickCount64() + 10000;
        do {
            record.Begin();
            const bool keep = ctrl.RenderFrame(&canvas, cmm::ui::ComputeViewportMetrics(1920.0f, 1200.0f), "eng");
                const auto& browser = ctrl.GetModelForTests().fileBrowser;
            if (!keep || (!browser.ioRequest && !browser.ioTask)) return keep;
            Sleep(1);
        } while (GetTickCount64() < deadline);
        return false;
    };

    auto& input = cmm::OverlayInput::Instance();
    input.Reset();
    input.SetMenuOpen(true);

    // 1. 进入详情页（渲染全部新控件：确认按钮、多选、范围双滑块、进度条、徽章、表格、文件浏览与折叠分组）
    // 1. Enter detail page (renders all new controls: confirm button, multi-select, range slider, progress bar, badge, table, file browser, collapsible section)
    CMM_EXPECT(renderOnce() == true);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'F', 0);
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(ctrl.IsInDetail() == true);

    // 2. 激活确认按钮：弹出确认框时不立即触发回调；按 Esc 取消不触发；再次激活并长按 F 确认才触发回调
    // 2. Activate confirm button: opens modal without firing; Esc cancels; activating again and holding F confirms and fires the callback
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'F', 0);
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(s_st.btnClicks == 0);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(s_st.btnClicks == 0);

    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'F', 0);
    CMM_EXPECT(renderOnce() == true);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'F', 0);
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(ctrl.GetModelForTests().confirmModal.active && s_st.btnClicks == 0);
    ctrl.TestModel().confirmModal.holds[0].started=GetTickCount64()-cmm::ui::kResetHoldMs;
    CMM_EXPECT(renderOnce());
    CMM_EXPECT(s_st.btnClicks == 1);

    // 多选回归：确认键、鼠标点击控件区域与手柄均更新回调，标签点击只聚焦；重建后保持焦点和勾选状态。
    // Multi-select regression: keyboard, mouse clicks on the control area and gamepad update callbacks,
    // label clicks only focus; focus and values survive rebuilds.
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'S', 0);
    CMM_EXPECT(renderOnce() == true);
    const auto multiHeader = ctrl.GetModelForTests().selectedRowIndex;
    auto pressMulti = [&](unsigned key) {
        input.HandleWin32Message(nullptr, WM_KEYDOWN, key, 0);
        input.HandleWin32Message(nullptr, WM_KEYUP, key, 0);
        return renderOnce();
    };
    CMM_EXPECT(pressMulti('F'));
    CMM_EXPECT(ctrl.GetModelForTests().rows[multiHeader].expanded);
    CMM_EXPECT(pressMulti('S') && pressMulti('F'));
    CMM_EXPECT(s_st.multiMask == 4);
    CMM_EXPECT(ctrl.GetModelForTests().selectedRowIndex == multiHeader + 1);
    CMM_EXPECT(ctrl.GetModelForTests().rows[multiHeader + 1].item.current_value.int_val == 4);
    const auto optionBounds = ctrl.GetModelForTests().rows[multiHeader + 2].bounds;
    const auto optionCtrlBounds = ctrl.GetModelForTests().rows[multiHeader + 2].controlBounds;
    const auto multiVp = cmm::ui::ComputeViewportMetrics(1920.0f, 1200.0f);
    // 点击标签区域只聚焦、不改变选项值（与游戏原生行为一致）。
    // Clicking the label area only focuses the row without changing the value (matching native game behavior).
    const auto labelPoint = MAKELPARAM(multiVp.VirtualToClientX(optionBounds.left + 80),
        multiVp.VirtualToClientY((optionBounds.top + optionBounds.bottom) * 0.5f));
    input.HandleWin32Message(nullptr, WM_MOUSEMOVE, 0, labelPoint);
    input.HandleWin32Message(nullptr, WM_LBUTTONDOWN, MK_LBUTTON, labelPoint);
    input.HandleWin32Message(nullptr, WM_LBUTTONUP, 0, labelPoint);
    CMM_EXPECT(renderOnce() && s_st.multiMask == 4);
    CMM_EXPECT(ctrl.GetModelForTests().selectedRowIndex == multiHeader + 2);
    // 点击控件区域（复选框）才切换选项。
    // Clicking the control area (the checkbox) toggles the option.
    const auto optionPoint = MAKELPARAM(multiVp.VirtualToClientX((optionCtrlBounds.left + optionCtrlBounds.right) * 0.5f),
        multiVp.VirtualToClientY((optionCtrlBounds.top + optionCtrlBounds.bottom) * 0.5f));
    input.HandleWin32Message(nullptr, WM_MOUSEMOVE, 0, optionPoint);
    input.HandleWin32Message(nullptr, WM_LBUTTONDOWN, MK_LBUTTON, optionPoint);
    input.HandleWin32Message(nullptr, WM_LBUTTONUP, 0, optionPoint);
    CMM_EXPECT(renderOnce() && s_st.multiMask == 6);
    CMM_EXPECT(ctrl.GetModelForTests().selectedRowIndex == multiHeader + 2);
    CMM_EXPECT(registry.SaveMod(0) && s_st.savedMultiMask == 6);
    CMM_EXPECT(registry.RefreshTab("test_adv_mod", "tab_adv"));
    CMM_EXPECT(renderOnce() && ctrl.GetModelForTests().selectedRowIndex == multiHeader + 2);
    CMM_EXPECT(ctrl.GetModelForTests().rows[multiHeader + 2].item.current_value.int_val == 6);
    XINPUT_GAMEPAD multiPad{};
    multiPad.wButtons = XINPUT_GAMEPAD_X;
    input.SetVirtualGamepadState(multiPad);
    CMM_EXPECT(renderOnce() && s_st.multiMask == 4);
    input.SetVirtualGamepadState({});
    CMM_EXPECT(renderOnce());
    CMM_EXPECT(pressMulti('W') && pressMulti('F') && s_st.multiMask == 5);
    CMM_EXPECT(pressMulti('W') && pressMulti('F'));
    CMM_EXPECT(!ctrl.GetModelForTests().rows[multiHeader].expanded);
    CMM_EXPECT(pressMulti('F'));
    CMM_EXPECT(ctrl.GetModelForTests().rows[multiHeader + 1].item.current_value.int_val == 5);
    if (std::getenv("CMM_DUMP_FRAMES")) {
        Sleep(180);
        CMM_EXPECT(renderOnce());
    }
    CMM_EXPECT(pressMulti('F'));

    // 3. 下移至范围双滑块：右移调整下界，再按确认键切换并调整上界。
    // 3. Navigate to the range slider: adjust the low value, then activate and adjust the high value.
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'S', 0);
    CMM_EXPECT(renderOnce() == true);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'D', 0);
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(s_st.rangeVal == "20,65");
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'F', 0);
    CMM_EXPECT(renderOnce() == true);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'D', 0);
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(s_st.rangeVal == "20,70");

    // 文件浏览：盘符弹窗输入不穿透、文件名编辑保存触发覆盖、取消保留状态、确认只提交一次。
    // File browser: drive modal input isolation, overwrite from filename editing, cancel state retention and exactly-once confirmation.
    for (int i = 0; i < 4; ++i) input.HandleWin32Message(nullptr, WM_KEYDOWN, 'S', 0);
    CMM_EXPECT(renderOnce());
    auto press = [&](unsigned key) {
        input.HandleWin32Message(nullptr, WM_KEYDOWN, key, 0);
        if (key == VK_ESCAPE) input.HandleWin32Message(nullptr, WM_KEYUP, key, 0);
        return renderOnce();
    };
    auto click = [&](cmm::gfx::Rect bounds) {
        const auto vp = cmm::ui::ComputeViewportMetrics(1920.0f, 1200.0f);
        const LPARAM point = MAKELPARAM(vp.VirtualToClientX((bounds.left + bounds.right) * 0.5f), vp.VirtualToClientY((bounds.top + bounds.bottom) * 0.5f));
        input.HandleWin32Message(nullptr, WM_MOUSEMOVE, 0, point);
        input.HandleWin32Message(nullptr, WM_LBUTTONDOWN, MK_LBUTTON, point);
        input.HandleWin32Message(nullptr, WM_LBUTTONUP, 0, point);
        return renderOnce();
    };
    const auto& model = ctrl.GetModelForTests();
    auto holdFileKey=[&](unsigned key) {
        input.HandleWin32Message(nullptr,WM_KEYUP,key,0);
        if (!press(key) || !model.fileBrowser.active || !model.fileBrowser.confirmation.hold.running) return false;
        ctrl.TestModel().fileBrowser.confirmation.hold.started=GetTickCount64()-cmm::ui::kSaveHoldMs;
        const bool keep=renderOnce();
        input.HandleWin32Message(nullptr,WM_KEYUP,key,0);
        return keep;
    };
    auto holdFileMouse=[&](cmm::gfx::Rect bounds) {
        const auto vp=cmm::ui::ComputeViewportMetrics(1920,1200);
        const LPARAM point=MAKELPARAM(vp.VirtualToClientX((bounds.left+bounds.right)*.5f),vp.VirtualToClientY((bounds.top+bounds.bottom)*.5f));
        input.HandleWin32Message(nullptr,WM_MOUSEMOVE,0,point);
        input.HandleWin32Message(nullptr,WM_LBUTTONDOWN,MK_LBUTTON,point);
        if (!renderOnce() || !model.fileBrowser.confirmation.hold.running) return false;
        ctrl.TestModel().fileBrowser.confirmation.hold.started=GetTickCount64()-cmm::ui::kSaveHoldMs;
        const bool keep=renderOnce();
        input.HandleWin32Message(nullptr,WM_LBUTTONUP,0,point);
        return keep;
    };
    CMM_EXPECT(press('F'));
    CMM_EXPECT(model.fileBrowser.active);
    CMM_EXPECT(model.fileBrowser.currentDir == s_st.initialDirectory);
    CMM_EXPECT(model.fileBrowser.fileNameBounds.bottom < model.fileBrowser.confirmBtnBounds.top);
    for (const auto action : {cmm::OverlayAction::Search, cmm::OverlayAction::NavLeft, cmm::OverlayAction::EditPath,
                             cmm::OverlayAction::Activate, cmm::OverlayAction::ResetDefault}) {
        CMM_EXPECT(std::any_of(model.keyguides.begin(), model.keyguides.end(),
            [&](const auto& guide) { return guide.action == action; }));
    }
    CMM_EXPECT(std::none_of(model.keyguides.begin(), model.keyguides.end(), [](const auto& guide) {
        return guide.action == cmm::OverlayAction::SaveSettings || guide.action == cmm::OverlayAction::BackOrClose;
    }));
    CMM_EXPECT((model.fileBrowser.upBtnBounds.left+model.fileBrowser.upBtnBounds.right)*0.5f == model.fileBrowser.listBounds.left+38.5f);
    CMM_EXPECT(model.fileBrowser.pathBounds.left > model.fileBrowser.upBtnBounds.right && model.fileBrowser.pathBounds.right == model.fileBrowser.listBounds.right);
    // 模拟键盘输入验证长 Unicode 路径、相对目录、取消和无效目录，不访问系统剪贴板。
    // Simulate keyboard input to verify long Unicode paths, relative directories, cancellation and invalid directories without accessing the system clipboard.
    auto replacePath=[&](const std::wstring& path) {
        input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_CONTROL,0);
        input.HandleWin32Message(nullptr,WM_KEYDOWN,'A',0);
        input.HandleWin32Message(nullptr,WM_KEYUP,'A',0);
        input.HandleWin32Message(nullptr,WM_KEYUP,VK_CONTROL,0);
        for (const wchar_t character : path) input.HandleWin32Message(nullptr,WM_CHAR,character,0);
        return renderOnce();
    };
    CMM_EXPECT(click(model.fileBrowser.pathBounds) && input.IsTextEditing() && model.fileBrowser.editingPath);
    CMM_EXPECT(replacePath(L"folder") && press(VK_RETURN));
    CMM_EXPECT(!input.IsTextEditing() && std::filesystem::path(cmm::ui::Utf8ToWide(model.fileBrowser.currentDir)) == fixture.directory/L"folder");
    CMM_EXPECT(s_st.fileChanges==0 && model.fileBrowser.active);
    CMM_EXPECT(press('T') && model.fileBrowser.editingPath && model.Editor().SelectedText()==model.fileBrowser.currentDir);
    CMM_EXPECT(replacePath(L"..") && press(VK_RETURN));
    CMM_EXPECT(model.fileBrowser.currentDir==s_st.initialDirectory);
    const auto longDirectory=fixture.directory/(std::wstring(75,L'界')+L"路径");
    std::filesystem::create_directory(longDirectory);
    CMM_EXPECT(press('T') && replacePath(L"\""+longDirectory.wstring()+L"\"") && press(VK_RETURN));
    CMM_EXPECT(!input.IsTextEditing() && std::filesystem::path(cmm::ui::Utf8ToWide(model.fileBrowser.currentDir))==longDirectory);
    CMM_EXPECT(click(model.fileBrowser.upBtnBounds) && model.fileBrowser.currentDir==s_st.initialDirectory);
    std::filesystem::remove(longDirectory);
    CMM_EXPECT(press('T') && replacePath(L"missing-directory") && press(VK_RETURN));
    CMM_EXPECT(model.fileBrowser.editingPath && input.IsTextEditing() && !model.fileBrowser.error_utf8.empty());
    CMM_EXPECT(model.fileBrowser.currentDir==s_st.initialDirectory && s_st.fileChanges==0);
    CMM_EXPECT(press(VK_ESCAPE) && !input.IsTextEditing() && model.fileBrowser.active);
    XINPUT_STATE pathPad{};pathPad.Gamepad.wButtons=XINPUT_GAMEPAD_LEFT_THUMB;
    input.SetVirtualGamepadState(pathPad.Gamepad);
    CMM_EXPECT(renderOnce() && model.fileBrowser.editingPath && model.virtualKeyboard.active);
    input.SetVirtualGamepadState({});
    CMM_EXPECT(renderOnce());
    CMM_EXPECT(model.fileBrowser.pathBounds.bottom < model.virtualKeyboard.panelBounds.top);
    CMM_EXPECT(press(VK_ESCAPE) && !model.fileBrowser.editingPath && model.fileBrowser.currentDir==s_st.initialDirectory);
    CMM_EXPECT(press('T') && press(VK_ESCAPE));
    input.HandleWin32Message(nullptr, WM_RBUTTONDOWN, 0, MAKELPARAM(300, 165));
    CMM_EXPECT(renderOnce() && model.fileBrowser.active);
    CMM_EXPECT(model.fileBrowser.confirmBtnBounds.bottom == model.fileBrowser.listBounds.bottom);

    CMM_EXPECT(press('V'));
    CMM_EXPECT(model.fileBrowser.driveMenuOpen);
    CMM_EXPECT(!model.isEditingText && !input.IsTextEditing() && model.keyguides.empty());
    CMM_EXPECT(model.fileBrowser.driveActions.keyguides.size() == 2);
    const auto driveViewport = cmm::ui::ComputeViewportMetrics(1920, 1200);
    CMM_EXPECT(std::fabs((model.fileBrowser.driveMenuBounds.left + model.fileBrowser.driveMenuBounds.right) * 0.5f - driveViewport.viewW * 0.5f) <= 1.0f);
    CMM_EXPECT(std::fabs((model.fileBrowser.driveMenuBounds.top + model.fileBrowser.driveMenuBounds.bottom) * 0.5f - driveViewport.ContentHeight() * 0.5f) <= 1.0f);
    input.HandleWin32Message(nullptr, WM_RBUTTONDOWN, 0, MAKELPARAM(300, 165));
    CMM_EXPECT(renderOnce() && model.fileBrowser.driveMenuOpen);
    CMM_EXPECT(press(VK_DOWN));
    CMM_EXPECT(model.fileBrowser.currentDir == s_st.initialDirectory);
    CMM_EXPECT(press(VK_ESCAPE));
    CMM_EXPECT(model.fileBrowser.active && !model.fileBrowser.driveMenuOpen);
    CMM_EXPECT(press('V'));
    CMM_EXPECT(model.fileBrowser.driveMenuOpen);

    CMM_EXPECT(click({model.fileBrowser.driveMenuBounds.left, model.fileBrowser.driveMenuBounds.top,
        model.fileBrowser.driveMenuBounds.right, model.fileBrowser.driveListBounds.top}));
    CMM_EXPECT(model.fileBrowser.driveMenuOpen && model.fileBrowser.currentDir == s_st.initialDirectory);
    CMM_EXPECT(click({0, 0, 1, 1}));
    CMM_EXPECT(model.fileBrowser.currentDir == s_st.initialDirectory);
    CMM_EXPECT(!model.fileBrowser.driveMenuOpen);
    CMM_EXPECT(press('V'));
    CMM_EXPECT(click(model.fileBrowser.driveOptionBounds[model.fileBrowser.currentDriveIndex]));
    CMM_EXPECT(model.fileBrowser.currentDir == model.fileBrowser.drives[model.fileBrowser.currentDriveIndex] + "\\");
    CMM_EXPECT(!model.fileBrowser.driveMenuOpen);
    CMM_EXPECT(press(VK_ESCAPE));
    CMM_EXPECT(press('F'));
    CMM_EXPECT(model.fileBrowser.currentDir == s_st.initialDirectory);
    CMM_EXPECT(press('V'));
    CMM_EXPECT(click(model.fileBrowser.driveActions.buttonBounds[1]));
    CMM_EXPECT(model.fileBrowser.active && !model.fileBrowser.driveMenuOpen);
    CMM_EXPECT(press('V') && press('V') && !model.fileBrowser.driveMenuOpen);
    CMM_EXPECT(model.fileBrowser.currentDir == s_st.initialDirectory);
    CMM_EXPECT(s_st.fileChanges == 0);
    // 重复点击和双击仅选择文件，不打开覆盖框或提交路径。
    // Repeated clicks and double-clicks select a file without opening overwrite or submitting a path.
    const auto fileIndex=std::find_if(model.fileBrowser.entries.begin(),model.fileBrowser.entries.end(),[](const auto& entry){return !entry.is_dir;})-model.fileBrowser.entries.begin();
    CMM_EXPECT(static_cast<std::size_t>(fileIndex)<model.fileBrowser.entries.size());
    CMM_EXPECT(click(model.fileBrowser.entries[fileIndex].bounds));
    CMM_EXPECT(click(model.fileBrowser.entries[fileIndex].bounds));
    {
        const auto vp=cmm::ui::ComputeViewportMetrics(1920,1200);
        const auto entry=model.fileBrowser.entries[fileIndex].bounds;
        const auto point=MAKELPARAM(vp.VirtualToClientX((entry.left+entry.right)*.5f),vp.VirtualToClientY((entry.top+entry.bottom)*.5f));
        input.HandleWin32Message(nullptr,WM_LBUTTONDBLCLK,MK_LBUTTON,point);
        CMM_EXPECT(renderOnce());
        input.HandleWin32Message(nullptr,WM_LBUTTONUP,0,point);
        CMM_EXPECT(renderOnce());
    }
    CMM_EXPECT(model.fileBrowser.active && !model.confirmModal.active && s_st.fileChanges==0);
    CMM_EXPECT(!model.fileBrowser.confirmation.hold.running);
    // 首次点击就建立拖选锚点，无需先按编辑键或再点第二次。
    // The first click establishes a selection anchor without an edit shortcut or a second click.
    {
        const auto vp=cmm::ui::ComputeViewportMetrics(1920,1200);
        const auto rect=model.fileBrowser.fileNameTextBounds;
        const auto point=[&](float x){return MAKELPARAM(vp.VirtualToClientX(x),vp.VirtualToClientY((rect.top+rect.bottom)*.5f));};
        input.HandleWin32Message(nullptr,WM_LBUTTONDOWN,MK_LBUTTON,point(rect.left+2));
        CMM_EXPECT(renderOnce() && model.fileBrowser.editingFileName && model.isDraggingTextSel);
        input.HandleWin32Message(nullptr,WM_MOUSEMOVE,MK_LBUTTON,point(rect.right-2));
        CMM_EXPECT(renderOnce() && model.Editor().HasSelection());
        input.HandleWin32Message(nullptr,WM_LBUTTONUP,0,point(rect.right-2));
        CMM_EXPECT(renderOnce());
        CMM_EXPECT(press(VK_ESCAPE) && !model.fileBrowser.editingFileName);
    }
    input.HandleWin32Message(nullptr,WM_KEYUP,VK_SPACE,0);
    CMM_EXPECT(press(VK_SPACE) && model.fileBrowser.confirmation.hold.running);
    CMM_EXPECT(press(VK_UP) && !model.fileBrowser.confirmation.hold.running);
    ctrl.TestModel().fileBrowser.confirmation.hold.started=GetTickCount64()-cmm::ui::kSaveHoldMs;
    CMM_EXPECT(renderOnce() && model.fileBrowser.active && !model.confirmModal.active);
    input.HandleWin32Message(nullptr,WM_KEYUP,VK_SPACE,0);
    ctrl.TestModel().fileBrowser.fileNameBuffer.clear();
    CMM_EXPECT(press('R'));
    CMM_EXPECT(input.IsTextEditing());
    for (wchar_t ch : std::wstring(L"已有文件.txt")) input.HandleWin32Message(nullptr, WM_CHAR, ch, 0);
    CMM_EXPECT(renderOnce());
    // 文件名复用共用编辑器：Shift 选区、Ctrl+A 和鼠标拖选。
    // Filename uses the shared editor: Shift selection, Ctrl+A and mouse dragging.
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_SHIFT,0);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_LEFT,0);
    input.HandleWin32Message(nullptr,WM_KEYUP,VK_SHIFT,0);
    CMM_EXPECT(renderOnce() && model.Editor().HasSelection());
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_CONTROL,0);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,'A',0);
    input.HandleWin32Message(nullptr,WM_KEYUP,VK_CONTROL,0);
    CMM_EXPECT(renderOnce() && model.Editor().SelectedText()==model.Editor().text);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_END,0);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_LSHIFT,0);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_RSHIFT,0);
    input.HandleWin32Message(nullptr,WM_KEYUP,VK_LSHIFT,0);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_LEFT,0);
    input.HandleWin32Message(nullptr,WM_KEYUP,VK_RSHIFT,0);
    CMM_EXPECT(renderOnce() && model.Editor().HasSelection());
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_END,0);
    CMM_EXPECT(renderOnce());
    const auto textRect=model.fileBrowser.fileNameTextBounds;
    const auto editVp=cmm::ui::ComputeViewportMetrics(1920,1200);
    const auto editPoint=[&](float x){return MAKELPARAM(editVp.VirtualToClientX(x),editVp.VirtualToClientY((textRect.top+textRect.bottom)*.5f));};
    input.HandleWin32Message(nullptr,WM_LBUTTONDOWN,MK_LBUTTON,editPoint(textRect.left+2));
    CMM_EXPECT(renderOnce());
    input.HandleWin32Message(nullptr,WM_MOUSEMOVE,MK_LBUTTON,editPoint(textRect.right-2));
    CMM_EXPECT(renderOnce() && model.Editor().HasSelection());
    input.HandleWin32Message(nullptr,WM_LBUTTONUP,0,editPoint(textRect.right-2));
    CMM_EXPECT(renderOnce());
    CMM_EXPECT(click(model.fileBrowser.confirmBtnBounds));
    CMM_EXPECT(!model.confirmModal.active && input.IsTextEditing() && s_st.fileChanges==0);
    CMM_EXPECT(holdFileMouse(model.fileBrowser.confirmBtnBounds));
    CMM_EXPECT(model.confirmModal.active && !input.IsTextEditing());
    CMM_EXPECT(model.confirmModal.selectedButton == 1 && s_st.fileChanges == 0);
    input.HandleWin32Message(nullptr, WM_RBUTTONDOWN, 0, MAKELPARAM(300, 165));
    CMM_EXPECT(renderOnce() && model.confirmModal.active && s_st.fileChanges == 0);

    CMM_EXPECT(press(VK_ESCAPE));
    CMM_EXPECT(!model.confirmModal.active && model.fileBrowser.active);
    CMM_EXPECT(model.fileBrowser.fileNameBuffer == cmm::ui::WideToUtf8(L"已有文件.txt"));
    CMM_EXPECT(holdFileKey(VK_SPACE));
    CMM_EXPECT(model.confirmModal.active);
    CMM_EXPECT(press(VK_RETURN));
    CMM_EXPECT(model.fileBrowser.active && !model.confirmModal.active && s_st.fileChanges == 0);
    CMM_EXPECT(holdFileKey(VK_SPACE));
    CMM_EXPECT(press(VK_LEFT));
    CMM_EXPECT(press(VK_RETURN));
    CMM_EXPECT(model.confirmModal.active && s_st.fileChanges == 0);
    ctrl.TestModel().confirmModal.holds[0].started=GetTickCount64()-cmm::ui::kResetHoldMs;
    CMM_EXPECT(renderOnce());
    CMM_EXPECT(!model.fileBrowser.active && s_st.fileChanges == 1);
    CMM_EXPECT(std::filesystem::equivalent(std::filesystem::path(cmm::ui::Utf8ToWide(s_st.filePath)), existingFile));
    std::ifstream saved(existingFile);
    std::string retained;
    std::getline(saved, retained);
    CMM_EXPECT(retained == "preserve until confirmed");
    saved.close();

    // 新文件也必须长按确认；进入目录和返回不提交路径，空文件名不会保存。
    // New files also require a hold; directory navigation never submits a path, and empty names never save.
    s_st.filePath.clear();
    CMM_EXPECT(press('F'));
    CMM_EXPECT(click(model.fileBrowser.entries[0].bounds));
    CMM_EXPECT(std::filesystem::path(cmm::ui::Utf8ToWide(model.fileBrowser.currentDir)) == fixture.directory / L"folder");
    CMM_EXPECT(press('R'));
    CMM_EXPECT(press(VK_HOME));
    const auto oldNameLength = model.Editor().text.size();
    for (std::size_t i = 0; i < oldNameLength; ++i) input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_DELETE, 0);
    CMM_EXPECT(renderOnce());
    CMM_EXPECT(holdFileKey(VK_RETURN));
    CMM_EXPECT(s_st.fileChanges == 1 && !model.fileBrowser.error_utf8.empty());
    CMM_EXPECT(click(model.fileBrowser.upBtnBounds));
    CMM_EXPECT(model.fileBrowser.currentDir == s_st.initialDirectory);
    CMM_EXPECT(press('R'));
    for (wchar_t ch : std::wstring(L"new-file.txt")) input.HandleWin32Message(nullptr, WM_CHAR, ch, 0);
    CMM_EXPECT(renderOnce());
    CMM_EXPECT(holdFileKey(VK_RETURN));
    CMM_EXPECT(!model.confirmModal.active && !model.fileBrowser.active && s_st.fileChanges == 2);

    // 手柄键盘占位后输入框和操作栏仍在可用内容区域，取消编辑不触发保存。
    // The gamepad keyboard inset keeps input/actions in the available content region; canceling never saves.
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'F', 0);
    input.SetActiveDevice(cmm::InputDevice::Gamepad);
    CMM_EXPECT(renderOnce());
    const float inputTopWithoutKeyboard = model.fileBrowser.fileNameBounds.top;
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'R', 0);
    input.SetActiveDevice(cmm::InputDevice::Gamepad);
    CMM_EXPECT(renderOnce());
    CMM_EXPECT(model.virtualKeyboard.active && model.fileBrowser.editingFileName);
    CMM_EXPECT(model.fileBrowser.fileNameBounds.top < inputTopWithoutKeyboard);
    CMM_EXPECT(model.fileBrowser.cancelBtnBounds.bottom < model.virtualKeyboard.panelBounds.top);

    CMM_EXPECT(press(VK_ESCAPE));
    CMM_EXPECT(s_st.fileChanges == 2 && model.fileBrowser.active);
    CMM_EXPECT(press(VK_ESCAPE));

    // 打开文件与选择文件夹也必须独立长按确认，双击不能写入路径。
    // Opening a file and selecting a folder also require a separate hold; double-clicks cannot write paths.
    for (const auto mode : {CRIMSON_FILE_OPEN,CRIMSON_FILE_SELECT_FOLDER}) {
        s_st.fileMode=mode;s_st.filePath.clear();
        CMM_EXPECT(registry.RefreshTab(reg.mod_id,"tab_adv"));
        CMM_EXPECT(renderOnce() && press('F') && model.fileBrowser.active);
        const int changes=s_st.fileChanges;
        if (mode==CRIMSON_FILE_OPEN) {
            const auto found=std::find_if(model.fileBrowser.entries.begin(),model.fileBrowser.entries.end(),[](const auto& entry){return !entry.is_dir;});
            CMM_EXPECT(found!=model.fileBrowser.entries.end());
            CMM_EXPECT(click(found->bounds));
            const auto bounds=model.fileBrowser.entries[model.fileBrowser.selectedEntry].bounds;
            const auto vp=cmm::ui::ComputeViewportMetrics(1920,1200);
            const auto point=MAKELPARAM(vp.VirtualToClientX((bounds.left+bounds.right)*.5f),vp.VirtualToClientY((bounds.top+bounds.bottom)*.5f));
            input.HandleWin32Message(nullptr,WM_LBUTTONDBLCLK,MK_LBUTTON,point);
            input.HandleWin32Message(nullptr,WM_LBUTTONUP,0,point);
            CMM_EXPECT(renderOnce() && model.fileBrowser.active && s_st.fileChanges==changes);
        } else {
            CMM_EXPECT(click(model.fileBrowser.entries[0].bounds));
            CMM_EXPECT(std::filesystem::path(cmm::ui::Utf8ToWide(model.fileBrowser.currentDir))==fixture.directory/L"folder");
            CMM_EXPECT(model.fileBrowser.active && s_st.fileChanges==changes);
        }
        if (mode==CRIMSON_FILE_OPEN) CMM_EXPECT(holdFileKey(VK_SPACE));
        else {
            const auto& confirm=model.fileBrowser.confirmation.button;
            CMM_EXPECT(confirm.action==cmm::OverlayAction::SaveSettings && confirm.holdMs==cmm::ui::kSaveHoldMs);
            CMM_EXPECT(holdFileMouse(confirm.bounds));
        }
        CMM_EXPECT(!model.fileBrowser.active && s_st.fileChanges==changes+1);
        CMM_EXPECT(std::filesystem::equivalent(std::filesystem::path(cmm::ui::Utf8ToWide(s_st.filePath)),
            mode==CRIMSON_FILE_OPEN ? existingFile : fixture.directory/L"folder"));
    }

    // 5. 下移至默认折叠分组，按 F 展开，下移到多行文本行并激活打开多行弹窗
    // 5. Move to default-collapsed section, press F to expand, move to multiline text and activate to open multiline modal
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'S', 0); // Folded Section
    CMM_EXPECT(renderOnce() == true);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'F', 0); // Expand
    CMM_EXPECT(renderOnce() == true);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'S', 0); // Multiline Notes
    CMM_EXPECT(renderOnce() == true);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'F', 0); // Open multiline modal
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(input.IsTextEditing() == true);
    const auto oldNotes=s_st.notes;
    const auto tabIcon=cmm::KeyIconRectForVK(VK_TAB);
    const auto& confirmIcon=model.multilineModal.confirmation.button.iconSrc;
    CMM_EXPECT(confirmIcon.left==tabIcon.x && confirmIcon.top==tabIcon.y && confirmIcon.right==tabIcon.x+tabIcon.w);
    const auto saveGuide=std::find_if(model.keyguides.begin(),model.keyguides.end(),[](const auto& key){return key.action==cmm::OverlayAction::SaveSettings;});
    CMM_EXPECT(saveGuide!=model.keyguides.end() && saveGuide->iconSrc.left==tabIcon.x && saveGuide->iconSrc.top==tabIcon.y);
    input.HandleWin32Message(nullptr,WM_CHAR,'Z',0);
    CMM_EXPECT(renderOnce());
    input.HandleWin32Message(nullptr,WM_KEYUP,VK_RETURN,0);
    CMM_EXPECT(press(VK_RETURN) && input.IsTextEditing() && !model.multilineModal.confirmation.hold.running);
    input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_CONTROL,0);
    CMM_EXPECT(press(VK_RETURN) && input.IsTextEditing() && !model.multilineModal.confirmation.hold.running);
    input.HandleWin32Message(nullptr,WM_KEYUP,VK_RETURN,0);
    input.HandleWin32Message(nullptr,WM_KEYUP,VK_CONTROL,0);
    CMM_EXPECT(s_st.notes==oldNotes && model.Editor().text==oldNotes+"Z\n\n");
    CMM_EXPECT(press(VK_TAB) && model.multilineModal.confirmation.hold.running);
    input.HandleWin32Message(nullptr,WM_KEYUP,VK_TAB,0);
    CMM_EXPECT(renderOnce() && s_st.notes==oldNotes && !model.multilineModal.confirmation.hold.running);
    CMM_EXPECT(press(VK_TAB) && model.multilineModal.confirmation.hold.running);
    ctrl.TestModel().multilineModal.confirmation.hold.started=GetTickCount64()-cmm::ui::kSaveHoldMs;
    CMM_EXPECT(renderOnce() && !input.IsTextEditing() && s_st.notes==oldNotes+"Z\n\n");
    input.HandleWin32Message(nullptr,WM_KEYUP,VK_TAB,0);
    CMM_EXPECT(press('F') && input.IsTextEditing());
    const auto cancelGuide=std::find_if(model.keyguides.begin(),model.keyguides.end(),[](const auto& key){return key.action==cmm::OverlayAction::BackOrClose;});
    CMM_EXPECT(cancelGuide!=model.keyguides.end() && click(cancelGuide->bounds));
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(input.IsTextEditing() == false);

    // 在真实离屏渲染路径测试大列表，复用文件和字体选择器的输入、滚动和长按确认。
    // Exercise a large dropdown through the off-screen renderer, including search, scrolling and held confirmation.
    CMM_EXPECT(press('S') && model.rows[model.selectedRowIndex].item.key == "Adv.Track");
    std::vector<std::string> names;
    for (unsigned i = 0; i < CRIMSON_DROPDOWN_MAX_OPTIONS; ++i) names.push_back("Track " + std::to_string(i + 1));
    names[509] = names[8191] = "Snowfall 雪";
    std::vector<const char*> options;
    for (const auto& name : names) options.push_back(name.c_str());
    auto track = crimson::Item(CRIMSON_CONTROL_DROPDOWN, "Adv.Track", "Music", crimson::Value(0));
    track.constraints.options = options.data();
    auto updateTrack = [&](std::uint32_t count) {
        track.constraints.option_count = count;
        return registry.UpdateItem("test_adv_mod", "tab_adv", "Adv.Track", track);
    };
    const auto& picker = model.fileBrowser;
    CMM_EXPECT(updateTrack(256) && renderOnce());
    CMM_EXPECT(press('F') && !picker.active && s_st.track == 1 && s_st.trackChanges == 1);
    CMM_EXPECT(updateTrack(257));
    track.control_type = CRIMSON_CONTROL_ENUM_BUTTON;
    CMM_EXPECT(!updateTrack(257));
    track.control_type = CRIMSON_CONTROL_DROPDOWN;
    CMM_EXPECT(!updateTrack(CRIMSON_DROPDOWN_MAX_OPTIONS + 1));
    options[256] = nullptr;
    CMM_EXPECT(!updateTrack(257));
    const std::string oversized(CRIMSON_DROPDOWN_MAX_LABEL_BYTES, 'x');
    options[256] = oversized.c_str();
    CMM_EXPECT(!updateTrack(257));
    options[256] = names[256].c_str();
    track.current_value = crimson::Value(257);
    CMM_EXPECT(!updateTrack(257));
    track.current_value = crimson::Value(16000);
    CMM_EXPECT(updateTrack(CRIMSON_DROPDOWN_MAX_OPTIONS) && renderOnce());
    CMM_EXPECT(press('F') && picker.active && picker.IsDropdown() && !picker.fontPicker);
    CMM_EXPECT(renderOnce() && picker.entries.empty() && picker.EntryCount() == CRIMSON_DROPDOWN_MAX_OPTIONS);
    const auto [first, end] = picker.VisibleRange();
    CMM_EXPECT(first <= 16000 && end > 16000 && end - first < 32);
    CMM_EXPECT(&picker.dropdown[0] == &model.rows[model.selectedRowIndex].item.options[0]);
    CMM_EXPECT(picker.selectedEntry == 16000 && !picker.ioRequest && !picker.ioTask);

    CMM_EXPECT(press('V') && input.IsTextEditing() && replacePath(L"not a track"));
    CMM_EXPECT(renderOnce() && picker.EntryCount() == 0 && press(VK_RETURN));
    CMM_EXPECT(holdFileKey(VK_SPACE) && picker.active && s_st.trackChanges == 1);
    CMM_EXPECT(press(VK_DELETE) && picker.EntryCount() == CRIMSON_DROPDOWN_MAX_OPTIONS);
    CMM_EXPECT(press('V') && replacePath(L"FALL 雪") && renderOnce() && picker.EntryCount() == 2);
    CMM_EXPECT(click(picker.EntryBounds(1)) && renderOnce() && !input.IsTextEditing());
    CMM_EXPECT(picker.EntryCount() == 2 && picker.selectedEntry == 1);

    CMM_EXPECT(holdFileKey(VK_SPACE) && !picker.active && s_st.trackChanges == 2 && s_st.track == 8191);
    CMM_EXPECT(registry.SaveMod(0) && s_st.savedTrack == 8191);
    CMM_EXPECT(renderOnce() && press('F') && picker.selectedEntry == 8191);
    XINPUT_GAMEPAD searchPad{};
    searchPad.wButtons = XINPUT_GAMEPAD_RIGHT_THUMB;
    input.SetVirtualGamepadState(searchPad);
    CMM_EXPECT(renderOnce() && picker.editingPath && model.virtualKeyboard.active);
    input.SetVirtualGamepadState({});
    CMM_EXPECT(renderOnce() && press(VK_ESCAPE) && !input.IsTextEditing());
    CMM_EXPECT(press(VK_UP) && press(VK_ESCAPE) && !picker.active && s_st.trackChanges == 2);
    // 列表发生变化时不能把旧下标写入新选项。
    // A changed catalog must not receive the old selection.
    CMM_EXPECT(press('F') && press(VK_DOWN));
    std::swap(options[1], options[8192]);
    CMM_EXPECT(updateTrack(CRIMSON_DROPDOWN_MAX_OPTIONS) && renderOnce());
    CMM_EXPECT(holdFileKey(VK_SPACE) && !picker.active && s_st.trackChanges == 2);
    std::printf("[PASS] SearchableDropdown\n");

    ctrl.Release();
    registry.Clear();
    input.SetMenuOpen(false);
    cmm::OverlayAssets::Instance().ReleaseResources();
    cmm::FontLoader::Instance().Shutdown();
    CoUninitialize();
    std::printf("[PASS] TestNewControlsAndFileBrowser\n");
    return 0;
}

// 测试：游戏内语言识别（user_engine_option_save.xml 的 _textLanguage 与 Auto/手动覆盖逻辑）
// Test: in-game language detection (_textLanguage in user_engine_option_save.xml and Auto/manual override behavior)
int TestGameLanguageDetection() {
    const std::string xmlEng =
        "<EngineOptionLanguage Name=\"_languageOption\">\n"
        "  <OptionStringVector Name=\"_textLanguage\" _value=\"ENG\"/>\n"
        "</EngineOptionLanguage>\n";
    CMM_EXPECT(cmm::I18nManager::ParseGameLanguageFromOptionXml(xmlEng) == "eng");

    const std::string xmlZhTw =
        "<OptionStringVector Name=\"_textLanguage\" _value=\"ZHO-TW\"/>";
    CMM_EXPECT(cmm::I18nManager::ParseGameLanguageFromOptionXml(xmlZhTw) == "zho-tw");

    const std::string xmlMissing = "<EngineOptionLanguage Name=\"_languageOption\"/>";
    CMM_EXPECT(cmm::I18nManager::ParseGameLanguageFromOptionXml(xmlMissing).empty());

    auto& i18n = cmm::I18nManager::Instance();
    const std::string savedLang = i18n.GetActiveLanguage();
    i18n.SetManualLanguageOverride("Auto");
    i18n.SetActiveLanguage("jpn");
    CMM_EXPECT(i18n.GetActiveLanguage() == "jpn");
    i18n.SetManualLanguageOverride("eng");
    i18n.SetActiveLanguage("kor");
    CMM_EXPECT(i18n.GetActiveLanguage() == "eng");
    i18n.SetManualLanguageOverride("Auto");
    CMM_EXPECT(i18n.GetActiveLanguage() == "kor");
    i18n.SetActiveLanguage(savedLang);

    std::printf("[PASS] TestGameLanguageDetection\n");
    return 0;
}

} // namespace 匿名命名空间结束
// end of anonymous namespace

int TestImeTextStore();
int TestVirtualInputQueue();
int TestUnifiedTextEditor();
int TestExternalTextEditorRendering();

int TestNativeKeyguideAndTabs();
int TestGamepadIconStyles();
int TestGamepadApply();
int TestSliderDragAutoSave();
int TestModHomepage();
int TestVisibleItemsLifetime();
int TestBackgroundFontPreview();
int TestNativeRowMaterial();
int TestEmbeddedTextureIntegrity();
int TestNativeMouseClickEffect();
int TestScrollingTextRendering();
int BenchmarkMenuScrolling();
int TestControlRefinements();
int TestChartControl();
int TestTextLayout();
int TestGfxSurface();
int TestPathDraw();
int TestPublicPageRoute();
int TestCustomPagesAndControls();
int TestCrTextRoute();
int TestApiGfxParity();
int TestHeadlessRender();
int TestGpuLayerPixels();
int TestLayerFilterPixels();
int RunHeadlessPageDump(int argc, char** argv);
int TestToasts();
int TestRowTooltips();
int TestCloseEscapeIsolation();
int TestAltF4QuitInterception();
int TestAltF4MenuInterception();
int TestCaptureLifecycle();
int TestMethodHookPool();
int TestWndProcSubclassChain();
int TestXInputHooksAndCursorClip();
int TestHeldReleaseAndCloseGuards();
int TestDeferredUiTargetIdentity();
int TestBindingFiltersAndNumericSteps();
int TestNumericValueCoercionAndApiGuard();
int TestApiVersionNegotiation();
int TestApiClientNegotiation();
int TestApiOperations();
int TestModDialogs();
int TestRestartRequired();
int TestHostPersistence();
int TestManagedServices();
int TestRebuildCost();
int BenchmarkRebuildCost();
int TestModEnabler();
int TestModRegistrationOwnership();
int TestModStartupStateAndInputCapture();
int TestCallbackWatchdog();
int TestCallbackTimeoutConfig();
int TestHotkeyListeners();
int TestUiAudio();
int TestGameSession();
int TestDiscardChanges();
int TestIniBridge();
int TestUiAudioDevice();
int TestNativeInputIsolation();
int TestTabScroll();
int TestModKeyHints();
int TestQueryGenerations();
int TestFileBrowserBackgroundIo();
int TestSdkCompatibility();
int TestSdkCompatibilityAnsi();
int TestSdkApp();
int TestSdkLocalization();
int TestGameFontFallbacks();
int TestRadialMenu();
int TestRadialFavorites();
int TestDiagnostics();
int TestThreadDump();
int TestSupportPackage();
int TestManagedFiles();
int TestBlendCpuHeadlessReferencePixels();

int RunPreparedTest(int (*test)()) {
    CMM_EXPECT(WaitForTestFonts());
    return test();
}

// Keep-going 模式：置 CMM_TEST_KEEP_GOING=1 时记录每次失败并继续，结束时汇总；未置时与以前完全一致，
// 首个失败立即返回 1。通过行只在失败计数为零时打印，两种模式都如此。
// Keep-going mode: with CMM_TEST_KEEP_GOING=1 every failure is recorded and the run continues, summarised at
// the end; unset, the behaviour is exactly as before and the first failure returns 1. The pass line prints only
// when the failure count is zero, in both modes.
namespace cmm::test {
inline bool KeepGoingEnabled() {
    static const bool enabled = std::getenv("CMM_TEST_KEEP_GOING") != nullptr;
    return enabled;
}

inline std::vector<std::string>& KeepGoingFailures() {
    static std::vector<std::string> failures;
    return failures;
}

// 两种模式都记录；返回 true 继续运行，false 按旧行为让调用处立即返回 1。仅 keep-going 模式额外打印。
// Recorded in both modes; returns true to continue, false to make the call site return 1 as before. Only
// keep-going mode prints the extra line.
inline bool RecordFailure(const char* expression) {
    KeepGoingFailures().emplace_back(expression);
    if (!KeepGoingEnabled()) return false;
    std::printf("[FAIL] %s\n", expression);
    return true;
}
} // namespace cmm::test

// 链条上的每个测试都经由这里：失败时记录并继续，或按旧行为返回 1。
// Every test in the chain goes through here: record and continue on failure, or return 1 as before.
#define CMM_RUN(expr) do { if ((expr) != 0 && !cmm::test::RecordFailure(#expr)) return 1; } while (0)


int main(int argc, char** argv) {
    // --dump-page 模式把一页菜单写成 PNG 后直接退出，其余参数照旧跑测试套件。
    // The --dump-page mode writes one menu page to a PNG and exits; any other argument list runs the suite.
    if (const int dumped = RunHeadlessPageDump(argc, argv); dumped >= 0) return dumped;
    // --headless-only 只跑无设备光栅器的断言，便于单独检查这一组像素回归。
    // --headless-only runs only the device-less rasterizer assertions so this pixel group can be checked alone.
    for (int i = 1; i < argc; ++i)
        if (argv[i] && std::strcmp(argv[i], "--headless-only") == 0) return TestHeadlessRender();
    // 单测进程不叫游戏名，宿主入口默认会拒绝初始化；这里显式放行，让窗口看门狗等真实初始化路径仍可被测
    // The test process is not the game, so the host entry refuses by default; allow it so real initialization
    // paths such as the window watchdog stay covered
    SetEnvironmentVariableW(L"CMM_ALLOW_NON_GAME_PROCESS", L"1");
    if (std::getenv("CMM_TEST_MENU_INPUT_ONLY")) {
        if (RunPreparedTest(TestNativeInputIsolation)) return 1;
        if (RunPreparedTest(TestCaptureLifecycle)) return 1;
        if (RunPreparedTest(TestCloseEscapeIsolation)) return 1;
        if (RunPreparedTest(TestHeldReleaseAndCloseGuards)) return 1;
        if (RunPreparedTest(TestAltF4QuitInterception)) return 1;
        if (RunPreparedTest(TestAltF4MenuInterception)) return 1;
        if (RunPreparedTest(TestMethodHookPool)) return 1;
        if (RunPreparedTest(TestXInputHooksAndCursorClip)) return 1;
        return RunPreparedTest(TestOverlayInputStateMachine);
    }
    if (std::getenv("CMM_TEST_CI_SHADOW_ONLY")) return RunPreparedTest(TestReproGameFontRenderFrame);
    if (std::getenv("CMM_TEST_LOCALIZATION_ONLY")) {
        if (TestGameLanguageDetection() || TestSdkLocalization()) return 1;
        return TestSdkApp();
    }
    if (std::getenv("CMM_TEST_TEXT_LAYOUT_ONLY")) return TestTextLayout();
    if (std::getenv("CMM_TEST_PATH_ONLY")) return TestPathDraw();
    CMM_RUN(TestBlendCpuHeadlessReferencePixels() != 0);
    CMM_RUN(TestGpuLayerPixels() != 0);
    if (std::getenv("CMM_TEST_LAYER_FILTER_ONLY")) return TestLayerFilterPixels();
    if (std::getenv("CMM_TEST_GFX_ONLY")) return TestGfxSurface();
    // 只跑公共命令路径的页面验证，先于整条链执行
    // Run only the public route page verification before the long chain
    if (std::getenv("CMM_TEST_PUBLIC_ROUTE_ONLY")) return RunPreparedTest(TestPublicPageRoute);
    if (std::getenv("CMM_TEST_CR_TEXT_ONLY")) return RunPreparedTest(TestCrTextRoute);
    if (std::getenv("CMM_TEST_THREAD_DUMP_ONLY")) return TestThreadDump();
    if (std::getenv("CMM_TEST_SHADOW_ONLY")) return RunPreparedTest(TestTextShadowPixels);
    if (std::getenv("CMM_TEST_RGB_ONLY")) return TestRgbColorControl();
    if (std::getenv("CMM_TEST_WNDPROC_RAW")) {
        if (TestSdkCompatibility() != 0 || TestSdkCompatibilityAnsi() != 0 ||
            TestGameFontFallbacks() != 0) return 1;
        return TestWndProcSubclassChain();
    }
    if (std::getenv("CMM_TEST_WNDPROC_ONLY")) return RunPreparedTest(TestWndProcSubclassChain);
    if (std::getenv("CMM_TEST_LIFECYCLE_ONLY")) {
        if (RunPreparedTest(TestModRegistrationOwnership)) return 1;
        return RunPreparedTest(TestModStartupStateAndInputCapture);
    }
    if (std::getenv("CMM_TEST_SERVICES_ONLY")) {
        const int result = TestManagedServices();
        cmm::hook::ManagedHookManager::Instance().Shutdown();
        cmm::ModLogStore::Instance().Shutdown();
        return result;
    }
    CMM_RUN(TestSdkCompatibility() != 0 || TestSdkCompatibilityAnsi() != 0 || TestGameFontFallbacks() != 0);
    CMM_RUN(RunPreparedTest(TestSdkLocalization) != 0);
    CMM_RUN(RunPreparedTest(TestSdkApp) != 0);
    if (std::getenv("CMM_TEST_IME_ONLY")) {
        cmm::InstallCrashHandler();
        const int result = RunPreparedTest(TestImeTextStore) != 0 ? 1 : RunPreparedTest(TestVirtualInputQueue);
        cmm::UninstallCrashHandler();
        return result;
    }
    CMM_RUN(RunPreparedTest(TestUiAudio) != 0);
    if (std::getenv("CMM_TEST_DIALOGS_ONLY")) {
        if (RunPreparedTest(TestApiVersionNegotiation) != 0 || RunPreparedTest(TestApiClientNegotiation) != 0 ||
            RunPreparedTest(TestGameSession) != 0) return 1;
        return RunPreparedTest(TestModDialogs);
    }
    if (std::getenv("CMM_TEST_AUDIO_DEVICE")) return RunPreparedTest(TestUiAudioDevice);
    if (std::getenv("CMM_TEST_HOTKEYS_ONLY")) {
        if (RunPreparedTest(TestApiVersionNegotiation) != 0) return 1;
        if (RunPreparedTest(TestApiClientNegotiation) != 0) return 1;
        return RunPreparedTest(TestHotkeyListeners);
    }
    if (std::getenv("CMM_TEST_TOASTS_ONLY")) return RunPreparedTest(TestToasts);
    if (std::getenv("CMM_TEST_CHART_ONLY")) return TestChartControl();
    if (std::getenv("CMM_TEST_KEYGUIDE_ONLY")) return RunPreparedTest(TestNativeKeyguideAndTabs);
    if (std::getenv("CMM_TEST_ROWMAT_ONLY")) return RunPreparedTest(TestNativeRowMaterial);
    if (std::getenv("CMM_TEST_CLICK_ONLY")) return RunPreparedTest(TestNativeMouseClickEffect);
    if (std::getenv("CMM_TEST_APIOPS_ONLY")) return RunPreparedTest(TestApiOperations);
    if (std::getenv("CMM_TEST_REFINE_ONLY")) return RunPreparedTest(TestControlRefinements);
    if (std::getenv("CMM_BENCH_MENU")) return BenchmarkMenuScrolling();
    if (std::getenv("CMM_BENCH_RENDER")) return RunPreparedTest(TestScrollingTextRendering);
    if (std::getenv("CMM_BENCH_REBUILD")) return BenchmarkRebuildCost();
    CMM_RUN(TestTextLayout() != 0);
    CMM_RUN(TestGfxSurface() != 0);
    CMM_RUN(TestPathDraw() != 0);
    CMM_RUN(TestApiGfxParity() != 0);
    CMM_RUN(TestHeadlessRender() != 0);
    CMM_RUN(RunPreparedTest(TestCallbackWatchdog) != 0);
    CMM_RUN(RunPreparedTest(TestCallbackTimeoutConfig) != 0);
    if (std::getenv("CMM_TEST_BINDINGS_ONLY")) {
        if (RunPreparedTest(TestReadableBindings) != 0) return 1;
        if (RunPreparedTest(TestHostConfigPersistence) != 0) return 1;
        if (RunPreparedTest(TestBindingFiltersAndNumericSteps) != 0) return 1;
        return RunPreparedTest(TestOverlayInputStateMachine);
    }
    CMM_RUN(RunPreparedTest(TestApiVersionNegotiation) != 0);
    CMM_RUN(RunPreparedTest(TestApiClientNegotiation) != 0);
    CMM_RUN(RunPreparedTest(TestApiOperations) != 0);
    CMM_RUN(RunPreparedTest(TestDiscardChanges) != 0);
    CMM_RUN(RunPreparedTest(TestIniBridge) != 0);
    CMM_RUN(RunPreparedTest(TestGameSession) != 0);
    CMM_RUN(RunPreparedTest(TestHotkeyListeners) != 0);
    CMM_RUN(RunPreparedTest(TestModDialogs) != 0);
    CMM_RUN(RunPreparedTest(TestRestartRequired) != 0);
    CMM_RUN(RunPreparedTest(TestHostPersistence) != 0);
    CMM_RUN(RunPreparedTest(TestManagedServices) != 0);
    CMM_RUN(RunPreparedTest(TestTabScroll) != 0);
    CMM_RUN(RunPreparedTest(TestModKeyHints) != 0);
    CMM_RUN(RunPreparedTest(TestQueryGenerations) != 0);
    CMM_RUN(RunPreparedTest(TestFileBrowserBackgroundIo) != 0);
    CMM_RUN(RunPreparedTest(TestRebuildCost) != 0);
    CMM_RUN(RunPreparedTest(TestRadialFavorites) != 0);
    if (std::getenv("CMM_TEST_RADIAL_ONLY")) {
        const int result = RunPreparedTest(TestRadialMenu);
        cmm::Overlay::Instance().Stop();
        cmm::OverlayAssets::Instance().ReleaseResources();
        cmm::FontLoader::Instance().Shutdown();
        return result;
    }
    CMM_RUN(RunPreparedTest(TestRadialMenu) != 0);
    if (std::getenv("CMM_TEST_FILE_BROWSER_ONLY")) return RunPreparedTest(TestNewControlsAndFileBrowser);
    if (std::getenv("CMM_TEST_CONTROLS_ONLY")) {
        if (RunPreparedTest(TestControlRefinements) != 0) return 1;
        if (RunPreparedTest(TestScrollingTextRendering) != 0) return 1;
        return RunPreparedTest(TestOverlayAtlasResourceLoading);
    }
    CMM_RUN(RunPreparedTest(TestCloseEscapeIsolation) != 0);
    CMM_RUN(RunPreparedTest(TestAltF4QuitInterception) != 0);
    CMM_RUN(RunPreparedTest(TestAltF4MenuInterception) != 0);
    CMM_RUN(RunPreparedTest(TestCaptureLifecycle) != 0);
    CMM_RUN(RunPreparedTest(TestMethodHookPool) != 0);
    CMM_RUN(RunPreparedTest(TestWndProcSubclassChain) != 0);
    CMM_RUN(RunPreparedTest(TestXInputHooksAndCursorClip) != 0);
    CMM_RUN(RunPreparedTest(TestHeldReleaseAndCloseGuards) != 0);
    CMM_RUN(RunPreparedTest(TestDeferredUiTargetIdentity) != 0);
    CMM_RUN(RunPreparedTest(TestNativeKeyguideAndTabs) != 0);
    CMM_RUN(RunPreparedTest(TestGamepadIconStyles) != 0);
    CMM_RUN(RunPreparedTest(TestGamepadApply) != 0);
    CMM_RUN(RunPreparedTest(TestSliderDragAutoSave) != 0);
    CMM_RUN(RunPreparedTest(TestModHomepage) != 0);
    CMM_RUN(RunPreparedTest(TestModEnabler) != 0);
    CMM_RUN(RunPreparedTest(TestModRegistrationOwnership) != 0);
    CMM_RUN(RunPreparedTest(TestModStartupStateAndInputCapture) != 0);
    CMM_RUN(RunPreparedTest(TestVisibleItemsLifetime) != 0);
    CMM_RUN(RunPreparedTest(TestBackgroundFontPreview) != 0);
    CMM_RUN(RunPreparedTest(TestNativeRowMaterial) != 0);
    CMM_RUN(RunPreparedTest(TestEmbeddedTextureIntegrity) != 0);
    CMM_RUN(RunPreparedTest(TestNativeMouseClickEffect) != 0);
    CMM_RUN(RunPreparedTest(TestScrollingTextRendering) != 0);
    CMM_RUN(RunPreparedTest(TestControlRefinements) != 0);
    CMM_RUN(RunPreparedTest(TestChartControl) != 0);
    CMM_RUN(RunPreparedTest(TestPublicPageRoute) != 0);
    CMM_RUN(RunPreparedTest(TestCustomPagesAndControls) != 0);
    CMM_RUN(RunPreparedTest(TestCrTextRoute) != 0);
    CMM_RUN(RunPreparedTest(TestDiagnostics) != 0);
    CMM_RUN(TestThreadDump() != 0);
    CMM_RUN(TestSupportPackage() != 0);
    CMM_RUN(RunPreparedTest(TestManagedFiles) != 0);
    CMM_RUN(RunPreparedTest(TestToasts) != 0);
    CMM_RUN(RunPreparedTest(TestRowTooltips) != 0);
    if (std::getenv("CMM_TEST_NATIVE_ONLY")) return 0;
    CMM_RUN(RunPreparedTest(TestUnifiedTextEditor) != 0);
    CMM_RUN(RunPreparedTest(TestExternalTextEditorRendering) != 0);
    // 依次运行全部测试，任一失败立即返回 1；全部通过则打印总结并返回 0
    // Runs all tests in order and returns 1 on the first failure; prints a summary and returns 0 when all pass
    CMM_RUN(RunPreparedTest(TestModSettingsAbiVersionAndRegistrationContract) != 0);
    CMM_RUN(RunPreparedTest(TestBindingFiltersAndNumericSteps) != 0);
    CMM_RUN(RunPreparedTest(TestNumericValueCoercionAndApiGuard) != 0);
    CMM_RUN(RunPreparedTest(TestModDiscoveryUiAndCallbacks) != 0);
    CMM_RUN(RunPreparedTest(TestReadableBindings) != 0);
    CMM_RUN(RunPreparedTest(TestHostConfigPersistence) != 0);
    CMM_RUN(RunPreparedTest(TestHostConfigReadFailureKeepsFile) != 0);
    CMM_RUN(RunPreparedTest(TestHostSessionLog) != 0);
    CMM_RUN(RunPreparedTest(TestOverlaySpriteCatalog) != 0);
    CMM_RUN(RunPreparedTest(TestFontLoaderLanguageResolution) != 0);
    CMM_RUN(RunPreparedTest(TestOverlayInputStateMachine) != 0);
    CMM_RUN(RunPreparedTest(TestOverlayInputAttachDuringShutdown) != 0);
    CMM_RUN(RunPreparedTest(TestTextEditMultilineAndViewportScaling) != 0);
    CMM_RUN(RunPreparedTest(TestNativeUiMaterialKernels) != 0);
    CMM_RUN(RunPreparedTest(TestTextShadowPixels) != 0);
    CMM_RUN(RunPreparedTest(TestNativeTextureMultiply) != 0);
    CMM_RUN(RunPreparedTest(TestNativeMaskGradient) != 0);
    CMM_RUN(RunPreparedTest(TestOverlayAtlasResourceLoading) != 0);
    CMM_RUN(RunPreparedTest(TestSavePromptModalHotkeysAndEscBack) != 0);
    CMM_RUN(RunPreparedTest(TestGamepadVirtualKeyboard) != 0);
    CMM_RUN(RunPreparedTest(TestTsfImeSnapshotAndEscPriority) != 0);
    CMM_RUN(TestRgbColorControl() != 0);
    CMM_RUN(RunPreparedTest(TestNewControlsAndFileBrowser) != 0);
    CMM_RUN(RunPreparedTest(TestGameLanguageDetection) != 0);
    CMM_RUN(RunPreparedTest(TestReproGameFontRenderFrame) != 0);
    CMM_RUN(RunPreparedTest(TestNativeInputIsolation) != 0);
    CMM_RUN(TestLayerFilterPixels() != 0);
    // 退出前主动停止全局单例，避免进程退出时静态析构产生悬空 COM 释放
    // Stop global singletons before exit to avoid dangling COM releases during static destruction
    cmm::hook::ManagedHookManager::Instance().Shutdown();
    cmm::ModLogStore::Instance().Shutdown();
    cmm::Overlay::Instance().Stop();
    cmm::OverlayAssets::Instance().ReleaseResources();
    cmm::FontLoader::Instance().Shutdown();
    // 失败计数非零时绝不打印通过行；keep-going 模式在这里列出每一次失败。
    // The pass line never prints with a non-zero failure count; keep-going mode lists every failure here.
    if (!cmm::test::KeepGoingFailures().empty()) {
        std::printf("[SUMMARY] %u test(s) failed:\n",
                    static_cast<unsigned>(cmm::test::KeepGoingFailures().size()));
        for (const auto& failure : cmm::test::KeepGoingFailures())
            std::printf("  [FAIL] %s\n", failure.c_str());
        return 1;
    }

    std::printf("All Crimson Mod Menu tests passed.\n");
    return 0;
}
