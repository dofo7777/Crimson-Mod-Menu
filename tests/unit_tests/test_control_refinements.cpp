#include "test_surface.h"
#include "test_api_access.h"
#include "overlay/ui/cmm_ui_controller.h"
#include "overlay/ui/cmm_ui_widgets.h"
#include "overlay/cmm_overlay_assets.h"
#include "overlay/cmm_system_fonts.h"
#include "bridge/cmm_i18n.h"

#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace cmm::ui {
struct ControlRefinementTestAccess {
    static void Font(UiController& c, const DisplayRow& row) { c.OpenFileBrowserForRow(row); }
    static void Search(UiController& c, const ViewportMetrics& vp) { c.ProcessInputs(vp, {OverlayAction::Search}, {}, "eng"); }
    static void Filter(UiController& c) {
        c.CommitFileBrowserDirectory();
        const auto deadline = GetTickCount64() + 10000;
        while ((c.m_model.fileBrowser.ioRequest || c.m_model.fileBrowser.ioTask) && GetTickCount64() < deadline) {
            c.PollFileBrowserIO();
            Sleep(1);
        }
    }
    static void Input(UiController& c, const ViewportMetrics& vp, const std::vector<OverlayAction>& actions = {}, const MouseState& mouse = {}) {
        if (c.m_model.isEditingText) c.ProcessTextEditInput(vp, actions, mouse);
        else c.ProcessInputs(vp, actions, mouse, "eng");
    }
    static void Layout(UiController& c, const ViewportMetrics& vp) { c.ComputeLayout(vp, InputDevice::KeyboardMouse, "eng"); }
    static void Theme(UiController& c, cmm::gfx::Surface* dc) { c.m_theme.EnsureResources(dc, GetModuleHandleW(nullptr), "eng"); }
    static bool RightClick(UiController& c, const ViewportMetrics& vp, float x = 10, float y = 10) {
        MouseState mouse;
        mouse.valid = mouse.rightClicked = true;
        mouse.x = x; mouse.y = y;
        std::vector<OverlayAction> actions;
        c.ProcessHoldInputs(actions, mouse, 1000);
        return c.ProcessInputs(vp, actions, mouse, "eng");
    }
};
}

