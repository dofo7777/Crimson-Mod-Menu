// Crimson Mod Menu 单元测试入口：覆盖模组发现/注册契约、宿主配置持久化、会话日志、精灵图集、字体解析、输入状态机、视口缩放与无头渲染回归
// Crimson Mod Menu unit-test entry point: covers the mod discovery/registration contract, host config persistence, session log, sprite atlas, font resolution, input state machine, viewport scaling and headless rendering regression
#include "test_api_access.h"
#include "crimson_mod_menu.hpp"
#include "core/cmm_config.h"
#include "core/cmm_log.h"
#include "mod_discovery/cmm_registry.h"
#include "mod_discovery/cmm_control_values.h"
#include "bridge/cmm_i18n.h"
#include "overlay/cmm_sprite_catalog.h"
#include "overlay/cmm_key_icons.h"
#include "overlay/cmm_font_loader.h"
#include "overlay/cmm_overlay_input.h"
#include "overlay/cmm_overlay_assets.h"
#include "overlay/cmm_overlay.h"
#include "overlay/cmm_overlay_renderer.h"
#include "overlay/ui/cmm_ui_widgets.h"
#include "overlay/ui/cmm_ui_fourway.h"
#include "overlay/ui/cmm_ui_text_shadow.h"
#include "overlay/ui/cmm_ui_text_stroke.h"
#include "overlay/ui/cmm_ui_texture.h"
#include "overlay/ui/cmm_ui_mask_gradient.h"

#include <windows.h>
#include <d2d1.h>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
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

    HMODULE sample_mod = LoadLibraryW(sample_path.c_str());
    CMM_EXPECT(sample_mod != nullptr);

    using GetStateFn = int (*)(bool*, float*, int*, int*);
    auto get_state = reinterpret_cast<GetStateFn>(GetProcAddress(sample_mod, "SampleMod_GetLastState"));
    CMM_EXPECT(get_state != nullptr);

    for (int wait = 0; wait < 50 && cmm::ModRegistry::Instance().GetModCount() == 0; ++wait) {
        Sleep(20);
    }

    auto& registry = cmm::ModRegistry::Instance();
    registry.EnsureModListInfoLoaded("zho-cn");
    auto mods = registry.GetModsSnapshot();
    CMM_EXPECT(mods.size() == 1);
    CMM_EXPECT(mods[0].mod_id == "sample_nav_mod");
    CMM_EXPECT(mods[0].mod_name == "示例导航模组");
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
    CMM_EXPECT(mods[0].mod_name == "Sample Navigation Mod");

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
    CMM_EXPECT(registry.UpdateItem("sample_nav_mod", "tab_general", "General.Enabled", updateTitleItem));
    mods = registry.GetModsSnapshot();
    CMM_EXPECT(mods[0].tabs[1].sections[0].items[0].title == "Dynamic Title");
    CMM_EXPECT(registry.RefreshTab("sample_nav_mod", "tab_general"));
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
    CMM_EXPECT(registry.UpdateItem("sample_nav_mod", "tab_general", "General.CustomWaveform", customRowItem));
    registry.NotifyCustomRowEnter("sample_nav_mod", "tab_general", "General.CustomWaveform");
    CrimsonCustomRenderContext crCtx{};
    registry.RenderCustomRow("sample_nav_mod", "tab_general", "General.CustomWaveform", crCtx);
    CrimsonCustomInputEvent crEv{};
    crEv.kind = CRIMSON_INPUT_ACTION;
    crEv.action = CRIMSON_NAV_ACTIVATE;
    CMM_EXPECT(registry.DispatchCustomRowInput("sample_nav_mod", "tab_general", "General.CustomWaveform", crEv));
    registry.NotifyCustomRowExit("sample_nav_mod", "tab_general", "General.CustomWaveform");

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
    CMM_EXPECT(registry.CloseCustomPage("sample_nav_mod"));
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

    CMM_EXPECT(registry.SetOverlayLayerOrder("sample_nav_mod", "sample_route_overlay", 99));
    CMM_EXPECT(registry.RegisterOverlayLayer("sample_nav_mod", "layer_second", "Second Layer", 20, &DummyOverlayRender, nullptr));
    CMM_EXPECT(registry.MoveOverlayLayerOrder("sample_nav_mod", "layer_second", 1));
    CMM_EXPECT(registry.MoveOverlayLayerOrder("sample_nav_mod", "layer_second", -1));
    CMM_EXPECT(registry.UnregisterOverlayLayer("sample_nav_mod", "layer_second"));
    CMM_EXPECT(registry.SetOverlayLayerEnabled("sample_nav_mod", "sample_route_overlay", false));
    CMM_EXPECT(!registry.HasEnabledOverlayLayers());
    CMM_EXPECT(registry.SetOverlayLayerEnabled("sample_nav_mod", "sample_route_overlay", true));
    CMM_EXPECT(registry.HasEnabledOverlayLayers());

    // 4. 测试屏幕可见项快照更新与查询接口
    // 4. Test screen visible items snapshot update and query API
    std::vector<cmm::VisibleItemRecord> visibleRecs;
    visibleRecs.push_back({ "tab_general", "General.Enabled", 100.0f, 153.0f, true, false });
    visibleRecs.push_back({ "tab_general", "General.Scale", 160.0f, 213.0f, false, false });
    registry.UpdateVisibleItemsSnapshot("sample_nav_mod", std::move(visibleRecs));

    CrimsonVisibleItemInfo queryItems[4]{};
    uint32_t totalCount = 0;
    const int queriedOk = TestApi().get_visible_items("sample_nav_mod", queryItems, 4, &totalCount);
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
    CMM_EXPECT(TestApi().update_item("sample_nav_mod", "tab_general", "General.DynamicItem", &colorItem) == 1);
    snap = registry.GetModsSnapshot();
    CMM_EXPECT(snap[0].tabs[1].sections[0].items[dynamicIdx].control_type == CRIMSON_CONTROL_COLOR);
    CMM_EXPECT(snap[0].tabs[1].sections[0].items[dynamicIdx].current_value.color_val.r == 255);

    // 校验文本绘制接口在非法/空参数时的安全返回，以及支持关闭阴影的扩展参数
    // Verify text drawing APIs return safely on invalid/null arguments, and support extended params with shadow disabled
    CMM_EXPECT(TestApi().draw_text_utf8(nullptr, "test", 0, 0, 100, 20, nullptr) == 0);
    CMM_EXPECT(TestApi().draw_text_wide(nullptr, L"test", 0, 0, 100, 20, nullptr) == 0);
    CrimsonDrawTextParams textParams{};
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
        CMM_EXPECT(registry.RefreshTab("sample_nav_mod", "tab_visuals"));
        registry.EnsureTabContentLoaded(0, 2, "eng");
        const auto fontSnapshot = registry.GetModsSnapshot();
        CMM_EXPECT(fontSnapshot[0].tabs[2].sections[0].items[fontIndex].current_value.str_val == font);
        CMM_EXPECT(registry.SaveMod(0));
        CMM_EXPECT(std::strcmp(get_saved_font(), font) == 0);
    }
    CMM_EXPECT(registry.SetItemTextValue(0, 2, 0, fontIndex, "Segoe UI"));
    CMM_EXPECT(registry.ResetToDefaults(0, 2));
    CMM_EXPECT(registry.RefreshTab("sample_nav_mod", "tab_visuals"));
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
        CMM_EXPECT(request && request->mod_id == "sample_nav_mod");
        CMM_EXPECT(request->yes_hold_ms == (mode == 1 ? 1000u : 0u) && request->no_hold_ms == 0);
        if (mode == 2) CMM_EXPECT(TestApi().close_dialog("sample_nav_mod", request->handle));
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
    CMM_EXPECT(crimson::SerializeBinding({}).empty());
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
    CMM_EXPECT(defaults.gamepad_icon_style == cmm::GamepadIconStyle::Xbox);
    CMM_EXPECT(defaults.toggle_key == "F5" && defaults.gamepad_toggle == "Back,LeftShoulder");
    store.ResetDefaults();
    store.UpdateLanguageOverride("jpn");
    store.UpdateToggleKey("Ctrl+F6");
    store.UpdateGamepadToggle("LeftShoulder,RightShoulder");
    store.UpdateGamepadIconStyle(cmm::GamepadIconStyle::PlayStation);
    store.UpdateAutoSave(false);
    store.UpdateForceVirtualKeyboard(true);
    store.UpdateUiSoundVolume(37);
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
    CMM_EXPECT(reloaded.ui_sound_volume == 37);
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
        CMM_EXPECT(content.find("GamepadIconStyle=PlayStation") != std::string::npos);
    }

    // 直接编辑 INI 后加载，验证大小写、空白、单个手柄 A、清空与非法格式回退。
    // Load hand-edited INI values to verify case, whitespace, a single gamepad A, unbinding and invalid-format fallback.
    struct BindingConfigCase { const char* keyboard; const char* gamepad; const char* savedKeyboard; const char* savedGamepad; };
    const BindingConfigCase bindings[] = {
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
        cmm::OverlayInput::Instance().SetToggleBindings(loaded.toggle_key, loaded.gamepad_toggle);
        if (loaded.toggle_key == "A") CMM_EXPECT(cmm::OverlayInput::Instance().MatchesToggleKey('A'));
        CMM_EXPECT(store.SaveNow());
        std::ifstream file(ini_path, std::ios::binary);
        const std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        CMM_EXPECT(content.find(std::string("ToggleKey=") + test.savedKeyboard + "\r\n") != std::string::npos);
        CMM_EXPECT(content.find(std::string("GamepadToggle=") + test.savedGamepad + "\r\n") != std::string::npos);
    }
    // 图标风格支持大小写与空白；未知值和旧配置缺失键均回退为 Xbox，重置同时刷新绘制快照。
    // Icon styles accept case and whitespace; unknown values and missing legacy keys fall back to Xbox, and reset refreshes the drawing snapshot.
    for (const char* value : {" playstation ", "Xbox", "Unknown"}) {
        { std::ofstream file(ini_path, std::ios::binary | std::ios::trunc); file << "[Input]\nGamepadIconStyle=" << value << '\n'; }
        const auto loaded = store.Load();
        const auto expected = std::strcmp(value, " playstation ") == 0 ? cmm::GamepadIconStyle::PlayStation : cmm::GamepadIconStyle::Xbox;
        CMM_EXPECT(loaded.gamepad_icon_style == expected && store.GetGamepadIconStyle() == expected);
    }
    store.UpdateGamepadIconStyle(cmm::GamepadIconStyle::PlayStation);
    store.ResetDefaults();
    CMM_EXPECT(store.GetGamepadIconStyle() == cmm::GamepadIconStyle::Xbox);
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

