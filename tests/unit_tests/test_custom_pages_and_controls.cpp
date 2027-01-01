// 文件用途：验证 Mod 自绘入口页、自绘 Tab 页与嵌入式 draw_control/focus_control/get_theme_palette 的兼容与交互行为
// File purpose: verifies mod-level custom page entry, tab-level custom canvas, and embedded draw_control/focus_control/get_theme_palette behavior

#include "crimson_mod_menu.hpp"
#include "bridge/cmm_i18n.h"
#include "core/cmm_config.h"
#include "mod_discovery/cmm_registry.h"
#include "overlay/ui/cmm_ui_controller.h"
#include "cmm_headless_render.h"
#include "test_gfx_record.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <thread>

#define CPC_EXPECT(cond)                                                                      \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            std::fprintf(stderr, "Assertion failed: %s (%s:%d)\n", #cond, __FILE__, __LINE__); \
            return 1;                                                                         \
        }                                                                                     \
    } while (0)

namespace {

const CrimsonModMenuApiV1& TestApi() {
    static CrimsonModMenuApiV1 api{};
    if (api.struct_size == 0) {
        api.struct_size = sizeof(api);
        CrimsonModMenu_GetApi(CRIMSON_MOD_MENU_API_VERSION_1, &api, sizeof(api));
    }
    return api;
}

struct TestModState {
    int modPageEnter = 0;
    int modPageRender = 0;
    int modPageExit = 0;
    int tabPageEnter = 0;
    int tabPageRender = 0;
    int tabPageExit = 0;
    uint32_t lastToggleState = 0;
    uint32_t lastSliderState = 0;
    uint32_t lastKeyguideIconState = 0;
    uint32_t lastKeyguideButtonState = 0;
    uint32_t lastScrollbarState = 0;
    uint32_t lastTabBarState = 0;
    uint32_t lastSectionState = 0;
    int lastPanelSheetOk = 0;
    float scrollOffset = 0.0f;
    uint32_t tabBarIndex = 0;
    bool toggleValue = false;
    float sliderValue = 0.5f;
    bool focusMovedDown = false;
};

int GetInfo(const char*, CrimsonModInfo* out, void*) {
    out->mod_name = "CustomPageTest";
    out->mod_description = "Test mod";
    return 1;
}

int GetTabs(const char*, CrimsonModTabList* out, void*) {
    static const CrimsonModTabDescriptor tabs[] = {
        {"tab_std", "Standard"},
        {"tab_custom", "CustomTab"}
    };
    out->tabs = tabs;
    out->tab_count = 2;
    return 1;
}

int GetTabContent(const char* tab_key, const char*, CrimsonModTabContent* out, void* ud) {
    auto* st = static_cast<TestModState*>(ud);
    static CrimsonModSettingItem items[2]{};
    items[0] = {};
    items[0].key = "TestToggle";
    items[0].title = "Test Toggle";
    items[0].control_type = CRIMSON_CONTROL_TOGGLE;
    items[0].default_value.type = CRIMSON_VALUE_BOOL;
    items[0].default_value.bool_val = 0;
    items[0].current_value.type = CRIMSON_VALUE_BOOL;
    items[0].current_value.bool_val = st->toggleValue ? 1 : 0;

    items[1] = {};
    items[1].key = "TestSlider";
    items[1].title = "Test Slider";
    items[1].control_type = CRIMSON_CONTROL_SLIDER;
    items[1].default_value.type = CRIMSON_VALUE_FLOAT;
    items[1].default_value.float_val = 0.5f;
    items[1].current_value.type = CRIMSON_VALUE_FLOAT;
    items[1].current_value.float_val = st->sliderValue;
    items[1].constraints.min_value = 0.0f;
    items[1].constraints.max_value = 1.0f;
    items[1].constraints.step = 0.1f;

    static CrimsonModSection sec{};
    sec.key = "sec_main";
    sec.title = "Main";
    sec.items = items;
    sec.item_count = (std::strcmp(tab_key, "tab_std") == 0) ? 2u : 0u;
    out->sections = &sec;
    out->section_count = (std::strcmp(tab_key, "tab_std") == 0) ? 1u : 0u;
    return 1;
}

void OnSettingChanged(const char*, const char* item_key, const CrimsonSettingValue* val, void* ud) {
    auto* st = static_cast<TestModState*>(ud);
    if (std::strcmp(item_key, "TestToggle") == 0 && val->type == CRIMSON_VALUE_BOOL) {
        st->toggleValue = val->bool_val != 0;
    } else if (std::strcmp(item_key, "TestSlider") == 0 && val->type == CRIMSON_VALUE_FLOAT) {
        st->sliderValue = val->float_val;
    }
}

void OnModPageEnter(const char*, void* ud) { ++static_cast<TestModState*>(ud)->modPageEnter; }
void OnModPageExit(const char*, void* ud) { ++static_cast<TestModState*>(ud)->modPageExit; }
void OnModPageRender(const char*, const CrimsonCustomRenderContext* ctx, void* ud) {
    auto* st = static_cast<TestModState*>(ud);
    ++st->modPageRender;
    const auto& api = TestApi();
    CrimsonScrollbarDrawOptions sb{};
    sb.struct_size = sizeof(sb);
    sb.offset = 0.0f;
    sb.content_height = 600.0f;
    sb.viewport_height = 300.0f;
    float scrollOut = 0.0f;
    const bool scrollBegun = api.begin_scroll_area(ctx->left + 10.0f, ctx->top + 10.0f,
                                                   ctx->right - 10.0f, ctx->bottom - 10.0f, &sb, &scrollOut) != 0;
    if (!scrollBegun) return;
    st->lastToggleState = api.draw_control("cpc_mod", "tab_std", "TestToggle",
                                           ctx->left + 20.0f, ctx->top + 20.0f,
                                           ctx->left + 620.0f, ctx->top + 73.0f, nullptr);
    st->lastSliderState = api.draw_control("cpc_mod", "tab_std", "TestSlider",
                                           ctx->left + 20.0f, ctx->top + 90.0f,
                                           ctx->left + 620.0f, ctx->top + 143.0f, nullptr);
    if ((st->lastToggleState & CRIMSON_CONTROL_STATE_EXIT_DOWN) != 0u) {
        st->focusMovedDown = api.focus_control("cpc_mod", "tab_std", "TestSlider") != 0;
    }
    CrimsonKeyguideDrawOptions iconOpts{};
    iconOpts.struct_size = sizeof(iconOpts);
    iconOpts.keyboard_vk = 'F';
    iconOpts.gamepad_button = 0x1000u;
    st->lastKeyguideIconState = api.draw_keyguide(ctx->left + 20.0f, ctx->top + 160.0f,
                                                  ctx->left + 120.0f, ctx->top + 200.0f, &iconOpts);
    CrimsonKeyguideDrawOptions btnOpts{};
    btnOpts.struct_size = sizeof(btnOpts);
    btnOpts.label = "Confirm";
    btnOpts.keyboard_vk = 'F';
    btnOpts.gamepad_button = 0x1000u;
    btnOpts.flags = CRIMSON_KEYGUIDE_DRAW_FOCUSED;
    st->lastKeyguideButtonState = api.draw_keyguide(ctx->left + 140.0f, ctx->top + 160.0f,
                                                    ctx->left + 360.0f, ctx->top + 200.0f, &btnOpts);

    st->lastPanelSheetOk = api.draw_panel_sheet(ctx->left + 20.0f, ctx->top + 210.0f,
                                                ctx->left + 620.0f, ctx->top + 420.0f, 0.95f);

    const char* tabTitles[] = {"Alpha", "Beta"};
    CrimsonTabBarDrawOptions tbOpts{};
    tbOpts.struct_size = sizeof(tbOpts);
    tbOpts.titles = tabTitles;
    tbOpts.tab_count = 2;
    tbOpts.active_index = st->tabBarIndex;
    st->lastTabBarState = api.draw_tab_bar(ctx->left + 30.0f, ctx->top + 220.0f,
                                           ctx->left + 400.0f, ctx->top + 265.0f, &tbOpts, &st->tabBarIndex);

    CrimsonSectionHeaderDrawOptions secOpts{};
    secOpts.struct_size = sizeof(secOpts);
    secOpts.title = "Embedded Section";
    secOpts.flags = CRIMSON_SECTION_HEADER_COLLAPSIBLE | CRIMSON_SECTION_HEADER_EXPANDED | CRIMSON_SECTION_HEADER_FOCUSED;
    st->lastSectionState = api.draw_section_header(ctx->left + 30.0f, ctx->top + 275.0f,
                                                   ctx->left + 580.0f, ctx->top + 320.0f, &secOpts);

    CrimsonScrollbarDrawOptions sbOpts{};
    sbOpts.struct_size = sizeof(sbOpts);
    sbOpts.offset = st->scrollOffset;
    sbOpts.content_height = 600.0f;
    sbOpts.viewport_height = 200.0f;
    st->lastScrollbarState = api.draw_scrollbar(ctx->left + 590.0f, ctx->top + 220.0f,
                                                ctx->left + 610.0f, ctx->top + 410.0f, &sbOpts, &st->scrollOffset);
    if (scrollBegun) api.end_scroll_area();
}

void OnTabPageEnter(const char*, void* ud) { ++static_cast<TestModState*>(ud)->tabPageEnter; }
void OnTabPageExit(const char*, void* ud) { ++static_cast<TestModState*>(ud)->tabPageExit; }
void OnTabPageRender(const char*, const CrimsonCustomRenderContext*, void* ud) {
    ++static_cast<TestModState*>(ud)->tabPageRender;
}

} // namespace