// 验证右键不再导航、三类滑块的统一布局、双游标不随活动端变暗及中英文提示。
// Verify that right clicks never navigate, all three slider kinds align, thumbs retain opacity when the active end changes, and labels are localized.
int TestControlRefinements() {
    using namespace cmm;
    using namespace cmm::ui;
    using Microsoft::WRL::ComPtr;
#define CONTROL_CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "Control refinement check failed at %d: %s\n", __LINE__, #condition); return 1; } } while (false)
    auto& input = OverlayInput::Instance();
    input.Reset();
    input.SetTextEditing(false, false);
    input.CancelKeybindCapture();
    CONTROL_CHECK(I18nManager::Instance().GetTextForLanguage("zho-cn", "cmm_key_switch_thumb") == "最小 & 最大");
    CONTROL_CHECK(I18nManager::Instance().GetTextForLanguage("eng", "cmm_key_switch_thumb") == "Min & Max");
    CONTROL_CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
    struct ComScope { ~ComScope() { CoUninitialize(); } } comScope;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> bitmap;
    cmm::test::TestSurface target;
    CONTROL_CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))));
    CONTROL_CHECK(SUCCEEDED(wic->CreateBitmap(1200, 400, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)));
    CONTROL_CHECK(target.Bind(bitmap.Get()));
    UiController controller;
    CONTROL_CHECK(controller.Initialize(&target, GetModuleHandleW(nullptr)));
    ControlRefinementTestAccess::Theme(controller, &target);
    auto& model = controller.TestModel();
    const auto vp = ComputeViewportMetrics(1920, 1080);
    InitializeSystemFonts();
    const auto fontCatalog = GetSystemFontCatalog();
    CONTROL_CHECK(fontCatalog);
    const auto fontStart = GetTickCount64();
    while (fontCatalog->Status() == BackgroundStatus::Pending && GetTickCount64() - fontStart < 5000) Sleep(1);
    CONTROL_CHECK(fontCatalog->Get() && !fontCatalog->Get()->empty());
    DisplayRow fontRow{};
    fontRow.kind = RowKind::FilePath;
    fontRow.item.control_type = CRIMSON_CONTROL_FONT;
    fontRow.item.current_value.str_val = "Auto";
    fontRow.item.options = {"Game"};
    CONTROL_CHECK(!fontRow.HasLeadingIconSlot() && !fontRow.HasLeadingIcon());
    ControlRefinementTestAccess::Font(controller, fontRow);
    ControlRefinementTestAccess::Layout(controller, vp);
    CONTROL_CHECK(model.fileBrowser.fontPicker && model.fileBrowser.allowGameFont && model.fileBrowser.drives.empty());
    CONTROL_CHECK(model.fileBrowser.entries.size() >= 2 && model.fileBrowser.entries[0].full_path_utf8 == "Auto" && model.fileBrowser.entries[1].full_path_utf8 == "Game");
    CONTROL_CHECK(model.fileBrowser.fileNameBounds.right == model.fileBrowser.fileNameBounds.left);
    const auto fullFontCount = model.fileBrowser.entries.size();
    ControlRefinementTestAccess::Search(controller, vp);
    CONTROL_CHECK(model.fileBrowser.editingPath && model.isEditingText);
    model.Editor().text = "Segoe";
    ControlRefinementTestAccess::Filter(controller);
    CONTROL_CHECK(!model.isEditingText && !model.fileBrowser.entries.empty());
    for (const auto& entry : model.fileBrowser.entries) CONTROL_CHECK(entry.name_utf8.find("Segoe") != std::string::npos);
    // 输入中与筛选后都验证删除事件、手柄 Y 和可点击清空，确保完整列表恢复且编辑焦点不变。
    // Check deletion events, gamepad Y and clickable clearing during editing and after filtering; restore all fonts without changing edit focus.
    for (const bool editing : {false, true}) {
        for (int route = 0; route < 3; ++route) {
            ControlRefinementTestAccess::Search(controller, vp);
            model.Editor().text = "Segoe";
            ControlRefinementTestAccess::Filter(controller);
            CONTROL_CHECK(model.fileBrowser.entries.size() < fullFontCount);
            if (editing) {
                ControlRefinementTestAccess::Search(controller, vp);
                model.Editor().caret = model.Editor().anchor = 2;
            }
            ControlRefinementTestAccess::Layout(controller, vp);
            if (route == 0) {
                // WM_CLEAR 共用 Del 的编辑事件，避免测试受到操作者物理修饰键的影响。
                // WM_CLEAR shares Del's editing event while avoiding interference from the operator's physical modifier keys.
                input.HandleWin32Message(nullptr, editing ? WM_CLEAR : WM_KEYDOWN, editing ? 0 : VK_DELETE, 0);
                const auto actions = input.ConsumePendingActions();
                if (!editing) CONTROL_CHECK(std::find(actions.begin(), actions.end(), OverlayAction::ClearSearch) != actions.end());
                ControlRefinementTestAccess::Input(controller, vp, actions);
            } else if (route == 1) {
                ControlRefinementTestAccess::Input(controller, vp, {OverlayAction::ResetDefault});
            } else {
                const auto clear = std::find_if(model.keyguides.begin(), model.keyguides.end(),
                    [](const auto& guide) { return guide.action == OverlayAction::ClearSearch; });
                CONTROL_CHECK(clear != model.keyguides.end());
                MouseState mouse{};
                mouse.valid = mouse.leftClicked = true;
                mouse.x = (clear->bounds.left + clear->bounds.right) * .5f;
                mouse.y = (clear->bounds.top + clear->bounds.bottom) * .5f;
                ControlRefinementTestAccess::Input(controller, vp, {}, mouse);
            }
            CONTROL_CHECK(model.fileBrowser.active && model.isEditingText == editing && model.fileBrowser.editingPath == editing);
            CONTROL_CHECK(model.fileBrowser.fontSearch.empty() && model.fileBrowser.currentDir.empty());
            CONTROL_CHECK(model.fileBrowser.entries.size() == fullFontCount);
            CONTROL_CHECK(model.fileBrowser.entries[0].full_path_utf8 == "Auto" && model.fileBrowser.entries[1].full_path_utf8 == "Game");
            if (editing) {
                CONTROL_CHECK(model.Editor().text.empty() && model.Editor().caret == 0 && model.Editor().anchor == 0);
                ControlRefinementTestAccess::Filter(controller);
            }
        }
    }
    fontRow.item.options.clear();
    ControlRefinementTestAccess::Font(controller, fontRow);
    for (const auto& entry : model.fileBrowser.entries) CONTROL_CHECK(entry.full_path_utf8 != "Game");
    {
        // 扫描上限计入被过滤的文件，截断时显示提示；未截断的小目录不显示提示。
        // The scan cap counts filtered files and truncation shows a notice; a small untruncated folder shows none.
        const auto root = std::filesystem::temp_directory_path() / ("cmm_file_cap_" + std::to_string(GetCurrentProcessId()));
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        CONTROL_CHECK(std::filesystem::create_directories(root / "large") && std::filesystem::create_directories(root / "small"));
        const auto touch = [](const std::filesystem::path& path) {
            const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) return false;
            CloseHandle(file);
            return true;
        };
        for (const char* name : {"a.json", "b.json"}) CONTROL_CHECK(touch(root / "large" / name));
        for (int i = 0; i < 4200; ++i) CONTROL_CHECK(touch(root / "large" / ("x_" + std::to_string(10000 + i) + ".txt")));
        CONTROL_CHECK(touch(root / "small" / "c.json") && touch(root / "small" / "d.txt"));
        const auto browse = [&](const std::filesystem::path& dir, const char* filter) {
            auto& fb = model.fileBrowser;
            fb.fontPicker = false;
            fb.mode = CRIMSON_FILE_OPEN;
            fb.filter_utf8 = filter;
            fb.currentDir = WideToUtf8(dir.c_str());
            model.Editor().text = fb.currentDir;
            ControlRefinementTestAccess::Filter(controller);
        };
        const auto notice = I18nManager::Instance().GetText("cmm_file_truncated");
        CONTROL_CHECK(!notice.empty());
        browse(root / "large", "*.json");
        CONTROL_CHECK(model.fileBrowser.error_utf8 == notice);
        CONTROL_CHECK(model.fileBrowser.entries.size() == 2 && model.fileBrowser.entries[0].name_utf8 == "a.json");
        browse(root / "large", "");
        CONTROL_CHECK(model.fileBrowser.error_utf8 == notice && model.fileBrowser.entries.size() == 512);
        browse(root / "small", "*.json");
        CONTROL_CHECK(model.fileBrowser.error_utf8.empty() && model.fileBrowser.entries.size() == 1);
        std::filesystem::remove_all(root, ec);

        // 布局缓存在超过旧容量的不同文字下仍全部命中，宽度不同则视为不同条目。
        // The layout cache still hits for more distinct strings than the old capacity; a different width is a separate entry.
        const auto& theme = controller.GetTheme();
        auto* format = theme.FormatTable();
        CONTROL_CHECK(format);
        const auto acquire = [&](int i, float width) {
            auto* layout = theme.AcquireTextLayout(L"Cell " + std::to_wstring(i), format, width, 64.0f);
            if (layout) layout->Release();
            return layout != nullptr;
        };
        for (int i = 0; i < 600; ++i) CONTROL_CHECK(acquire(i, 300.0f));
        const auto before = theme.cacheCounters;
        for (int i = 0; i < 600; ++i) CONTROL_CHECK(acquire(i, 300.0f));
        CONTROL_CHECK(theme.cacheCounters.layoutHits - before.layoutHits == 600 && theme.cacheCounters.layoutMisses == before.layoutMisses);
        CONTROL_CHECK(acquire(0, 301.0f) && theme.cacheCounters.layoutMisses == before.layoutMisses + 1);
    }
    model.fileBrowser.active = false;
    for (const auto kind : {RowKind::Slider, RowKind::RangeSlider, RowKind::ColorChannel}) {
        DisplayRow row;
        row.kind = kind;
        row.row_height = Layout::kRowHeight;
        row.item.min_value = 0; row.item.max_value = 100;
        row.item.current_value.str_val = "25,75";
        row.item.control_type = kind == RowKind::RangeSlider ? CRIMSON_CONTROL_RANGE_SLIDER : CRIMSON_CONTROL_SLIDER;
        model.rows.push_back(row);
    }
    ControlRefinementTestAccess::Layout(controller, vp);
    for (const auto& row : model.rows) {
        CONTROL_CHECK(row.sliderTrackBounds.left == model.rows[0].sliderTrackBounds.left);
        CONTROL_CHECK(row.sliderTrackBounds.right == model.rows[0].sliderTrackBounds.right);
        CONTROL_CHECK(row.sliderTrackBounds.top - row.bounds.top == model.rows[0].sliderTrackBounds.top - model.rows[0].bounds.top);
    }
    CONTROL_CHECK(ControlRefinementTestAccess::RightClick(controller, vp) && !model.inDetail);
    model.inDetail = true;
    CONTROL_CHECK(ControlRefinementTestAccess::RightClick(controller, vp) && model.inDetail);
    model.fileBrowser.active = true;
    model.fileBrowser.fontPicker = false;
    model.fileBrowser.currentDir = "C:\\";
    model.fileBrowser.drives = {"C:", "D:"};
    ControlRefinementTestAccess::Layout(controller, vp);
    CONTROL_CHECK(model.fileBrowser.pathBounds.left > model.fileBrowser.upBtnBounds.right);
    const auto parent = std::find_if(model.keyguides.begin(), model.keyguides.end(),
        [](const auto& guide) { return guide.action == OverlayAction::NavLeft; });
    CONTROL_CHECK(parent != model.keyguides.end());
    CONTROL_CHECK(std::none_of(model.keyguides.begin(), model.keyguides.end(), [](const auto& guide) {
        return guide.action == OverlayAction::SaveSettings || guide.action == OverlayAction::BackOrClose;
    }));
    CONTROL_CHECK(ControlRefinementTestAccess::RightClick(controller, vp) && model.fileBrowser.active);
    model.fileBrowser.driveMenuOpen = true;
    CONTROL_CHECK(ControlRefinementTestAccess::RightClick(controller, vp) && model.fileBrowser.driveMenuOpen);
    model.fileBrowser.active = false;
    model.savePrompt.active = true;
    model.fileBrowser.driveMenuOpen = false;
    ControlRefinementTestAccess::Layout(controller, vp);
    CONTROL_CHECK(ControlRefinementTestAccess::RightClick(controller, vp) && model.savePrompt.active);
    model.savePrompt.active = false;
    model.confirmModal.active = true;
    ControlRefinementTestAccess::Layout(controller, vp);
    CONTROL_CHECK(ControlRefinementTestAccess::RightClick(controller, vp) && model.confirmModal.active);
    model.confirmModal.active = false;
    model.capturingRowIndex = 0;
    ControlRefinementTestAccess::Layout(controller, vp);
    CONTROL_CHECK(ControlRefinementTestAccess::RightClick(controller, vp) && model.capturingRowIndex == 0);
    for (const auto& guide : model.keyguides) {
        if (guide.action != OverlayAction::BackOrClose) continue;
        CONTROL_CHECK(ControlRefinementTestAccess::RightClick(controller, vp,
            (guide.bounds.left + guide.bounds.right) * .5f, (guide.bounds.top + guide.bounds.bottom) * .5f));
        CONTROL_CHECK(model.capturingRowIndex == 0);
    }
    model.capturingRowIndex = SIZE_MAX;
    model.selectedRowIndex = 1;
    ControlRefinementTestAccess::Layout(controller, vp);
    RenderContext ctx;
    ctx.dc = &target; ctx.theme = &controller.GetTheme(); ctx.model = &model; ctx.viewport = vp;
    std::vector<BYTE> low(1200 * 400 * 4), high(low.size());
    const auto draw = [&](unsigned thumb, auto& pixels) {
        model.activeRangeThumb = static_cast<std::uint8_t>(thumb);
        target.BeginDraw(); target.Clear(cmm::gfx::MakeColor(0, 0, 0, 0));
        Widgets::RenderSettingList(ctx);
        return SUCCEEDED(target.EndDraw()) && SUCCEEDED(bitmap->CopyPixels(nullptr, 1200 * 4, static_cast<UINT>(pixels.size()), pixels.data()));
    };
    CONTROL_CHECK(draw(0, low) && draw(1, high));
    const auto& row = model.rows[1];
    const int trackTop = static_cast<int>(std::floor(row.bounds.top + (row.row_height - Layout::kGaugeHeight) * .5f));
    for (int y = trackTop - 7; y < trackTop + 12; ++y)
        for (int x = static_cast<int>(row.sliderTrackBounds.left) - 6; x <= static_cast<int>(row.sliderTrackBounds.right) + 6; ++x)
            for (int channel = 0; channel < 4; ++channel)
                CONTROL_CHECK(low[(y * 1200 + x) * 4 + channel] == high[(y * 1200 + x) * 4 + channel]);
    CONTROL_CHECK(low != high);

    // 通过公开接口验证空位显式开启、图标移除和内容刷新，再用真实排版及绘制比较文字区域。
    auto& registry = ModRegistry::Instance();
    registry.Clear();
    CrimsonModRegistration registration{};
    registration.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    registration.struct_size = sizeof(registration);
    registration.mod_id = "test_icon_slot";
    registration.fallback_name = "Icon slot";
    registration.get_tabs = [](const char*, CrimsonModTabList* out, void*) -> int {
        static CrimsonModTabDescriptor tab{"locations", "Locations"};
        *out = {&tab, 1};
        return 1;
    };
    registration.get_tab_content = [](const char*, const char*, CrimsonModTabContent* out, void*) -> int {
        static CrimsonModSettingItem item{};
        item.key = "place";
        item.title = "Abandoned Wind Whisper Cabin";
        item.description = "Surface";
        item.control_type = CRIMSON_CONTROL_BUTTON;
        static CrimsonModSection section{"places", "", &item, 1};
        *out = {&section, 1};
        return 1;
    };
    CONTROL_CHECK(registry.RegisterMod(&registration));
    struct RegistryScope { ModRegistry& registry; ~RegistryScope() { registry.UnregisterMod("test_icon_slot"); } } registryScope{registry};
    const uint32_t base = CRIMSON_PRESENTATION_ACTION_ROW | CRIMSON_PRESENTATION_DESCRIPTION_BELOW;
    const uint32_t reserved = base | CRIMSON_PRESENTATION_RESERVE_ICON_SPACE;
    CONTROL_CHECK(TestApi().set_item_presentation("test_icon_slot", "locations", "place", reserved));
    CONTROL_CHECK(!TestApi().set_item_presentation("test_icon_slot", "locations", "place", 8u));
    registry.EnsureModTabsLoaded(0, "eng");
    registry.EnsureTabContentLoaded(0, 0, "eng");
    const auto publishedItem = [&] { return registry.GetModsSnapshot()[0].tabs[0].sections[0].items[0]; };
    CONTROL_CHECK(publishedItem().presentation == reserved && !publishedItem().icon);
    const uint8_t iconPixels[]{220, 100, 40, 255};
    const CrimsonItemIcon icon{sizeof(CrimsonItemIcon), 1, 1, 4, iconPixels, sizeof(iconPixels)};
    CONTROL_CHECK(TestApi().set_item_icon("test_icon_slot", "locations", "place", &icon));
    const auto withIcon = publishedItem();
    CONTROL_CHECK(withIcon.icon);
    CONTROL_CHECK(TestApi().set_item_icon("test_icon_slot", "locations", "place", nullptr));
    CONTROL_CHECK(registry.RefreshTab("test_icon_slot", "locations"));
    registry.EnsureTabContentLoaded(0, 0, "eng");
    CONTROL_CHECK(publishedItem().presentation == reserved && !publishedItem().icon);

    model.rows.clear();
    model.selectedRowIndex = 0;
    model.scrollOffset = model.targetScrollOffset = 0;
    DisplayRow iconRow;
    iconRow.kind = RowKind::Button;
    iconRow.item = withIcon;
    // 长标题与长说明同时覆盖整行按钮和右侧带控件的普通行。
    iconRow.title_utf8 = std::string(120, 'W');
    iconRow.desc_utf8 = "Surface | " + std::string(180, 'M');
    for (const bool actionRow : {true, false}) {
        iconRow.item.presentation = CRIMSON_PRESENTATION_DESCRIPTION_BELOW |
            (actionRow ? CRIMSON_PRESENTATION_ACTION_ROW : 0u);
        model.rows = {iconRow};
        ControlRefinementTestAccess::Layout(controller, vp);
        const float iconHeight = model.rows[0].row_height;
        const float titleHeight = model.rows[0].presentation_title_height;
        CONTROL_CHECK(titleHeight > controller.GetTheme().FormatTable()->GetFontSize() * 2);
        CONTROL_CHECK(draw(0, low));
        model.rows[0].item.icon.reset();
        model.rows[0].item.presentation |= CRIMSON_PRESENTATION_RESERVE_ICON_SPACE;
        model.rows[0].height_computed = false;
        ControlRefinementTestAccess::Layout(controller, vp);
        const auto& blank = model.rows[0];
        CONTROL_CHECK(blank.HasLeadingIconSlot() && !blank.HasLeadingIcon());
        CONTROL_CHECK(blank.row_height == iconHeight && blank.presentation_title_height == titleHeight);
        CONTROL_CHECK(draw(0, high) && low != high);
        for (int y = static_cast<int>(blank.bounds.top); y < std::min(400, static_cast<int>(blank.bounds.bottom)); ++y)
            for (int x = static_cast<int>(blank.bounds.left + blank.TitleTextInset()); x < static_cast<int>(blank.bounds.right); ++x)
                for (int channel = 0; channel < 4; ++channel)
                    CONTROL_CHECK(low[(y * 1200 + x) * 4 + channel] == high[(y * 1200 + x) * 4 + channel]);
        model.rows[0].item.presentation &= ~CRIMSON_PRESENTATION_RESERVE_ICON_SPACE;
        model.rows[0].height_computed = false;
        ControlRefinementTestAccess::Layout(controller, vp);
        CONTROL_CHECK(!model.rows[0].HasLeadingIconSlot());
        CONTROL_CHECK(model.rows[0].TitleTextInset() == RowIconLayout::kInset);
        CONTROL_CHECK(draw(0, low) && low != high);
    }
    CONTROL_CHECK(TestApi().set_item_presentation("test_icon_slot", "locations", "place", base));
    CONTROL_CHECK(publishedItem().presentation == base);
    std::printf("[PASS] ExplicitIconSlotLayoutAndRendering\n");

    // 按钮设置项底框与悬停/聚焦态验证（鼠标悬停及键盘/手柄选中均可激活，并支持离屏预览导出）。
    // Verify button setting item plate and hover/focus states (activated by mouse hover or keyboard/gamepad selection, with optional preview export).
    {
        auto makeBtn = [](const char* key, const char* title, const char* label, bool readOnly = false) {
            DisplayRow r;
            r.kind = RowKind::Button;
            r.row_height = Layout::kRowHeight;
            r.title_utf8 = title;
            r.item.key = key;
            r.item.title = title;
            r.item.control_type = CRIMSON_CONTROL_BUTTON;
            r.item.button_text = label;
            r.item.read_only = readOnly;
            return r;
        };
        model.rows = {
            makeBtn("btn_normal", "Reset Configuration", "Reset"),
            makeBtn("btn_focused", "Apply & Reload Settings", "Apply"),
            makeBtn("btn_hovered", "Open Output Folder", "Open"),
            makeBtn("btn_disabled", "Locked Maintenance Action", "Unavailable", true),
        };
        model.selectedRowIndex = 1;
        ControlRefinementTestAccess::Layout(controller, vp);
        ctx.device = InputDevice::KeyboardMouse;
        ctx.focusLineAlpha = 1.0f;
        ctx.hoverAlpha = 1.0f;
        // 先不悬停第 0 行，再悬停第 0 行对比按钮区像素，确保悬停态可见且与普通态不同。
        // Compare button-area pixels on row 0 before and after mouse hover to verify distinct visual feedback.
        ctx.mouseX = 0.0f; ctx.mouseY = 0.0f;
        CONTROL_CHECK(draw(0, low));
        ctx.mouseX = (model.rows[0].controlBounds.left + model.rows[0].controlBounds.right) * 0.5f;
        ctx.mouseY = (model.rows[0].bounds.top + model.rows[0].bounds.bottom) * 0.5f;
        CONTROL_CHECK(draw(0, high) && low != high);

        if (const char* dumpPath = std::getenv("CMM_DUMP_BUTTON_PREVIEW")) {
            ComPtr<IWICBitmap> previewBmp;
            cmm::test::TestSurface previewTarget;
            CONTROL_CHECK(SUCCEEDED(wic->CreateBitmap(1920, 420, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &previewBmp)));
            CONTROL_CHECK(previewTarget.Bind(previewBmp.Get()));
            UiTheme previewTheme;
            previewTheme.EnsureResources(&previewTarget, GetModuleHandleW(nullptr), "eng");
            RenderContext pctx = ctx;
            pctx.dc = &previewTarget;
            pctx.theme = &previewTheme;
            pctx.mouseX = (model.rows[2].controlBounds.left + model.rows[2].controlBounds.right) * 0.5f;
            pctx.mouseY = (model.rows[2].bounds.top + model.rows[2].bounds.bottom) * 0.5f;
            pctx.focusLineAlpha = 1.0f;
            pctx.hoverAlpha = 1.0f;
            previewTarget.BeginDraw();
            previewTarget.Clear(cmm::gfx::MakeColor(0.05f, 0.05f, 0.06f, 1.0f));
            OverlayAssets::Instance().DrawNativeGlow(&previewTarget, OverlayAssets::NativeGlow::SettingsBackdrop,
                                                      cmm::gfx::MakeRect(0.0f, 0.0f, 1920.0f, 1080.0f), 0.9f);
            Widgets::RenderSettingList(pctx);
            CONTROL_CHECK(SUCCEEDED(previewTarget.EndDraw()));
            const std::wstring wpath(dumpPath, dumpPath + std::strlen(dumpPath));
            ComPtr<IWICStream> stream;
            ComPtr<IWICBitmapEncoder> encoder;
            ComPtr<IWICBitmapFrameEncode> frame;
            CONTROL_CHECK(SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(wpath.c_str(), GENERIC_WRITE)));
            CONTROL_CHECK(SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
                          SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)));
            CONTROL_CHECK(SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
                          SUCCEEDED(frame->WriteSource(previewBmp.Get(), nullptr)) && SUCCEEDED(frame->Commit()) &&
                          SUCCEEDED(encoder->Commit()));
            previewTheme.Release();
        }
        std::printf("[PASS] ButtonPlateAndHoverStateRendering\n");
    }

    input.Reset();
    std::printf("[PASS] TestControlRefinements\n");
    return 0;
#undef CONTROL_CHECK
}