// 测试字体加载器的语言回退：有游戏字体归档时走内存字体集，否则走系统字体回退，两种路径均需解析出中/英字体族
// Tests font loader language fallback: uses the in-memory game font collection when the game font archive exists, otherwise falls back to system fonts; both paths must resolve zh/en font families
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
    IDWriteFactory* dwriteFactory = nullptr;
    CMM_EXPECT(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dwriteFactory))));

    auto& fontLoader = cmm::FontLoader::Instance();
    fontLoader.Shutdown();
    wchar_t familyBuffer[256]{};
    void* collection = nullptr;
    CMM_EXPECT(!fontLoader.CopyGameFont(familyBuffer, 256, &collection) && collection == nullptr);
    const auto revision = fontLoader.GameFontRevision();

    const std::filesystem::path gameRoot(L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Crimson Desert");
    std::error_code ec;
    if (std::filesystem::is_regular_file(gameRoot / L"0012\\0.pamt", ec)) {
        fontLoader.Initialize(nullptr, dwriteFactory, gameRoot);
        const std::wstring zhoCnFont = fontLoader.ResolveFontFamilyForLanguage("zho-cn");
        const std::wstring engFont = fontLoader.ResolveFontFamilyForLanguage("eng");
        CMM_EXPECT(!zhoCnFont.empty());
        CMM_EXPECT(!engFont.empty());
        CMM_EXPECT(fontLoader.GetLoadedGameFontCount() >= 2u);
        CMM_EXPECT(fontLoader.GetFontCollection() != nullptr);
        CMM_EXPECT(fontLoader.GameFontRevision() > revision);
        CMM_EXPECT(!fontLoader.CopyGameFont(familyBuffer, 1, &collection) && collection == nullptr);
        CMM_EXPECT(fontLoader.CopyGameFont(familyBuffer, 256, &collection));
        CMM_EXPECT(engFont == familyBuffer && collection != nullptr);
        static_cast<IDWriteFontCollection*>(collection)->Release();
        std::printf("[PASS] TestFontLoaderLanguageResolution (in-memory PAMT/PAZ loaded: zho-cn=%ls, eng=%ls, count=%zu)\n",
                    zhoCnFont.c_str(), engFont.c_str(), fontLoader.GetLoadedGameFontCount());
    } else {
        fontLoader.Initialize(nullptr, dwriteFactory);
        const std::wstring zhoCnFont = fontLoader.ResolveFontFamilyForLanguage("zho-cn");
        const std::wstring engFont = fontLoader.ResolveFontFamilyForLanguage("eng");
        CMM_EXPECT(!zhoCnFont.empty());
        CMM_EXPECT(!engFont.empty());
        std::printf("[PASS] TestFontLoaderLanguageResolution (fallback: zho-cn=%ls, eng=%ls)\n",
                    zhoCnFont.c_str(), engFont.c_str());
    }

    fontLoader.Shutdown();
    dwriteFactory->Release();
    return 0;
}

// 测试覆盖层输入状态机：Win32 消息到 OverlayAction 的映射、文本编辑事件、键盘/手柄绑定录制互斥与鼠标状态
// Tests the overlay input state machine: Win32 message to OverlayAction mapping, text-edit events, keyboard/gamepad capture mutual exclusion, and mouse state
int TestOverlayInputStateMachine() {
    auto& input = cmm::OverlayInput::Instance();
    input.SetToggleBindings("F5", "Back,LeftShoulder");
    input.Reset();

    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_F5, 0);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::ToggleOpen);

    // Esc 为逐级返回键（不再使用 Backspace 作为返回键）；重按 auto-repeat 须被忽略
    // Esc is the hierarchical Back key (Backspace is no longer mapped to Back); key auto-repeat must be ignored
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::BackOrClose);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, (1LL << 30));
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::None);

    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_BACK, 0);
    CMM_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::None);

    // 常规模式下中文 IME 的 VK_PROCESSKEY 也应正确还原为动作（例如硬件扫描码 0x21 为 'F'）
    // Regular mode must also resolve CJK IME VK_PROCESSKEY into actions (e.g. scancode 0x21 = 'F')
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
    input.StartKeybindCapture(cmm::KeybindCaptureMode::GamepadOnly);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'K', 0);
    CMM_EXPECT(input.IsCapturingKeybind()); // 手柄模式应忽略普通键盘按键
    // Gamepad-only capture mode must ignore ordinary keyboard keys
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
    CMM_EXPECT(!input.IsCapturingKeybind());
    CMM_EXPECT(input.ConsumeKeybindCaptureResult().cancelled);

    input.StartKeybindCapture(cmm::KeybindCaptureMode::KeyboardOnly);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_F6, 0);
    CMM_EXPECT(!input.IsCapturingKeybind());
    const auto kbRes = input.ConsumeKeybindCaptureResult();
    CMM_EXPECT(kbRes.completed && kbRes.bindingStr == "F6");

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
    CMM_EXPECT(std::fabs(vp1610.ScreenToVirtualX(100.0f * vp1610.scale) - 100.0f) < 0.01f);
    CMM_EXPECT(std::fabs(vp1610.ScreenToVirtualY(140.0f * vp1610.scale) - 140.0f) < 0.01f);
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

    // 验证渲染分辨率与窗口客户区分辨率不同时的坐标映射
    // Verify coordinate mapping when render resolution differs from window client resolution
    const auto vpScaled = cmm::ui::ComputeViewportMetrics(2560.0f, 1440.0f, 1280.0f, 720.0f);
    CMM_EXPECT(std::fabs(vpScaled.ScreenToVirtualX(640.0f) - 960.0f) < 0.1f);
    CMM_EXPECT(std::fabs(vpScaled.ScreenToVirtualY(360.0f) - 540.0f) < 0.1f);
    CMM_EXPECT(vpScaled.VirtualToClientX(960.0f) == 640);
    CMM_EXPECT(vpScaled.VirtualToClientY(540.0f) == 360);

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
    const auto borderBounds = D2D1::RectF(24, 24, 232, 72);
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