int TestCustomPagesAndControls() {
    const auto& api = TestApi();
    CPC_EXPECT(CRIMSON_API_HAS(api, set_tab_custom_page));
    CPC_EXPECT(CRIMSON_API_HAS(api, set_mod_custom_page));
    CPC_EXPECT(CRIMSON_API_HAS(api, draw_control));
    CPC_EXPECT(CRIMSON_API_HAS(api, focus_control));
    CPC_EXPECT(CRIMSON_API_HAS(api, get_theme_palette));
    CPC_EXPECT(CRIMSON_API_HAS(api, draw_keyguide));
    CPC_EXPECT(CRIMSON_API_HAS(api, draw_scrollbar));
    CPC_EXPECT(CRIMSON_API_HAS(api, draw_tab_bar));
    CPC_EXPECT(CRIMSON_API_HAS(api, draw_section_header));
    CPC_EXPECT(CRIMSON_API_HAS(api, draw_panel_sheet));
    CPC_EXPECT(CRIMSON_API_HAS(api, get_font_size_info));

    // 验证 _uiMinFontSize 解析、最小字号配置与 get_font_size_info 公开接口
    // Verify _uiMinFontSize parsing, minimum font size config, and the public get_font_size_info API
    CPC_EXPECT(cmm::I18nManager::ParseGameUiMinFontSizeFromOptionXml("<OptionInt Name=\"_uiMinFontSize\" _value=\"21\"/>") == 21);
    CPC_EXPECT(cmm::I18nManager::ParseGameUiMinFontSizeFromOptionXml("<OptionInt _value=\"24\" Name=\"_uiMinFontSize\"/>") == 24);
    CPC_EXPECT(cmm::I18nManager::ParseGameUiMinFontSizeFromOptionXml("<OptionInt Name=\"_uiMinFontSize\" _value=\"10\"/>") == 15);
    CPC_EXPECT(cmm::I18nManager::ParseGameUiMinFontSizeFromOptionXml("<OptionInt Name=\"_other\" _value=\"20\"/>") == 15);

    auto& cfgStore = cmm::HostConfigStore::Instance();
    cfgStore.UpdateFollowGameFontSize(true);
    cfgStore.UpdateGameUiMinFontSize(21);
    CrimsonFontSizeInfo fontSizeInfo{};
    CPC_EXPECT(api.get_font_size_info(&fontSizeInfo) == 0);
    fontSizeInfo.struct_size = sizeof(fontSizeInfo);
    CPC_EXPECT(api.get_font_size_info(&fontSizeInfo) != 0);
    CPC_EXPECT(fontSizeInfo.follow_game_font_size != 0);
    CPC_EXPECT(fontSizeInfo.game_min_font_size == 21);
    CPC_EXPECT(fontSizeInfo.min_font_size == 21);

    cfgStore.UpdateFollowGameFontSize(false);
    cfgStore.UpdateMinFontSize(19);
    CPC_EXPECT(api.get_font_size_info(&fontSizeInfo) != 0);
    CPC_EXPECT(fontSizeInfo.follow_game_font_size == 0);
    CPC_EXPECT(fontSizeInfo.min_font_size == 19);
    cfgStore.UpdateMinFontSize(15);
    cfgStore.UpdateFollowGameFontSize(true);
    cfgStore.UpdateGameUiMinFontSize(15);

    cmm::ModRegistry::Instance().Clear();
    TestModState state{};

    CrimsonModRegistration reg{};
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.struct_size = sizeof(reg);
    reg.mod_id = "cpc_mod";
    reg.fallback_name = "CustomPageTest";
    reg.mod_version = "1.0.0";
    reg.mod_author = "Test";
    reg.user_data = &state;
    reg.get_mod_info = &GetInfo;
    reg.get_tabs = &GetTabs;
    reg.get_tab_content = &GetTabContent;
    reg.on_setting_changed = &OnSettingChanged;
    CPC_EXPECT(api.register_mod(&reg) != 0);

    // 预加载页签以便 draw_control 可直接查询注册条目
    // Preload tabs so draw_control can query registered items
    cmm::ModRegistry::Instance().EnsureModTabsLoaded(0, "eng");

    // 验证主题调色板导出
    // Verify theme palette export
    CrimsonThemePalette pal{};
    pal.struct_size = sizeof(pal);
    CPC_EXPECT(api.get_theme_palette(&pal) != 0);
    CPC_EXPECT(pal.white.a == 255);
    CPC_EXPECT(pal.gold.r > 200);

    // 1. 绑定 Mod 入口第三层完全自绘页
    // 1. Bind mod-entry third-level custom page
    CrimsonCustomPageOptions modOpts{};
    modOpts.struct_size = sizeof(modOpts);
    modOpts.flags = CRIMSON_PAGE_DEFAULT;
    modOpts.user_data = &state;
    modOpts.callbacks.on_enter = &OnModPageEnter;
    modOpts.callbacks.on_render = &OnModPageRender;
    modOpts.callbacks.on_exit = &OnModPageExit;
    CPC_EXPECT(api.set_mod_custom_page("cpc_mod", "mod_home", &modOpts) != 0);

    cmm::ui::UiController controller;
    cmm::test::GfxRecord record;
    record.Attach(1920u, 1080u);
    CPC_EXPECT(controller.Initialize(&record.surface, nullptr));
    controller.NotifyOpened();

    // 渲染首帧（模组列表），然后模拟打开该 Mod
    // Render first frame (mod list), then simulate opening the mod
    record.Begin();
    CPC_EXPECT(controller.RenderFrame(&record.surface, cmm::ui::ComputeViewportMetrics(1920.0f, 1080.0f), "eng"));
    CPC_EXPECT(!controller.IsInDetail());
    const auto binding = cmm::ModRegistry::Instance().GetModCustomPage("cpc_mod");
    CPC_EXPECT(binding.has_value());
    CPC_EXPECT(cmm::ModRegistry::Instance().OpenCustomPageFromBinding("cpc_mod", *binding, false));
    record.Begin();
    CPC_EXPECT(controller.RenderFrame(&record.surface, cmm::ui::ComputeViewportMetrics(1920.0f, 1080.0f), "eng"));
    CPC_EXPECT(state.modPageEnter == 1);
    CPC_EXPECT(state.modPageRender == 1);
    CPC_EXPECT(!controller.IsInDetail());

    // 测试 focus_control + draw_control 返回 FOCUSED，且关闭第三层后直接回模组列表
    // Verify focus_control + draw_control reports FOCUSED, and closing returns directly to mod list
    {
        // 在无渲染上下文外调用 focus_control 验证共享焦点设置
        // Set shared focus via FocusEmbeddedControl and verify on next render
        CPC_EXPECT(controller.FocusEmbeddedControl("cpc_mod", "tab_std", "TestToggle"));
        record.Begin();
        CPC_EXPECT(controller.RenderFrame(&record.surface, cmm::ui::ComputeViewportMetrics(1920.0f, 1080.0f), "eng"));
        CPC_EXPECT((state.lastToggleState & CRIMSON_CONTROL_STATE_FOCUSED) != 0u);
        CPC_EXPECT((state.lastKeyguideButtonState & CRIMSON_CONTROL_STATE_FOCUSED) != 0u);
        CPC_EXPECT(state.lastPanelSheetOk == 1);
        CPC_EXPECT(CRIMSON_API_HAS(api, forward_preview_click));
        CPC_EXPECT(!api.forward_preview_click("cpc_mod", .5f, .5f));
        // 嵌入项可从常规列表隐藏，保留相同的稳定键校验。
        // An embedded item may be hidden from the ordinary list without losing stable key checks.
        cmm::RegisteredItem hiddenItem;
        size_t mi=0, ti=0, si=0, ii=0;
        auto& registry = cmm::ModRegistry::Instance();
        CPC_EXPECT(registry.FindRegisteredItem("cpc_mod", "tab_std", "TestToggle", hiddenItem, &mi,&ti,&si,&ii));
        auto hiddenToggle = crimson::Toggle("TestToggle", "Test Toggle", false);
        hiddenToggle.hidden = 1;
        CPC_EXPECT(registry.UpdateItem("cpc_mod", "tab_std", "TestToggle", hiddenToggle));
        CPC_EXPECT(!registry.InteractWithItem(mi,ti,si,ii,1,nullptr,"cpc_mod","tab_std","TestToggle"));
        CPC_EXPECT(registry.InteractWithItem(mi,ti,si,ii,1,nullptr,"cpc_mod","tab_std","TestToggle",true));
        CPC_EXPECT(state.toggleValue);
        hiddenToggle.hidden = 0;
        CPC_EXPECT(registry.UpdateItem("cpc_mod", "tab_std", "TestToggle", hiddenToggle));
        CPC_EXPECT((state.lastSectionState & CRIMSON_CONTROL_STATE_FOCUSED) != 0u);
    }

    bool closed = false;
    std::thread closer([&] { closed = cmm::ModRegistry::Instance().CloseCustomPage("cpc_mod"); });
    closer.join();
    CPC_EXPECT(closed && state.modPageExit == 0);
    cmm::ModRegistry::Instance().FlushCustomPageExits();
    cmm::ModRegistry::Instance().FlushCustomPageExits();
    CPC_EXPECT(state.modPageExit == 1);
    CPC_EXPECT(!controller.IsInDetail());

    // 2. 绑定页签自绘页（第二层 Tabbar 中）
    // 2. Bind tab-level custom page (inside second-level tabbar)
    CrimsonCustomPageOptions tabOpts{};
    tabOpts.struct_size = sizeof(tabOpts);
    tabOpts.flags = CRIMSON_PAGE_DEFAULT;
    tabOpts.user_data = &state;
    tabOpts.callbacks.on_enter = &OnTabPageEnter;
    tabOpts.callbacks.on_render = &OnTabPageRender;
    tabOpts.callbacks.on_exit = &OnTabPageExit;
    CPC_EXPECT(api.set_tab_custom_page("cpc_mod", "tab_custom", &tabOpts) != 0);

    // 清除 Mod 入口自绘页，进入普通第二层并切到 tab_custom
    // Clear mod-entry custom page, enter normal detail view, and switch to tab_custom
    CPC_EXPECT(api.set_mod_custom_page("cpc_mod", nullptr, nullptr) != 0);
    controller.ReturnToModListDirect();
    record.Begin();
    CPC_EXPECT(controller.RenderFrame(&record.surface, cmm::ui::ComputeViewportMetrics(1920.0f, 1080.0f), "eng"));
    // 直接切换到 tab_custom（index 1）
    // Switch directly to tab_custom (index 1)
    controller.TestModel().inDetail = true;
    controller.TestModel().activeModId = "cpc_mod";
    controller.TestModel().activeModIndex = 0;
    controller.TestModel().activeTabIndex = 1;
    record.Begin();
    CPC_EXPECT(controller.RenderFrame(&record.surface, cmm::ui::ComputeViewportMetrics(1920.0f, 1080.0f), "eng"));
    CPC_EXPECT(state.tabPageEnter == 1);
    CPC_EXPECT(state.tabPageRender == 1);

    // 切回 tab_std（index 0），应触发 tab_custom 的 on_exit
    // Switch back to tab_std (index 0), which must trigger tab_custom's on_exit
    controller.TestModel().activeTabIndex = 0;
    record.Begin();
    CPC_EXPECT(controller.RenderFrame(&record.surface, cmm::ui::ComputeViewportMetrics(1920.0f, 1080.0f), "eng"));
    CPC_EXPECT(state.tabPageExit == 1);

    // 3. 验证 FindRegisteredItem 返回稳定索引，以及 CRIMSON_PAGE_NO_TABBAR / CRIMSON_PAGE_FULLSCREEN 渲染
    // 3. Verify FindRegisteredItem outputs stable indices and CRIMSON_PAGE_NO_TABBAR / CRIMSON_PAGE_FULLSCREEN render cleanly
    {
        cmm::RegisteredItem found{};
        std::size_t mi = 99, ti = 99, si = 99, ii = 99;
        CPC_EXPECT(cmm::ModRegistry::Instance().FindRegisteredItem("cpc_mod", "tab_std", "TestToggle", found, &mi, &ti, &si, &ii));
        CPC_EXPECT(mi == 0 && ti == 0 && si == 0 && ii == 0);
        CPC_EXPECT(cmm::ModRegistry::Instance().InteractWithItem(mi, ti, si, ii, 0, nullptr, "cpc_mod", "tab_std", "TestToggle"));

        for (uint32_t layoutFlag : {static_cast<uint32_t>(CRIMSON_PAGE_NO_TABBAR), static_cast<uint32_t>(CRIMSON_PAGE_FULLSCREEN)}) {
            CrimsonCustomPageOptions layoutOpts{};
            layoutOpts.struct_size = sizeof(layoutOpts);
            layoutOpts.flags = layoutFlag;
            layoutOpts.user_data = &state;
            layoutOpts.callbacks.on_render = &OnModPageRender;
            CPC_EXPECT(api.set_mod_custom_page("cpc_mod", "custom_layout", &layoutOpts) != 0);
            const auto layoutBinding = cmm::ModRegistry::Instance().GetModCustomPage("cpc_mod");
            CPC_EXPECT(layoutBinding.has_value());
            CPC_EXPECT(cmm::ModRegistry::Instance().OpenCustomPageFromBinding("cpc_mod", *layoutBinding, false));
            record.Begin();
            CPC_EXPECT(controller.RenderFrame(&record.surface, cmm::ui::ComputeViewportMetrics(1920.0f, 1080.0f), "eng"));
            CPC_EXPECT(cmm::ModRegistry::Instance().CloseCustomPage("cpc_mod"));
        }
    }

    controller.Release();
    api.unregister_mod("cpc_mod");
    cmm::ModRegistry::Instance().Clear();
    return 0;
}