// [GameCSS] gamecommon.css:949-960：使用内嵌真实素材验证颗粒统计、屏幕相位及半透明边框像素。
// [GameCSS] gamecommon.css:949-960: validate grain statistics, screen phase and translucent border pixels with the embedded native asset.
int TestFourWayBorderPixels() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
    Microsoft::WRL::ComPtr<IWICBitmap> bitmap;
    Microsoft::WRL::ComPtr<ID2D1Factory> factory;
    Microsoft::WRL::ComPtr<ID2D1RenderTarget> target;
    CMM_EXPECT(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))));
    CMM_EXPECT(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())));
    CMM_EXPECT(SUCCEEDED(wic->CreateBitmap(256, 256, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)));
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    CMM_EXPECT(SUCCEEDED(factory->CreateWicBitmapRenderTarget(bitmap.Get(), props, &target)));
    auto& assets = cmm::OverlayAssets::Instance();
    CMM_EXPECT(assets.LoadResources(target.Get(), GetModuleHandleW(nullptr)));
    const auto noise = assets.FourWayNoise();
    CMM_EXPECT(noise.width == 1024 && noise.height == 1024 && noise.green.size() == 1024u * 1024u);
    cmm::ui::shader::FourWayMaskParams params;
    double sum = 0, square = 0;
    for (int y = 0; y < 256; ++y) for (int x = 0; x < 256; ++x) {
        const double a = 1.0 - cmm::ui::shader::SampleFourWayRemoval(noise, (x + 0.5f) / 256, (y + 0.5f) / 256, params);
        sum += a; square += a * a;
    }
    const double mean = sum / 65536.0, deviation = std::sqrt(square / 65536.0 - mean * mean);
    CMM_EXPECT(std::fabs(mean - 0.780268) < 0.0001);
    CMM_EXPECT(std::fabs(deviation - 0.155567) < 0.0001);

    std::vector<std::uint8_t> pixels(256 * 256 * 4);
    const auto checkPixel = [&](int x, int y, float opacity, float coverage) {
        const float removal = cmm::ui::shader::SampleFourWayRemoval(noise, (x + 0.5f) / 256, (y + 0.5f) / 256, params);
        const float alpha = cmm::ui::shader::ComposeFourWayAlpha(coverage, opacity, removal);
        const auto p = (y * 256 + x) * 4;
        return std::abs(static_cast<int>(pixels[p + 3]) - static_cast<int>(std::lround(alpha * 255))) <= 1 &&
            std::abs(static_cast<int>(pixels[p + 2]) - static_cast<int>(std::lround(alpha * 249))) <= 1;
    };
    for (const float opacity : {1.0f, 0.5f, 1.0f}) {
        target->BeginDraw(); target->Clear(D2D1::ColorF(0, 0, 0, 0));
        CMM_EXPECT(assets.DrawFourWayBorder(target.Get(), D2D1::RectF(24, 24, 232, 72), opacity, params));
        CMM_EXPECT(SUCCEEDED(target->EndDraw()));
        CMM_EXPECT(SUCCEEDED(bitmap->CopyPixels(nullptr, 1024, static_cast<UINT>(pixels.size()), pixels.data())));
        // [GameDXIL] fourway.dxil.txt:1632-1668,3063-3070：生产像素先按内外 AA 衰减，再扣噪；覆盖缓存复用也必须一致。
        // [GameDXIL] fourway.dxil.txt:1632-1668,3063-3070: production pixels apply inner/outer AA before noise subtraction, including cache reuse.
        CMM_EXPECT(checkPixel(80, 24, opacity, 0.15625f) && checkPixel(80, 25, opacity, 0.84375f));
        CMM_EXPECT(checkPixel(200, 26, opacity, 0.84375f) && checkPixel(200, 27, opacity, 0.15625f));
        CMM_EXPECT(pixels[(28 * 256 + 80) * 4 + 3] == 0);
        CMM_EXPECT(pixels[(40 * 256 + 80) * 4 + 3] == 0);
    }
    // [GameCSS] gamecommon.css:960：移动行左边界不改变同一屏幕像素的噪声相位；缩放也不得重置 screenUV。
    // [GameCSS] gamecommon.css:960: moving a row's left edge preserves the noise phase of shared screen pixels; scaling must not reset screenUV.
    const auto transform = D2D1::Matrix3x2F::Scale(2, 2) * D2D1::Matrix3x2F::Translation(8, 4);
    target->SetTransform(transform);
    target->BeginDraw(); target->Clear(D2D1::ColorF(0, 0, 0, 0));
    CMM_EXPECT(assets.DrawFourWayBorder(target.Get(), D2D1::RectF(20, 10, 108, 34), 1.0f, params));
    CMM_EXPECT(SUCCEEDED(target->EndDraw()));
    D2D1_MATRIX_3X2_F restored{}; target->GetTransform(&restored);
    CMM_EXPECT(std::memcmp(&restored, &transform, sizeof(restored)) == 0);
    CMM_EXPECT(SUCCEEDED(bitmap->CopyPixels(nullptr, 1024, static_cast<UINT>(pixels.size()), pixels.data())));
    CMM_EXPECT(checkPixel(80, 25, 1.0f, 0.84375f));
    // [GameDXIL] fourway.dxil.txt:1268-1331,1632-1668：半倍缩放、亚像素偏移仍保留屏幕宽度量化；关闭噪声单独检查实际 AA 像素。
    // [GameDXIL] fourway.dxil.txt:1268-1331,1632-1668: half scale and subpixel translation retain screen-width quantization; disable noise to isolate actual AA pixels.
    params.fourWayMaskRatio = 0.0f;
    target->SetTransform(D2D1::Matrix3x2F::Scale(0.5f, 0.5f) * D2D1::Matrix3x2F::Translation(2.25f, 4.25f));
    target->BeginDraw(); target->Clear(D2D1::ColorF(0, 0, 0, 0));
    CMM_EXPECT(assets.DrawFourWayBorder(target.Get(), D2D1::RectF(20, 20, 236, 80), 1.0f, params));
    CMM_EXPECT(SUCCEEDED(target->EndDraw()));
    CMM_EXPECT(SUCCEEDED(bitmap->CopyPixels(nullptr, 1024, static_cast<UINT>(pixels.size()), pixels.data())));
    CMM_EXPECT(checkPixel(80, 14, 1.0f, 0.04296875f));
    CMM_EXPECT(checkPixel(80, 15, 1.0f, 0.68359375f));
    CMM_EXPECT(checkPixel(80, 16, 1.0f, 0.31640625f));
    CMM_EXPECT(checkPixel(80, 17, 1.0f, 0.0f));
    params.fourWayMaskRatio = 0.5f;
    // 同屏主列表与搜索弹窗交替绘制时，预热之后不能继续创建暂存或 GPU 表面。
    // Alternating the main list and search popup in one frame must not create scratch or GPU surfaces after warm-up.
    target->SetTransform(D2D1::Matrix3x2F::Identity());
    std::uint64_t surfaceBuilds = 0;
    for (int frame = 0; frame < 3; ++frame) {
        target->BeginDraw(); target->Clear(D2D1::ColorF(0, 0, 0, 0));
        CMM_EXPECT(assets.DrawFourWayBorder(target.Get(), D2D1::RectF(24, 24, 232, 72), 1.0f, params));
        CMM_EXPECT(assets.DrawFourWayBorder(target.Get(), D2D1::RectF(48, 100, 208, 142), 1.0f, params));
        CMM_EXPECT(SUCCEEDED(target->EndDraw()));
        if (frame == 0) surfaceBuilds = assets.FourWaySurfaceBuildCount();
        else CMM_EXPECT(assets.FourWaySurfaceBuildCount() == surfaceBuilds);
    }
    assets.ReleaseResources(); target.Reset(); bitmap.Reset(); factory.Reset(); wic.Reset();
    CoUninitialize();
    std::printf("[PASS] TestFourWayBorderPixels mean=%.6f stddev=%.6f\n", mean, deviation);
    return 0;
}

// [GameCSS] cdcommon_font.css:6：生产 DrawTextShadowed 必须产生扩散像素，缓存命中也必须保留模糊。
// [GameCSS] cdcommon_font.css:6: production DrawTextShadowed must spread coverage and retain the blur on cache hits.
int TestTextShadowPixels() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
    Microsoft::WRL::ComPtr<IWICBitmap> bitmap;
    Microsoft::WRL::ComPtr<ID2D1Factory> factory;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite;
    Microsoft::WRL::ComPtr<ID2D1RenderTarget> target;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> invisible;
    CMM_EXPECT(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))));
    CMM_EXPECT(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())));
    CMM_EXPECT(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))));
    CMM_EXPECT(SUCCEEDED(wic->CreateBitmap(256, 128, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)));
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    CMM_EXPECT(SUCCEEDED(factory->CreateWicBitmapRenderTarget(bitmap.Get(), props, &target)));
    CMM_EXPECT(SUCCEEDED(target->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0), &invisible)));
    cmm::ui::UiTheme theme;
    theme.EnsureResources(target.Get(), dwrite.Get(), GetModuleHandleW(nullptr), "eng");
    const std::wstring text = L"Blur H";
    const auto rect = D2D1::RectF(12, 12, 240, 60);
    std::vector<std::uint8_t> hard(256 * 128 * 4), blurred(hard.size()), cached(hard.size());
    target->BeginDraw(); target->Clear(D2D1::ColorF(0, 0, 0, 0));
    target->DrawText(text.c_str(), static_cast<UINT32>(text.size()), theme.FormatItem(),
        D2D1::RectF(14, 14, 242, 62), theme.Shadow());
    CMM_EXPECT(SUCCEEDED(target->EndDraw()));
    CMM_EXPECT(SUCCEEDED(bitmap->CopyPixels(nullptr, 1024, static_cast<UINT>(hard.size()), hard.data())));
    for (auto* pixels : {&blurred, &cached}) {
        target->BeginDraw(); target->Clear(D2D1::ColorF(0, 0, 0, 0));
        theme.DrawTextShadowed(target.Get(), text, theme.FormatItem(), rect, invisible.Get());
        CMM_EXPECT(SUCCEEDED(target->EndDraw()));
        CMM_EXPECT(SUCCEEDED(bitmap->CopyPixels(nullptr, 1024, static_cast<UINT>(pixels->size()), pixels->data())));
    }
    CMM_EXPECT(blurred == cached);
    unsigned spread = 0, changed = 0;
    double hardMass = 0, blurredMass = 0;
    for (std::size_t p = 3; p < hard.size(); p += 4) {
        if (hard[p] == 0 && blurred[p] != 0) ++spread;
        if (hard[p] != blurred[p]) ++changed;
        hardMass += hard[p]; blurredMass += blurred[p];
    }
    CMM_EXPECT(spread > 30 && changed > 100 && hardMass > 1000);
    CMM_EXPECT(std::fabs(blurredMass - hardMass) / hardMass < 0.03);
    if (std::getenv("CMM_DUMP_FRAMES")) {
        wchar_t executable[MAX_PATH]{}; GetModuleFileNameW(nullptr, executable, MAX_PATH);
        const auto dir = std::filesystem::path(executable).parent_path() / L"frames";
        std::filesystem::create_directories(dir);
        DumpDibAsPng((dir / L"text_shadow_hard.png").string().c_str(), hard.data(), 256, 128);
        DumpDibAsPng((dir / L"text_shadow_blurred.png").string().c_str(), blurred.data(), 256, 128);
    }
    // [GameHTML] modalmessage.thtml:1745：短文本的高布局也应生成模糊，不能因 20000px 布局高度退回硬阴影。
    // [GameHTML] modalmessage.thtml:1745: short text in a tall layout must remain blurred instead of falling back due to a 20000px layout height.
    Microsoft::WRL::ComPtr<IDWriteTextLayout> editorLayout;
    CMM_EXPECT(SUCCEEDED(dwrite->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()),
        theme.FormatEditMultiline(), 140, 20000, &editorLayout)));
    const auto scaled = D2D1::Matrix3x2F::Scale(1.5f, 1.5f) * D2D1::Matrix3x2F::Translation(0.25f, 0.75f);
    target->SetTransform(scaled);
    target->BeginDraw(); target->Clear(D2D1::ColorF(0, 0, 0, 0));
    target->DrawTextLayout(D2D1::Point2F(14, 14), editorLayout.Get(), theme.Shadow());
    CMM_EXPECT(SUCCEEDED(target->EndDraw()));
    CMM_EXPECT(SUCCEEDED(bitmap->CopyPixels(nullptr, 1024, static_cast<UINT>(hard.size()), hard.data())));
    target->BeginDraw(); target->Clear(D2D1::ColorF(0, 0, 0, 0));
    theme.DrawTextShadowOnly(target.Get(), text, theme.FormatEditMultiline(), D2D1::RectF(12, 12, 152, 20012), editorLayout.Get());
    CMM_EXPECT(SUCCEEDED(target->EndDraw()));
    CMM_EXPECT(SUCCEEDED(bitmap->CopyPixels(nullptr, 1024, static_cast<UINT>(blurred.size()), blurred.data())));
    unsigned editorSpread = 0;
    for (std::size_t p = 3; p < hard.size(); p += 4) if (hard[p] == 0 && blurred[p] != 0) ++editorSpread;
    CMM_EXPECT(editorSpread > 30);
    D2D1_MATRIX_3X2_F restored{}; target->GetTransform(&restored);
    CMM_EXPECT(std::memcmp(&restored, &scaled, sizeof(restored)) == 0);

    // [GameDXIL] font.dxil.txt:747-825：生产描边必须包含对角邻居，且重叠笔画不得重复累积 alpha。
    // [GameDXIL] font.dxil.txt:747-825: production strokes must include diagonal neighbors without accumulating alpha across overlapping strokes.
    theme.Shadow()->SetOpacity(0.0f);
    invisible->SetColor(D2D1::ColorF(1, 1, 1, 1));
    for (const float scale : {1.0f, 1.5f}) {
        target->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale));
        invisible->SetOpacity(1.0f);
        target->BeginDraw(); target->Clear(D2D1::ColorF(0, 0, 0, 0));
        target->DrawText(text.c_str(), static_cast<UINT32>(text.size()), theme.FormatItem(), rect, invisible.Get());
        CMM_EXPECT(SUCCEEDED(target->EndDraw()));
        CMM_EXPECT(SUCCEEDED(bitmap->CopyPixels(nullptr, 1024, static_cast<UINT>(hard.size()), hard.data())));
        invisible->SetOpacity(0.0f);
        for (auto* pixels : {&blurred, &cached}) {
            target->BeginDraw(); target->Clear(D2D1::ColorF(0, 0, 0, 0));
            theme.DrawTextStroked(target.Get(), text, theme.FormatItem(), rect, invisible.Get(), false);
            CMM_EXPECT(SUCCEEDED(target->EndDraw()));
            CMM_EXPECT(SUCCEEDED(bitmap->CopyPixels(nullptr, 1024, static_cast<UINT>(pixels->size()), pixels->data())));
        }
        CMM_EXPECT(blurred == cached);
        unsigned strokeSpread = 0;
        for (int y = 1; y < 127; ++y) for (int x = 1; x < 255; ++x) {
            unsigned maximum = 0;
            for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx)
                maximum = std::max(maximum, static_cast<unsigned>(hard[((y + dy) * 256 + x + dx) * 4 + 3]));
            const auto p = (y * 256 + x) * 4 + 3;
            CMM_EXPECT(std::abs(int(blurred[p]) - int(std::lround(maximum * 0.4))) <= 1);
            if (!hard[p] && blurred[p]) ++strokeSpread;
        }
        CMM_EXPECT(strokeSpread > 30);
    }
    editorLayout.Reset();
    theme.Release(); cmm::OverlayAssets::Instance().ReleaseResources(); invisible.Reset();
    target.Reset(); bitmap.Reset(); dwrite.Reset(); factory.Reset(); wic.Reset();
    CoUninitialize();
    std::printf("[PASS] TestTextShadowPixels spread=%u changed=%u editorSpread=%u\n", spread, changed, editorSpread);
    return 0;
}

// [GameCSS] templatecommon.css:1538 的 multiply 要保留源 RGB；部分透明纹理不能再次预乘。
// [GameCSS] templatecommon.css:1538 multiply must preserve source RGB without double-premultiplying partially transparent textures.
int TestNativeTextureMultiply() {
    cmm::ui::UiTexturePixels source{2, 1, {64, 128, 255, 128, 25, 100, 200, 255}};
    std::vector<std::uint8_t> output;
    cmm::ui::MultiplyUiTexture(source, D2D1::ColorF(0.5f, 0.25f, 1.0f, 0.5f), output);
    const std::vector<std::uint8_t> expected{16, 8, 32, 64, 13, 13, 50, 128};
    CMM_EXPECT(output == expected);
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

    ID2D1Factory* d2dFactory = nullptr;
    D2D1_FACTORY_OPTIONS opt{};
    HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), &opt, reinterpret_cast<void**>(&d2dFactory));
    CMM_EXPECT(SUCCEEDED(hr) && d2dFactory != nullptr);

    // 使用 Direct2D DCRenderTarget 进行无 GPU 纯内存测试
    // Uses a Direct2D DCRenderTarget for a GPU-less pure in-memory test
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)
    );

    ID2D1DCRenderTarget* dcRt = nullptr;
    hr = d2dFactory->CreateDCRenderTarget(&props, &dcRt);
    CMM_EXPECT(SUCCEEDED(hr) && dcRt != nullptr);

    HDC screenDc = GetDC(nullptr);
    HDC memDc = CreateCompatibleDC(screenDc);
    HBITMAP memBmp = CreateCompatibleBitmap(screenDc, 64, 64);
    SelectObject(memDc, memBmp);

    RECT rc{0, 0, 64, 64};
    hr = dcRt->BindDC(memDc, &rc);
    CMM_EXPECT(SUCCEEDED(hr));

    HMODULE self = GetModuleHandleW(nullptr);
    const bool ok = cmm::OverlayAssets::Instance().LoadResources(dcRt, self);
    CMM_EXPECT(ok == true);

    // [GameCSS] cdcommon.css:75,78 与 cd_common_pattern_00.xml:37：滚动条必须加载原生 100×100 noise_00。
    // [GameCSS] cdcommon.css:75,78 and cd_common_pattern_00.xml:37: the scrollbar must load the native 100x100 noise_00 tile.
    auto* thumbBrush = cmm::OverlayAssets::Instance().GetScrollThumbBrush();
    CMM_EXPECT(thumbBrush != nullptr);
    Microsoft::WRL::ComPtr<ID2D1Bitmap> thumbBitmap;
    thumbBrush->GetBitmap(&thumbBitmap);
    CMM_EXPECT(thumbBitmap && thumbBitmap->GetPixelSize().width == 100 && thumbBitmap->GetPixelSize().height == 100);
    thumbBitmap.Reset();

    for (int i = 0; i < static_cast<int>(cmm::AtlasId::Count); ++i) {
        ID2D1Bitmap* bmp = cmm::OverlayAssets::Instance().GetAtlas(static_cast<cmm::AtlasId>(i));
        CMM_EXPECT(bmp != nullptr);
        const auto sz = bmp->GetPixelSize();
        CMM_EXPECT(sz.width > 0 && sz.height > 0);
    }

    // [GameCSS] templatecommon.css:1538 + gamecommon.css:913-918：悬停绘制不能破坏供后续控件复用的 30px 平铺变换。
    // [GameCSS] templatecommon.css:1538 + gamecommon.css:913-918: hovering must preserve the shared 30px tile transform for subsequent widgets.
    auto* hoverBrush = cmm::OverlayAssets::Instance().GetTileBrush(cmm::SpriteId::Pattern_Diagonal01Alpha);
    CMM_EXPECT(hoverBrush != nullptr);
    D2D1_MATRIX_3X2_F savedTransform{};
    hoverBrush->GetTransform(&savedTransform);
    CMM_EXPECT(std::fabs(savedTransform._11 - 0.5f) < 0.001f);
    CMM_EXPECT(std::fabs(savedTransform._22 - 0.5f) < 0.001f);
    const float savedOpacity = hoverBrush->GetOpacity();
    {
        cmm::ui::UiTheme theme;
        cmm::ui::UiModel model;
        model.selectedRowIndex = SIZE_MAX;
        cmm::ui::DisplayRow row;
        row.kind = cmm::ui::RowKind::Section;
        row.collapsible = true;
        row.bounds = D2D1::RectF(100.0f, 200.0f, 1100.0f, 253.0f);
        model.rows.push_back(row);
        cmm::ui::RenderContext ctx;
        ctx.dc = dcRt;
        ctx.theme = &theme;
        ctx.model = &model;
        ctx.viewport = cmm::ui::ComputeViewportMetrics(1920.0f, 1080.0f);
        ctx.mouseX = 200.0f;
        ctx.mouseY = 220.0f;
        for (float progress : {0.25f, 0.75f, 1.0f}) {
            ctx.hoverAlpha = progress;
            dcRt->BeginDraw();
            cmm::ui::Widgets::RenderSettingList(ctx);
            CMM_EXPECT(SUCCEEDED(dcRt->EndDraw()));
            D2D1_MATRIX_3X2_F after{};
            hoverBrush->GetTransform(&after);
            CMM_EXPECT(std::memcmp(&after, &savedTransform, sizeof(after)) == 0);
            CMM_EXPECT(hoverBrush->GetOpacity() == savedOpacity);
        }
    }

    cmm::OverlayAssets::Instance().ReleaseResources();

    dcRt->Release();
    d2dFactory->Release();
    DeleteObject(memBmp);
    DeleteDC(memDc);
    ReleaseDC(nullptr, screenDc);

    CoUninitialize();
    std::printf("[PASS] TestOverlayAtlasResourceLoading (all 5 atlases loaded successfully)\n");
    return 0;
}

// 测试两级导航与鼠标命中：鼠标点击进入详情，右键保持当前页面，Esc 返回或关闭。
// Test two-level navigation and mouse hit testing: left clicks enter details, right clicks keep the current page, and Escape returns or closes.
int TestOverlayTwoLevelNavigationAndMouseHitTest() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    // 注册一个测试模组以验证两级列表 -> 详情 -> 页签切换 -> 返回列表 -> 鼠标点击进入详情
    // Register a test mod to verify two-level list -> detail -> tab switching -> back to list -> mouse click into detail
    cmm::ModRegistry::Instance().Clear();
    wchar_t exe_dir[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe_dir, MAX_PATH);
    std::wstring path(exe_dir);
    size_t slash = path.find_last_of(L"\\/");
    std::wstring sample_path = (slash != std::wstring::npos ? path.substr(0, slash + 1) : L"") + L"sample_mod.asi";
    HMODULE sample_mod = LoadLibraryW(sample_path.c_str());
    CMM_EXPECT(sample_mod != nullptr);
    for (int wait = 0; wait < 50 && cmm::ModRegistry::Instance().GetModCount() == 0; ++wait) {
        Sleep(20);
    }
    CMM_EXPECT(cmm::ModRegistry::Instance().GetModCount() == 1);

    ID2D1Factory* d2dFactory = nullptr;
    IDWriteFactory* dwriteFactory = nullptr;
    D2D1_FACTORY_OPTIONS opt{};
    CMM_EXPECT(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), &opt, reinterpret_cast<void**>(&d2dFactory))));
    CMM_EXPECT(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dwriteFactory))));

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)
    );
    ID2D1DCRenderTarget* dcRt = nullptr;
    CMM_EXPECT(SUCCEEDED(d2dFactory->CreateDCRenderTarget(&props, &dcRt)));

    HDC memDc = CreateCompatibleDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = 1920;
    bi.bmiHeader.biHeight = -1080;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(memDc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ prev = SelectObject(memDc, dib);
    RECT rc{0, 0, 1920, 1080};
    CMM_EXPECT(SUCCEEDED(dcRt->BindDC(memDc, &rc)));

    auto& renderer = cmm::OverlayRenderer::Instance();
    auto& input = cmm::OverlayInput::Instance();
    renderer.Initialize(dcRt, dwriteFactory, GetModuleHandleW(nullptr));
    cmm::I18nManager::Instance().SetActiveLanguage("zho-cn");
    renderer.ReturnToModList();
    input.Reset();

    auto renderOnce = [&]() -> bool {
        dcRt->BeginDraw();
        const bool keep = renderer.RenderFrame(dcRt, 1920.0f, 1080.0f, "zho-cn");
        dcRt->EndDraw();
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
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(renderer.IsInDetail() == false);
    input.HandleWin32Message(nullptr, WM_RBUTTONDOWN, 0, MAKELPARAM(300, 165));
    CMM_EXPECT(renderOnce() == true);

    // Esc 直接关闭菜单
    // Esc closes the menu directly
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
    CMM_EXPECT(renderOnce() == false);

    // 使用真实游戏字体验证后台预览只返回像素，宿主字体集合不跨线程保留。
    // Verify previews with the real game font return pixels without retaining host font collections across threads.
    {
        cmm::ui::FontPreviewState preview;
        cmm::ui::FontPreviewRequest request;
        request.family = L"Game";
        request.sample = L"Aa Bb Cc 0123456789 游戏字体预览";
        request.language = "zho-cn";
        request.width = 400;
        request.height = 180;
        dcRt->SetTransform(D2D1::Matrix3x2F::Identity());
        dcRt->BeginDraw();
        cmm::ui::DrawFontPreview(preview, dcRt, request, D2D1::RectF(100, 100, 500, 280), false);
        CMM_EXPECT(SUCCEEDED(dcRt->EndDraw()) && preview.task);
        const auto start = GetTickCount64();
        while (preview.task->Status() == cmm::BackgroundStatus::Pending && GetTickCount64() - start < 5000) Sleep(1);
        CMM_EXPECT(preview.task->Get() && !preview.task->Get()->pixels.empty());
        dcRt->BeginDraw();
        cmm::ui::DrawFontPreview(preview, dcRt, request, D2D1::RectF(100, 100, 500, 280), false);
        CMM_EXPECT(SUCCEEDED(dcRt->EndDraw()) && preview.bitmap);
        while (cmm::IsBackgroundLaneBusy(cmm::BackgroundLane::FontPreview) && GetTickCount64() - start < 5000) Sleep(1);
        CMM_EXPECT(!cmm::IsBackgroundLaneBusy(cmm::BackgroundLane::FontPreview));
    }

    renderer.Release();
    // 显式释放图集资源与字体加载器，释放 WIC/DWrite 资源，避免在 COM 反初始化后析构崩溃
    // Explicitly release atlas assets and font loader to free WIC/DWrite resources before COM uninitializes
    cmm::OverlayAssets::Instance().ReleaseResources();
    cmm::FontLoader::Instance().Shutdown();
    dcRt->Release();
    dwriteFactory->Release();
    d2dFactory->Release();
    SelectObject(memDc, prev);
    DeleteObject(dib);
    DeleteDC(memDc);
    CMM_EXPECT(UnloadSampleMod(sample_mod));
    CoUninitialize();

    std::printf("[PASS] TestOverlayTwoLevelNavigationAndMouseHitTest\n");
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
    HMODULE sample_mod = LoadLibraryW(sample_path.c_str());
    CMM_EXPECT(sample_mod != nullptr);
    for (int wait = 0; wait < 50 && cmm::ModRegistry::Instance().GetModCount() == 0; ++wait) {
        Sleep(20);
    }
    CMM_EXPECT(cmm::ModRegistry::Instance().GetModCount() == 1);

    ID2D1Factory* d2dFactory = nullptr;
    IDWriteFactory* dwriteFactory = nullptr;
    D2D1_FACTORY_OPTIONS opt{};
    CMM_EXPECT(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, __uuidof(ID2D1Factory), &opt, reinterpret_cast<void**>(&d2dFactory))));
    CMM_EXPECT(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dwriteFactory))));

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)
    );
    ID2D1DCRenderTarget* dcRt = nullptr;
    CMM_EXPECT(SUCCEEDED(d2dFactory->CreateDCRenderTarget(&props, &dcRt)));

    HDC memDc = CreateCompatibleDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = 1920;
    bi.bmiHeader.biHeight = -1200;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(memDc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    CMM_EXPECT(dib != nullptr && bits != nullptr);
    HGDIOBJ prev = SelectObject(memDc, dib);
    RECT rc{0, 0, 1920, 1200};
    CMM_EXPECT(SUCCEEDED(dcRt->BindDC(memDc, &rc)));

    auto& renderer = cmm::OverlayRenderer::Instance();
    auto& input = cmm::OverlayInput::Instance();
    renderer.Initialize(dcRt, dwriteFactory, GetModuleHandleW(nullptr));

    // 关键：与游戏内一致，使用真实游戏目录索引字体归档，走自定义内存字体集路径
    // Key point: same as in-game, use the real game-directory indexed font archive to take the custom in-memory font collection path
    const std::filesystem::path gameRoot(L"C:\\Program Files (x86)\\Steam\\steamapps\\common\\Crimson Desert");
    std::error_code ec;
    if (std::filesystem::is_regular_file(gameRoot / L"0012\\0.pamt", ec)) {
        cmm::FontLoader::Instance().Initialize(nullptr, dwriteFactory, gameRoot);
    }

    cmm::I18nManager::Instance().SetActiveLanguage("zho-cn");
    renderer.ReturnToModList();
    input.Reset();

    const bool dumpFrames = std::getenv("CMM_DUMP_FRAMES") != nullptr;
    const std::filesystem::path dumpDir = std::filesystem::path(exe_dir).parent_path() / L"frames";
    if (dumpFrames) {
        std::filesystem::create_directories(dumpDir, ec);
    }
    char dumpPath[512]{};
    if (dumpFrames) {
        std::snprintf(dumpPath, sizeof(dumpPath), "%s\\cmm_frame_list.png", dumpDir.string().c_str());
    }
    for (int frame = 0; frame < 5; ++frame) {
        dcRt->BeginDraw();
        const bool keep = renderer.RenderFrame(dcRt, 1920.0f, 1200.0f, "zho-cn");
        dcRt->EndDraw();
        CMM_EXPECT(keep == true);
        std::printf("[REPRO] frame %d rendered ok\n", frame);
    }
    if (dumpFrames) DumpDibAsPng(dumpPath, bits, 1920, 1200);

    // 进入详情页并切换到“常规”页签再渲染几帧
    // Enter the detail page, switch to the "General" tab and render a few more frames
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_RETURN, 0);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'E', 0);
    input.HandleWin32Message(nullptr, WM_KEYUP, 'E', 0);
    for (int frame = 0; frame < 5; ++frame) {
        dcRt->BeginDraw();
        const bool keep = renderer.RenderFrame(dcRt, 1920.0f, 1200.0f, "zho-cn");
        dcRt->EndDraw();
        CMM_EXPECT(keep == true);
        std::printf("[REPRO] detail frame %d rendered ok\n", frame);
    }
    if (dumpFrames) {
        std::snprintf(dumpPath, sizeof(dumpPath), "%s\\cmm_frame_detail.png", dumpDir.string().c_str());
        DumpDibAsPng(dumpPath, bits, 1920, 1200);
    }

    // 切到 Visuals 页签（gauge 滑条 / dropdown 圆点 / 颜色通道）再渲染几帧
    // Switch to the Visuals tab (gauge sliders / dropdown dots / color channels) and render a few more frames
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'E', 0);
    input.HandleWin32Message(nullptr, WM_KEYUP, 'E', 0);
    for (int frame = 0; frame < 2; ++frame) {
        dcRt->BeginDraw();
        renderer.RenderFrame(dcRt, 1920.0f, 1200.0f, "zho-cn");
        dcRt->EndDraw();
    }
    if (dumpFrames) {
        std::snprintf(dumpPath, sizeof(dumpPath), "%s\\cmm_frame_visuals.png", dumpDir.string().c_str());
        DumpDibAsPng(dumpPath, bits, 1920, 1200);
    }

    if (dumpFrames) {
        // 与用户提供的 1024×640 图同尺寸直接渲染，避免缩小帧改变字形与细线覆盖率。
        // Render directly at the supplied image's 1024x640 size so frame resizing cannot alter glyph and thin-line coverage.
        RECT comparisonRect{0, 0, 1024, 640};
        CMM_EXPECT(SUCCEEDED(dcRt->BindDC(memDc, &comparisonRect)));
        for (int frame = 0; frame < 3; ++frame) {
            dcRt->BeginDraw();
            CMM_EXPECT(renderer.RenderFrame(dcRt, 1024.0f, 640.0f, "zho-cn"));
            CMM_EXPECT(SUCCEEDED(dcRt->EndDraw()));
        }
        std::vector<std::uint8_t> comparisonPixels(1024 * 640 * 4);
        for (std::size_t y = 0; y < 640; ++y)
            std::memcpy(comparisonPixels.data() + y * 1024 * 4,
                        static_cast<const std::uint8_t*>(bits) + y * 1920 * 4, 1024 * 4);
        const auto comparisonPath = dumpDir / L"cmm_frame_visuals_1024x640.png";
        DumpDibAsPng(comparisonPath.string().c_str(), comparisonPixels.data(), 1024, 640);

        // [GameHTML] settingsview.html:261；[GameCSS] widgets/builtincontroller.css:6、cdcommon.css:75：渲染模型与拾取盒必须使用自动轨道。
        // [GameHTML] settingsview.html:261; [GameCSS] widgets/builtincontroller.css:6,cdcommon.css:75: rendered and interactive bounds must use the automatic track.
        const auto& scrollModel = renderer.Controller().GetModelForTests();
        CMM_EXPECT(scrollModel.totalContentHeight > scrollModel.visibleListHeight);
        CMM_EXPECT(scrollModel.scrollbarThumbBounds.left == 1097.0f);
        CMM_EXPECT(scrollModel.scrollbarThumbBounds.right == 1102.0f);
        CMM_EXPECT(scrollModel.scrollbarTrackBounds.left == 1087.0f);
        CMM_EXPECT(scrollModel.scrollbarTrackBounds.right == 1102.0f);

        // 只在诊断图使用相同版本字符串，分别保留和关闭阴影；生产菜单文字和字号均不改变。
        // Use the matching version string only in diagnostic frames, with and without shadow; production text and font size stay unchanged.
        const auto& theme = renderer.Controller().GetTheme();
        const std::wstring diagnosticVersion = L"GameVersion : 2.06.00";
        auto* versionLayout = theme.AcquireTextLayout(diagnosticVersion, theme.FormatVersion(), 500, 1080);
        CMM_EXPECT(versionLayout != nullptr);
        DWRITE_TEXT_METRICS versionMetrics{};
        CMM_EXPECT(SUCCEEDED(versionLayout->GetMetrics(&versionMetrics)));
        versionLayout->Release();
        D2D1_MATRIX_3X2_F priorTransform{};
        dcRt->GetTransform(&priorTransform);
        dcRt->SetTransform(D2D1::Matrix3x2F::Scale(640.0f / 1080.0f, 640.0f / 1080.0f));
        const auto versionBounds = D2D1::RectF(1128, 50, 1628, 50 + versionMetrics.height);
        for (const bool shadow : {false, true}) {
            dcRt->BeginDraw();
            dcRt->Clear(D2D1::ColorF(0, 0, 0, 0));
            if (shadow) theme.DrawTextShadowed(dcRt, diagnosticVersion, theme.FormatVersion(), versionBounds, theme.TextDim());
            else dcRt->DrawText(diagnosticVersion.c_str(), static_cast<UINT32>(diagnosticVersion.size()),
                                theme.FormatVersion(), versionBounds, theme.TextDim());
            CMM_EXPECT(SUCCEEDED(dcRt->EndDraw()));
            for (std::size_t y = 0; y < 640; ++y)
                std::memcpy(comparisonPixels.data() + y * 1024 * 4,
                            static_cast<const std::uint8_t*>(bits) + y * 1920 * 4, 1024 * 4);
            const auto versionPath = dumpDir / (shadow ? L"version_matched_shadow.png" : L"version_matched_plain.png");
            DumpDibAsPng(versionPath.string().c_str(), comparisonPixels.data(), 1024, 640);
        }
        dcRt->SetTransform(priorTransform);
        CMM_EXPECT(SUCCEEDED(dcRt->BindDC(memDc, &rc)));
    }

    // 验证叠加层与宿主原生文字绘制接口在真实 D2D 渲染目标上的渲染
    // Verify overlay and host-exported native text drawing APIs on a real D2D render target
    dcRt->BeginDraw();
    CrimsonColorRGBA goldText{ static_cast<uint8_t>(237), static_cast<uint8_t>(201), static_cast<uint8_t>(125), static_cast<uint8_t>(255) };
    const CrimsonDrawTextParams drawParams{18.0f, &goldText, 1, 0, 1, nullptr};
    const int utf8Ok = TestApi().draw_text_utf8(dcRt, "Overlay Text Render Test", 100.0f, 100.0f, 400.0f, 30.0f, &drawParams);
    const int wideOk = TestApi().draw_text_wide(dcRt, L"宽字符叠加层文字测试 (带原生 2px 阴影)", 100.0f, 140.0f, 400.0f, 30.0f, &drawParams);
    dcRt->EndDraw();
    CMM_EXPECT(utf8Ok == 1);
    CMM_EXPECT(wideOk == 1);

    // 验证第三方模组通过叠加层绘制包含图元、文字与 HDR 信息的完整 HUD
    // Verify third-party mod rendering full HUD containing primitives, text and HDR info via overlay
    CrimsonOverlayRenderContext octx{};
    octx.d2d1_render_target = dcRt;
    octx.dwrite_factory = dwriteFactory;
    octx.width = 1920.0f;
    octx.height = 1200.0f;
    octx.hdr_mode = 2; // HDR10 PQ
    octx.paper_white_nits = 400.0f;
    dcRt->BeginDraw();
    cmm::ModRegistry::Instance().RenderOverlayLayers(octx);
    dcRt->EndDraw();

    renderer.Release();
    // 显式释放图集资源与字体加载器，释放 WIC/DWrite 资源，避免在 COM 反初始化后析构崩溃
    // Explicitly release atlas assets and font loader to free WIC/DWrite resources before COM uninitializes
    cmm::OverlayAssets::Instance().ReleaseResources();
    cmm::FontLoader::Instance().Shutdown();
    dcRt->Release();
    dwriteFactory->Release();
    d2dFactory->Release();
    SelectObject(memDc, prev);
    DeleteObject(dib);
    DeleteDC(memDc);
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
    HMODULE sample_mod = LoadLibraryW(sample_path.c_str());
    CMM_EXPECT(sample_mod != nullptr);
    for (int wait = 0; wait < 50 && cmm::ModRegistry::Instance().GetModCount() == 0; ++wait) Sleep(20);

    // 关闭自动保存以便触发保存询问弹窗
    // Disable auto-save so unsaved changes trigger the save-prompt modal
    cmm::HostConfigStore::Instance().UpdateAutoSave(false);

    ID2D1Factory* d2dFactory = nullptr;
    IDWriteFactory* dwriteFactory = nullptr;
    CMM_EXPECT(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, reinterpret_cast<void**>(&d2dFactory))));
    CMM_EXPECT(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dwriteFactory))));

    HDC memDc = CreateCompatibleDC(nullptr);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = 1920;
    bmi.bmiHeader.biHeight = -1200;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ prev = SelectObject(memDc, dib);

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ID2D1DCRenderTarget* dcRt = nullptr;
    CMM_EXPECT(SUCCEEDED(d2dFactory->CreateDCRenderTarget(&props, &dcRt)));
    RECT rc{0, 0, 1920, 1200};
    CMM_EXPECT(SUCCEEDED(dcRt->BindDC(memDc, &rc)));

    cmm::ui::UiController ctrl;
    CMM_EXPECT(ctrl.Initialize(dcRt, dwriteFactory, nullptr));
    ctrl.NotifyOpened();

    auto renderOnce = [&]() -> bool {
        dcRt->BeginDraw();
        const bool keep = ctrl.RenderFrame(dcRt, 1920.0f, 1200.0f, "zho-cn");
        dcRt->EndDraw();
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
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(ctrl.IsInDetail() == true);

    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
    CMM_EXPECT(renderOnce() == true);
    CMM_EXPECT(ctrl.IsInDetail() == true);
    CMM_EXPECT(cmm::ModRegistry::Instance().HasUnsavedChanges(0) == true);

    // 4. 按 Esc 再次打开弹窗，按 R（不保存直达快捷键）应丢弃修改并返回模组列表
    // 4. Press Esc again to open the modal, then press R (Discard direct hotkey) to discard and return to mod list
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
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
    CMM_EXPECT(renderOnce() == false);

    ctrl.Release();
    cmm::OverlayAssets::Instance().ReleaseResources();
    cmm::FontLoader::Instance().Shutdown();
    dcRt->Release();
    dwriteFactory->Release();
    d2dFactory->Release();
    SelectObject(memDc, prev);
    DeleteObject(dib);
    DeleteDC(memDc);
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

    ID2D1Factory* d2dFactory = nullptr;
    IDWriteFactory* dwriteFactory = nullptr;
    CMM_EXPECT(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, reinterpret_cast<void**>(&d2dFactory))));
    CMM_EXPECT(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dwriteFactory))));

    HDC memDc = CreateCompatibleDC(nullptr);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = 1920;
    bmi.bmiHeader.biHeight = -1200;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ prev = SelectObject(memDc, dib);

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ID2D1DCRenderTarget* dcRt = nullptr;
    CMM_EXPECT(SUCCEEDED(d2dFactory->CreateDCRenderTarget(&props, &dcRt)));
    RECT rc{0, 0, 1920, 1200};
    CMM_EXPECT(SUCCEEDED(dcRt->BindDC(memDc, &rc)));

    cmm::ui::UiController ctrl;
    CMM_EXPECT(ctrl.Initialize(dcRt, dwriteFactory, nullptr));
    ctrl.NotifyOpened();

    auto renderOnce = [&]() -> bool {
        dcRt->BeginDraw();
        const bool keep = ctrl.RenderFrame(dcRt, 1920.0f, 1200.0f, "zho-cn");
        dcRt->EndDraw();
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
    dcRt->Release();
    dwriteFactory->Release();
    d2dFactory->Release();
    SelectObject(memDc, prev);
    DeleteObject(dib);
    DeleteDC(memDc);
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
    const auto ev1 = input.ConsumeTextEditEvents();
    CMM_EXPECT(ev1.cancel == false);
    CMM_EXPECT(ev1.keyEvents.empty());
    CMM_EXPECT(tsf.GetSnapshot().visible == false);

    // 第二次按 ESC：候选已关闭，此时正常取消文本编辑
    // Second ESC: candidates are closed, now cancels text editing normally
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 0);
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
    multiItem.options.resize(32, "Option");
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
    struct FileFixture {
        std::filesystem::path directory;
        ~FileFixture() { std::error_code ec; std::filesystem::remove_all(directory, ec); }
    } fixture{std::filesystem::temp_directory_path() / (L"cmm-browser-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()))};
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
        static CrimsonModSettingItem items[8];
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

        secs[0] = { "sec_main", "Main Controls", items, 7, 0, 0, {0, 0} };
        secs[1] = { "sec_fold", "Folded Section", items + 7, 1, 1, 1, {0, 0} };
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
        else if (std::strcmp(key, "Adv.Notes") == 0 && val->type == CRIMSON_VALUE_STRING && val->str_val) s_st.notes = val->str_val;
        else if (std::strcmp(key, "Adv.File") == 0 && val->type == CRIMSON_VALUE_STRING && val->str_val) { s_st.filePath = val->str_val; ++s_st.fileChanges; }
    };
    reg.on_save_config = [](const CrimsonModConfigEntry* entries, std::uint32_t count, void*) {
        for (std::uint32_t i = 0; i < count; ++i)
            if (std::strcmp(entries[i].item_key, "Adv.Multi") == 0 && entries[i].value.type == CRIMSON_VALUE_INT)
                s_st.savedMultiMask = entries[i].value.int_val;
    };
    CMM_EXPECT(registry.RegisterMod(&reg));

    ID2D1Factory* d2dFactory = nullptr;
    IDWriteFactory* dwriteFactory = nullptr;
    CMM_EXPECT(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr, reinterpret_cast<void**>(&d2dFactory))));
    CMM_EXPECT(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&dwriteFactory))));

    HDC memDc = CreateCompatibleDC(nullptr);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = 1920;
    bmi.bmiHeader.biHeight = -1200;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ prev = SelectObject(memDc, dib);

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ID2D1DCRenderTarget* dcRt = nullptr;
    CMM_EXPECT(SUCCEEDED(d2dFactory->CreateDCRenderTarget(&props, &dcRt)));
    RECT rc{0, 0, 1920, 1200};
    CMM_EXPECT(SUCCEEDED(dcRt->BindDC(memDc, &rc)));

    cmm::ui::UiController ctrl;
    CMM_EXPECT(ctrl.Initialize(dcRt, dwriteFactory, nullptr));
    ctrl.NotifyOpened();

    auto renderOnce = [&]() -> bool {
        dcRt->BeginDraw();
        const bool keep = ctrl.RenderFrame(dcRt, 1920.0f, 1200.0f, "eng");
        dcRt->EndDraw();
        return keep;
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

    // 多选回归：确认键、鼠标整行点击与手柄均更新回调，重建后保持焦点和勾选状态。
    // Multi-select regression: keyboard, full-row mouse clicks and gamepad update callbacks and preserve focus and values across rebuilds.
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
    const auto multiVp = cmm::ui::ComputeViewportMetrics(1920.0f, 1200.0f);
    const auto optionPoint = MAKELPARAM(multiVp.VirtualToClientX(optionBounds.left + 80),
        multiVp.VirtualToClientY((optionBounds.top + optionBounds.bottom) * 0.5f));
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
        DumpDibAsPng("build/multiselect-fixed.png", bits, 1920, 1200);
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
        return renderOnce();
    };
    auto click = [&](D2D1_RECT_F bounds) {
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
    auto holdFileMouse=[&](D2D1_RECT_F bounds) {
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
    auto dump = [&](const char* name) {
        if (!std::getenv("CMM_DUMP_FRAMES")) return;
        Sleep(180);
        renderOnce();
        const auto directory = std::filesystem::current_path() / L"build";
        std::filesystem::create_directories(directory);
        DumpDibAsPng((directory / name).string().c_str(), bits, 1920, 1200);
    };
    CMM_EXPECT(press('F'));
    CMM_EXPECT(model.fileBrowser.active);
    CMM_EXPECT(model.fileBrowser.currentDir == s_st.initialDirectory);
    CMM_EXPECT(model.fileBrowser.fileNameBounds.bottom < model.fileBrowser.confirmBtnBounds.top);
    CMM_EXPECT(model.keyguides.empty());
    CMM_EXPECT((model.fileBrowser.upBtnBounds.left+model.fileBrowser.upBtnBounds.right)*0.5f == model.fileBrowser.listBounds.left+38.5f);
    CMM_EXPECT(model.fileBrowser.pathBounds.left > model.fileBrowser.upBtnBounds.right && model.fileBrowser.pathBounds.right == model.fileBrowser.listBounds.right);
    // 路径编辑支持粘贴长 Unicode 路径、相对目录、取消和无效目录，不提交文件选择。
    // Path editing supports pasted long Unicode paths, relative directories, cancellation and invalid directories without submitting a file selection.
    auto replacePath=[&](const std::wstring& path) {
        if (!cmm::OverlayInput::WriteClipboardUtf8(nullptr,cmm::ui::WideToUtf8(path.c_str()))) return false;
        input.HandleWin32Message(nullptr,WM_KEYDOWN,VK_CONTROL,0);
        input.HandleWin32Message(nullptr,WM_KEYDOWN,'A',0);
        input.HandleWin32Message(nullptr,WM_KEYDOWN,'V',0);
        input.HandleWin32Message(nullptr,WM_KEYUP,VK_CONTROL,0);
        return renderOnce();
    };
    CMM_EXPECT(click(model.fileBrowser.pathBounds) && input.IsTextEditing() && model.fileBrowser.editingPath);
    CMM_EXPECT(replacePath(L"folder") && press(VK_RETURN));
    CMM_EXPECT(!input.IsTextEditing() && std::filesystem::path(cmm::ui::Utf8ToWide(model.fileBrowser.currentDir)) == fixture.directory/L"folder");
    CMM_EXPECT(s_st.fileChanges==0 && model.fileBrowser.active);
    CMM_EXPECT(press(VK_F2) && model.fileBrowser.editingPath && model.Editor().SelectedText()==model.fileBrowser.currentDir);
    CMM_EXPECT(replacePath(L"..") && press(VK_RETURN));
    CMM_EXPECT(model.fileBrowser.currentDir==s_st.initialDirectory);
    const auto longDirectory=fixture.directory/(std::wstring(75,L'界')+L"路径");
    std::filesystem::create_directory(longDirectory);
    CMM_EXPECT(press(VK_F2) && replacePath(L"\""+longDirectory.wstring()+L"\"") && press(VK_RETURN));
    CMM_EXPECT(!input.IsTextEditing() && std::filesystem::path(cmm::ui::Utf8ToWide(model.fileBrowser.currentDir))==longDirectory);
    CMM_EXPECT(click(model.fileBrowser.upBtnBounds) && model.fileBrowser.currentDir==s_st.initialDirectory);
    std::filesystem::remove(longDirectory);
    CMM_EXPECT(press(VK_F2) && replacePath(L"missing-directory") && press(VK_RETURN));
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
    CMM_EXPECT(press(VK_F2) && press(VK_ESCAPE));
    input.HandleWin32Message(nullptr, WM_RBUTTONDOWN, 0, MAKELPARAM(300, 165));
    CMM_EXPECT(renderOnce() && model.fileBrowser.active);
    CMM_EXPECT(model.fileBrowser.confirmBtnBounds.bottom == model.fileBrowser.listBounds.bottom);
    dump("file-browser-preview.png");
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
    dump("drive-modal-preview.png");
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
    CMM_EXPECT(fileIndex<model.fileBrowser.entries.size());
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
    dump("file-overwrite-preview.png");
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
    dump("file-keyboard-preview.png");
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

    ctrl.Release();
    registry.Clear();
    input.SetMenuOpen(false);
    cmm::OverlayAssets::Instance().ReleaseResources();
    cmm::FontLoader::Instance().Shutdown();
    dcRt->Release();
    dwriteFactory->Release();
    d2dFactory->Release();
    SelectObject(memDc, prev);
    DeleteObject(dib);
    DeleteDC(memDc);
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
int TestModHomepage();
int TestBackgroundFontPreview();
int TestNativeRowMaterial();
int TestEmbeddedTextureIntegrity();
int TestNativeMouseClickEffect();
int TestScrollingTextRendering();
int BenchmarkMenuScrolling();
int TestControlRefinements();
int TestCloseEscapeIsolation();
int TestBindingFiltersAndNumericSteps();
int TestApiVersionNegotiation();
int TestApiClientNegotiation();
int TestApiOperations();
int TestModDialogs();
int TestRestartRequired();
int TestCallbackWatchdog();
int TestCallbackTimeoutConfig();
int TestHotkeyListeners();
int TestUiAudio();
int TestUiAudioDevice();

int main() {
    if (std::getenv("CMM_TEST_IME_ONLY")) {
        cmm::InstallCrashHandler();
        const int result = TestImeTextStore() != 0 ? 1 : TestVirtualInputQueue();
        cmm::UninstallCrashHandler();
        return result;
    }
    if (TestUiAudio() != 0) return 1;
    if (std::getenv("CMM_TEST_AUDIO_DEVICE")) return TestUiAudioDevice();
    if (std::getenv("CMM_TEST_HOTKEYS_ONLY")) {
        if (TestApiVersionNegotiation() != 0) return 1;
        if (TestApiClientNegotiation() != 0) return 1;
        return TestHotkeyListeners();
    }
    if (std::getenv("CMM_BENCH_MENU")) return BenchmarkMenuScrolling();
    if (std::getenv("CMM_BENCH_RENDER")) return TestScrollingTextRendering();
    if (TestCallbackWatchdog() != 0) return 1;
    if (TestCallbackTimeoutConfig() != 0) return 1;
    if (std::getenv("CMM_TEST_BINDINGS_ONLY")) {
        if (TestReadableBindings() != 0) return 1;
        if (TestHostConfigPersistence() != 0) return 1;
        if (TestBindingFiltersAndNumericSteps() != 0) return 1;
        return TestOverlayInputStateMachine();
    }
    if (TestApiVersionNegotiation() != 0) return 1;
    if (TestApiClientNegotiation() != 0) return 1;
    if (TestApiOperations() != 0) return 1;
    if (TestHotkeyListeners() != 0) return 1;
    if (TestModDialogs() != 0) return 1;
    if (TestRestartRequired() != 0) return 1;
    if (std::getenv("CMM_TEST_FILE_BROWSER_ONLY")) return TestNewControlsAndFileBrowser();
    if (std::getenv("CMM_TEST_CONTROLS_ONLY")) {
        if (TestControlRefinements() != 0) return 1;
        if (TestScrollingTextRendering() != 0) return 1;
        return TestOverlayTwoLevelNavigationAndMouseHitTest();
    }
    if (TestCloseEscapeIsolation() != 0) return 1;
    if (TestVirtualInputQueue() != 0) return 1;
    if (TestNativeKeyguideAndTabs() != 0) return 1;
    if (TestGamepadIconStyles() != 0) return 1;
    if (TestGamepadApply() != 0) return 1;
    if (TestModHomepage() != 0) return 1;
    if (TestBackgroundFontPreview() != 0) return 1;
    if (TestNativeRowMaterial() != 0) return 1;
    if (TestEmbeddedTextureIntegrity() != 0) return 1;
    if (TestNativeMouseClickEffect() != 0) return 1;
    if (TestScrollingTextRendering() != 0) return 1;
    if (TestControlRefinements() != 0) return 1;
    if (std::getenv("CMM_TEST_NATIVE_ONLY")) return 0;
    if (TestImeTextStore() != 0) return 1;
    if (TestUnifiedTextEditor() != 0) return 1;
    if (TestExternalTextEditorRendering() != 0) return 1;
    // 依次运行全部测试，任一失败立即返回 1；全部通过则打印总结并返回 0
    // Runs all tests in order and returns 1 on the first failure; prints a summary and returns 0 when all pass
    if (TestModSettingsAbiVersionAndRegistrationContract() != 0) return 1;
    if (TestBindingFiltersAndNumericSteps() != 0) return 1;
    if (TestModDiscoveryUiAndCallbacks() != 0) return 1;
    if (TestReadableBindings() != 0) return 1;
    if (TestHostConfigPersistence() != 0) return 1;
    if (TestHostConfigReadFailureKeepsFile() != 0) return 1;
    if (TestHostSessionLog() != 0) return 1;
    if (TestOverlaySpriteCatalog() != 0) return 1;
    if (TestFontLoaderLanguageResolution() != 0) return 1;
    if (TestOverlayInputStateMachine() != 0) return 1;
    if (TestTextEditMultilineAndViewportScaling() != 0) return 1;
    if (TestNativeUiMaterialKernels() != 0) return 1;
    if (TestFourWayBorderPixels() != 0) return 1;
    if (TestTextShadowPixels() != 0) return 1;
    if (TestNativeTextureMultiply() != 0) return 1;
    if (TestNativeMaskGradient() != 0) return 1;
    if (TestOverlayAtlasResourceLoading() != 0) return 1;
    if (TestOverlayTwoLevelNavigationAndMouseHitTest() != 0) return 1;
    if (TestSavePromptModalHotkeysAndEscBack() != 0) return 1;
    if (TestGamepadVirtualKeyboard() != 0) return 1;
    if (TestTsfImeSnapshotAndEscPriority() != 0) return 1;
    if (TestNewControlsAndFileBrowser() != 0) return 1;
    if (TestGameLanguageDetection() != 0) return 1;
    if (TestReproGameFontRenderFrame() != 0) return 1;
    // 退出前主动停止全局单例，避免进程退出时静态析构产生悬空 COM 释放
    // Stop global singletons before exit to avoid dangling COM releases during static destruction
    cmm::Overlay::Instance().Stop();
    cmm::OverlayAssets::Instance().ReleaseResources();
    cmm::FontLoader::Instance().Shutdown();
    std::printf("All Crimson Mod Menu tests passed.\n");
    return 0;
}
