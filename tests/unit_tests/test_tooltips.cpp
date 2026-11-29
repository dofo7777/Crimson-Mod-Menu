#include "overlay/cmm_overlay_input.h"
#include "overlay/ui/cmm_ui_controller.h"
#include "overlay/ui/cmm_ui_widgets.h"
#include "overlay/ui/cmm_ui_tooltip.h"
#include "mod_discovery/cmm_registry.h"
#include "crimson_mod_menu_ui_api.h"

#include <wincodec.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace cmm::ui {
struct TooltipTestAccess {
    static void Clock(UiController& c, ULONGLONG (*clock)()) { c.m_clockForTests = clock; }
};
}

namespace {
ULONGLONG g_tooltipNow = 10000;
ULONGLONG TooltipClock() { return g_tooltipNow; }
}

// 覆盖提示计时状态机、扩展导出的复制/清除/上限/按语言重新设置，以及真实控制器中的悬停延迟、隐藏规则和绘制。
// Cover the tooltip timing state machine, the export's copy/clear/limit/per-language semantics, and hover delay, hide rules and drawing in the real controller.
int TestRowTooltips() {
    using namespace cmm;
    using namespace cmm::ui;
    using Microsoft::WRL::ComPtr;
#define TIP_CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "Tooltip check failed at %d: %s\n", __LINE__, #condition); return 1; } } while (false)

    // 1. 纯状态机：500ms 延迟、150ms 淡入、显示前移动重新计时、显示后移动保留、输入与目标变化重新计时。
    // 1. Pure state machine: 500ms delay, 150ms fade, motion before showing restarts, motion after showing keeps it, input and target changes restart.
    {
        RowTooltip tip;
        RowTooltip::Target a{"m\nt\na\nP", 2, true, 300, 400};
        tip.Update(a, false, true, 1000);
        TIP_CHECK(!tip.Visible() && tip.Opacity(1000) == 0.0f);
        tip.Update(a, false, false, 1499);
        TIP_CHECK(!tip.Visible());
        tip.Update(a, false, true, 1400 + 1);
        tip.Update(a, false, false, 1900);
        TIP_CHECK(!tip.Visible());
        tip.Update(a, false, false, 1901);
        TIP_CHECK(tip.Visible() && tip.shownAt == 1901 && tip.Opacity(1901) == 0.0f);
        TIP_CHECK(tip.Opacity(1901 + 75) > 0.49f && tip.Opacity(1901 + 75) < 0.51f && tip.Opacity(1901 + 150) == 1.0f);
        RowTooltip::Target moved = a;
        moved.x = 320;
        tip.Update(moved, false, true, 2100);
        TIP_CHECK(tip.Visible() && tip.anchorX == 300);
        tip.Update(a, true, false, 2200);
        TIP_CHECK(!tip.Visible() && tip.restingSince == 2200);
        tip.Update(a, false, false, 2700);
        TIP_CHECK(tip.Visible());
        RowTooltip::Target b{"m\nt\nb\nP", 3, true, 300, 450};
        tip.Update(b, false, false, 2800);
        TIP_CHECK(!tip.Visible() && tip.rowIndex == 3);
        tip.Update({}, false, false, 3400);
        TIP_CHECK(!tip.Visible() && tip.identity.empty() && tip.rowIndex == SIZE_MAX);
    }
    std::printf("[PASS] RowTooltipStateMachine\n");

    // 2. 扩展导出：注册前拒绝、加载前设置、语言回调内重新设置、清除、长度/编码/数量上限与内容刷新保留。
    // 2. Extension export: rejected before registration, set before loading, republished inside the language query, cleared, length/encoding/count limits and refresh retention.
    auto& registry = ModRegistry::Instance();
    registry.Clear();
    TIP_CHECK(!CrimsonModMenu_SetItemTooltip("tt_mod", "main", "alpha", "Hint"));
    CrimsonModRegistration registration{};
    registration.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    registration.struct_size = sizeof(registration);
    registration.mod_id = "tt_mod";
    registration.fallback_name = "Tooltip test";
    registration.get_tabs = [](const char*, CrimsonModTabList* out, void*) -> int {
        static CrimsonModTabDescriptor tab{"main", "Main"};
        *out = {&tab, 1};
        return 1;
    };
    registration.get_tab_content = [](const char*, const char* lang, CrimsonModTabContent* out, void*) -> int {
        static CrimsonModSettingItem items[3]{};
        items[0].key = "alpha"; items[0].title = "Alpha"; items[0].description = "Alpha description";
        items[0].control_type = CRIMSON_CONTROL_TOGGLE; items[0].default_value.type = CRIMSON_VALUE_BOOL;
        items[1].key = "beta"; items[1].title = "Beta"; items[1].description = "Beta description";
        items[1].control_type = CRIMSON_CONTROL_TOGGLE; items[1].default_value.type = CRIMSON_VALUE_BOOL;
        items[2].key = "gamma"; items[2].title = "Gamma"; items[2].description = "Gamma description";
        items[2].control_type = CRIMSON_CONTROL_TOGGLE; items[2].default_value.type = CRIMSON_VALUE_BOOL;
        static CrimsonModSection section{"general", "", items, 3};
        // 模组在内容查询中按传入语言发布提示，宿主在解析该次内容时应用。
        // The mod publishes tooltips for the supplied language inside the content query; the host applies them to that parse.
        CrimsonModMenu_SetItemTooltip("tt_mod", "main", "alpha", std::strcmp(lang, "ger") == 0 ?
            "Kurzer Hinweis: wirkt sofort." : "Short hint: takes effect immediately, no restart needed.");
        *out = {&section, 1};
        return 1;
    };
    TIP_CHECK(registry.RegisterMod(&registration));
    struct RegistryScope { ModRegistry& registry; ~RegistryScope() { registry.UnregisterMod("tt_mod"); } } registryScope{registry};
    TIP_CHECK(!CrimsonModMenu_SetItemTooltip(nullptr, "main", "beta", "x"));
    TIP_CHECK(!CrimsonModMenu_SetItemTooltip("tt_mod", nullptr, "beta", "x"));
    TIP_CHECK(!CrimsonModMenu_SetItemTooltip("tt_mod", "main", "bad=key", "x"));
    std::string beta = "Beta tooltip: the highlighted value is applied when the menu closes. ";
    beta += "It wraps onto several lines when it is longer than the maximum tooltip width.";
    TIP_CHECK(CrimsonModMenu_SetItemTooltip("tt_mod", "main", "beta", beta.c_str()));
    registry.EnsureModTabsLoaded(0, "eng");
    registry.EnsureTabContentLoaded(0, 0, "eng");
    const auto item = [&](std::size_t i) { return registry.GetModsSnapshot()[0].tabs[0].sections[0].items[i]; };
    TIP_CHECK(item(0).tooltip == "Short hint: takes effect immediately, no restart needed.");
    TIP_CHECK(item(1).tooltip == beta && item(2).tooltip.empty());
    TIP_CHECK(item(0).description == "Alpha description");
    registry.EnsureTabContentLoaded(0, 0, "ger");
    TIP_CHECK(item(0).tooltip == "Kurzer Hinweis: wirkt sofort." && item(1).tooltip == beta);
    const std::string tooLong(CRIMSON_ITEM_TOOLTIP_MAX_BYTES + 1u, 'x');
    TIP_CHECK(!CrimsonModMenu_SetItemTooltip("tt_mod", "main", "beta", tooLong.c_str()));
    TIP_CHECK(!CrimsonModMenu_SetItemTooltip("tt_mod", "main", "beta", "\xC3\x28"));
    TIP_CHECK(item(1).tooltip == beta);
    TIP_CHECK(CrimsonModMenu_SetItemTooltip("tt_mod", "main", "beta", std::string(CRIMSON_ITEM_TOOLTIP_MAX_BYTES, 'y').c_str()));
    TIP_CHECK(CrimsonModMenu_SetItemTooltip("tt_mod", "main", "beta", ""));
    TIP_CHECK(item(1).tooltip.empty());
    TIP_CHECK(CrimsonModMenu_SetItemTooltip("tt_mod", "main", "gamma", "Gamma hint"));
    TIP_CHECK(CrimsonModMenu_SetItemTooltip("tt_mod", "main", "gamma", nullptr) && item(2).tooltip.empty());
    TIP_CHECK(CrimsonModMenu_SetItemTooltip("tt_mod", "main", "gamma", nullptr));
    // 数量上限：已有 alpha 一项，再填满到上限后新身份被拒绝，替换已有身份仍可用。
    // Count limit: alpha already exists; after filling up to the limit new identities are rejected while replacing existing ones still works.
    for (unsigned i = 1; i < CRIMSON_ITEM_TOOLTIP_MAX_COUNT; ++i)
        TIP_CHECK(CrimsonModMenu_SetItemTooltip("tt_mod", "main", ("dyn" + std::to_string(i)).c_str(), "x"));
    TIP_CHECK(!CrimsonModMenu_SetItemTooltip("tt_mod", "main", "beta", "over the limit"));
    TIP_CHECK(CrimsonModMenu_SetItemTooltip("tt_mod", "main", "dyn1", "replaced"));
    for (unsigned i = 1; i < CRIMSON_ITEM_TOOLTIP_MAX_COUNT; ++i)
        TIP_CHECK(CrimsonModMenu_SetItemTooltip("tt_mod", "main", ("dyn" + std::to_string(i)).c_str(), nullptr));
    TIP_CHECK(CrimsonModMenu_SetItemTooltip("tt_mod", "main", "beta", beta.c_str()));
    TIP_CHECK(registry.RefreshTab("tt_mod", "main"));
    registry.EnsureTabContentLoaded(0, 0, "eng");
    TIP_CHECK(item(0).tooltip == "Short hint: takes effect immediately, no restart needed." && item(1).tooltip == beta);
    std::printf("[PASS] RowTooltipExport\n");

    // 3. 真实控制器与假时钟：鼠标悬停延迟、同行移动保留、滚轮/点击/弹窗隐藏、键盘焦点定位与关闭隐藏。
    // 3. Real controller with a fake clock: hover delay, same-row motion keeps it, wheel/click/modal hide it, keyboard focus anchoring and closing hides it.
    TIP_CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
    struct ComScope { ~ComScope() { CoUninitialize(); } } comScope;
    constexpr UINT kW = 1920, kH = 1080;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> bitmap;
    ComPtr<ID2D1Factory> factory;
    ComPtr<ID2D1RenderTarget> target;
    ComPtr<IDWriteFactory> dwrite;
    TIP_CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))));
    TIP_CHECK(SUCCEEDED(wic->CreateBitmap(kW, kH, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)));
    TIP_CHECK(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())));
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    TIP_CHECK(SUCCEEDED(factory->CreateWicBitmapRenderTarget(bitmap.Get(), props, &target)));
    TIP_CHECK(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))));
    auto& input = OverlayInput::Instance();
    input.Reset();
    input.SetTextEditing(false, false);
    input.CancelKeybindCapture();
    input.SetMenuOpen(true);
    UiController controller;
    TIP_CHECK(controller.Initialize(target.Get(), dwrite.Get(), GetModuleHandleW(nullptr)));
    g_tooltipNow = 10000;
    TooltipTestAccess::Clock(controller, &TooltipClock);
    controller.NotifyOpened();
    auto& model = controller.TestModel();
    const auto& tip = model.tooltip;
    const auto frame = [&](ULONGLONG advance) {
        g_tooltipNow += advance;
        target->BeginDraw();
        target->Clear(D2D1::ColorF(0, 0, 0, 1));
        const bool keep = controller.RenderFrame(target.Get(), float(kW), float(kH), "eng");
        return SUCCEEDED(target->EndDraw()) && keep;
    };
    const auto key = [&](WPARAM vk) {
        input.HandleWin32Message(nullptr, WM_KEYDOWN, vk, 0);
        input.HandleWin32Message(nullptr, WM_KEYUP, vk, 0xC0000000);
    };
    const auto moveTo = [&](float x, float y) {
        input.HandleWin32Message(nullptr, WM_MOUSEMOVE, 0, MAKELPARAM(static_cast<int>(x), static_cast<int>(y)));
    };
    TIP_CHECK(frame(16));
    key('F');
    TIP_CHECK(frame(16) && controller.IsInDetail());
    for (int i = 0; i < 30; ++i) TIP_CHECK(frame(16));
    const auto rowOf = [&](const char* itemKey) {
        for (std::size_t i = 0; i < model.rows.size(); ++i)
            if (model.rows[i].kind == RowKind::Toggle && model.rows[i].item.key == itemKey) return i;
        return SIZE_MAX;
    };
    const std::size_t alpha = rowOf("alpha"), betaRow = rowOf("beta"), gamma = rowOf("gamma");
    TIP_CHECK(alpha != SIZE_MAX && betaRow != SIZE_MAX && gamma != SIZE_MAX);
    TIP_CHECK(model.rows[alpha].item.tooltip.size() > 0 && model.rows[gamma].item.tooltip.empty());
    const auto center = [&](std::size_t i, float dx = 0) {
        const auto& b = model.rows[i].bounds;
        moveTo((b.left + b.right) * 0.5f + dx, (b.top + b.bottom) * 0.5f);
    };
    center(betaRow);
    TIP_CHECK(frame(16) && !tip.Visible() && model.tooltipPointerMode);
    for (int i = 0; i < 4; ++i) TIP_CHECK(frame(100) && !tip.Visible());
    TIP_CHECK(frame(100) && tip.Visible() && tip.pointer && tip.rowIndex == betaRow);
    TIP_CHECK(tip.Opacity(g_tooltipNow) == 0.0f);
    TIP_CHECK(frame(75) && tip.Opacity(g_tooltipNow) > 0.45f && tip.Opacity(g_tooltipNow) < 0.55f);
    TIP_CHECK(frame(100) && tip.Opacity(g_tooltipNow) == 1.0f);
    const float anchorX = tip.anchorX;
    center(betaRow, 40);
    TIP_CHECK(frame(16) && tip.Visible() && tip.anchorX == anchorX);

    // 提示框位于光标下方且在视口内；面板像素与隐藏时不同。
    // The tooltip sits below the cursor inside the viewport; panel pixels differ from the hidden frame.
    RenderContext ctx;
    ctx.dc = target.Get(); ctx.theme = &controller.GetTheme(); ctx.model = &model;
    ctx.viewport = ComputeViewportMetrics(float(kW), float(kH));
    const auto box = Widgets::LayoutRowTooltip(ctx, 300, 50);
    TIP_CHECK(box.left > tip.anchorX && box.top > tip.anchorY && box.right <= kW - 16 && box.bottom <= kH - 16);
    std::vector<BYTE> shown(kW * kH * 4), hidden(shown.size());
    TIP_CHECK(SUCCEEDED(bitmap->CopyPixels(nullptr, kW * 4, static_cast<UINT>(shown.size()), shown.data())));
    if (const char* dump = std::getenv("CMM_DUMP_TOOLTIPS")) {
        const std::filesystem::path filename = dump;
        if (filename.has_parent_path()) std::filesystem::create_directories(filename.parent_path());
        ComPtr<IWICStream> stream; ComPtr<IWICBitmapEncoder> encoder; ComPtr<IWICBitmapFrameEncode> encodeFrame;
        TIP_CHECK(SUCCEEDED(wic->CreateStream(&stream)));
        TIP_CHECK(SUCCEEDED(stream->InitializeFromFilename(filename.c_str(), GENERIC_WRITE)));
        TIP_CHECK(SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)));
        TIP_CHECK(SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)));
        TIP_CHECK(SUCCEEDED(encoder->CreateNewFrame(&encodeFrame, nullptr)));
        TIP_CHECK(SUCCEEDED(encodeFrame->Initialize(nullptr)));
        TIP_CHECK(SUCCEEDED(encodeFrame->WriteSource(bitmap.Get(), nullptr)));
        TIP_CHECK(SUCCEEDED(encodeFrame->Commit()) && SUCCEEDED(encoder->Commit()));
        std::printf("[INFO] tooltip frame written to %s\n", dump);
    }
    input.HandleWin32Message(nullptr, WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA), 0);
    TIP_CHECK(frame(16) && !tip.Visible());
    TIP_CHECK(SUCCEEDED(bitmap->CopyPixels(nullptr, kW * 4, static_cast<UINT>(hidden.size()), hidden.data())));
    TIP_CHECK(shown != hidden);
    for (int i = 0; i < 40; ++i) TIP_CHECK(frame(16));
    // 滚动结束后需重新停留；无提示的行不显示，回到带提示的行重新计时。
    // After scrolling ends the pointer must rest again; a row without a tooltip shows nothing, and returning restarts the delay.
    center(gamma);
    for (int i = 0; i < 8; ++i) TIP_CHECK(frame(100) && !tip.Visible());
    center(alpha);
    TIP_CHECK(frame(16) && !tip.Visible());
    TIP_CHECK(frame(600) && tip.Visible() && tip.rowIndex == alpha);
    input.HandleWin32Message(nullptr, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(5, 5));
    input.HandleWin32Message(nullptr, WM_LBUTTONUP, 0, MAKELPARAM(5, 5));
    moveTo(model.rows[alpha].bounds.left + 30, (model.rows[alpha].bounds.top + model.rows[alpha].bounds.bottom) * 0.5f);
    TIP_CHECK(frame(16) && !tip.Visible());
    TIP_CHECK(frame(600) && tip.Visible());
    model.confirmModal.active = true;
    TIP_CHECK(frame(16) && !tip.Visible());
    TIP_CHECK(frame(600) && !tip.Visible());
    model.confirmModal.active = false;
    TIP_CHECK(frame(16));

    // 键盘：焦点移到带提示的行后按同一延迟显示，并贴靠该行下方。
    // Keyboard: after focus moves to a row with a tooltip it shows after the same delay, attached below that row.
    model.selectedRowIndex = gamma;
    key(VK_UP);
    TIP_CHECK(frame(16) && !model.tooltipPointerMode && !tip.Visible());
    for (int i = 0; i < 40; ++i) TIP_CHECK(frame(16));
    TIP_CHECK(model.selectedRowIndex == betaRow);
    TIP_CHECK(frame(600) && tip.Visible() && !tip.pointer && tip.rowIndex == betaRow);
    const auto focusBox = Widgets::LayoutRowTooltip(ctx, 300, 50);
    TIP_CHECK(focusBox.top >= model.rows[betaRow].bounds.bottom && focusBox.left >= model.rows[betaRow].bounds.left);
    if (const char* dump = std::getenv("CMM_DUMP_TOOLTIPS")) {
        TIP_CHECK(frame(200));
        std::filesystem::path filename = dump;
        filename.replace_filename(filename.stem().wstring() + L"_focus" + filename.extension().wstring());
        ComPtr<IWICStream> stream; ComPtr<IWICBitmapEncoder> encoder; ComPtr<IWICBitmapFrameEncode> encodeFrame;
        TIP_CHECK(SUCCEEDED(wic->CreateStream(&stream)));
        TIP_CHECK(SUCCEEDED(stream->InitializeFromFilename(filename.c_str(), GENERIC_WRITE)));
        TIP_CHECK(SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)));
        TIP_CHECK(SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)));
        TIP_CHECK(SUCCEEDED(encoder->CreateNewFrame(&encodeFrame, nullptr)));
        TIP_CHECK(SUCCEEDED(encodeFrame->Initialize(nullptr)));
        TIP_CHECK(SUCCEEDED(encodeFrame->WriteSource(bitmap.Get(), nullptr)));
        TIP_CHECK(SUCCEEDED(encodeFrame->Commit()) && SUCCEEDED(encoder->Commit()));
    }
    key(VK_DOWN);
    TIP_CHECK(frame(16) && !tip.Visible());
    TIP_CHECK(frame(600) && !tip.Visible() && model.selectedRowIndex == gamma);

    // 视口边缘：光标位于右下角时提示翻转到光标左上方，仍完整可见。
    // Viewport edge: with the cursor at the bottom-right corner the tooltip flips above-left and stays fully visible.
    RowTooltip edge;
    edge.identity = "edge"; edge.pointer = true; edge.shownAt = 1; edge.rowIndex = betaRow;
    edge.anchorX = kW - 10.0f; edge.anchorY = kH - 10.0f;
    UiModel edgeModel;
    edgeModel.rows = model.rows;
    edgeModel.tooltip = edge;
    RenderContext edgeCtx = ctx;
    edgeCtx.model = &edgeModel;
    const auto edgeBox = Widgets::LayoutRowTooltip(edgeCtx, 420, 80);
    TIP_CHECK(edgeBox.right <= edge.anchorX && edgeBox.bottom <= edge.anchorY && edgeBox.left >= 16 && edgeBox.top >= 16);
    // 缩放视口（1280x720）：设计坐标仍覆盖完整可见区域。
    // Scaled viewport (1280x720): design coordinates still cover the full visible area.
    edgeCtx.viewport = ComputeViewportMetrics(1280, 720);
    const auto scaledBox = Widgets::LayoutRowTooltip(edgeCtx, 420, 80);
    TIP_CHECK(scaledBox.right <= edgeCtx.viewport.viewW - 16 + 0.5f && scaledBox.bottom <= edgeCtx.viewport.viewH - 16 + 0.5f);

    // 关闭菜单立即隐藏。
    // Closing the menu hides it immediately.
    model.selectedRowIndex = betaRow;
    TIP_CHECK(frame(16));
    TIP_CHECK(frame(600) && tip.Visible());
    controller.NotifyClosing();
    TIP_CHECK(!tip.Visible());
    for (int i = 0; i < 20 && frame(16); ++i) {}
    TIP_CHECK(!tip.Visible());

    TooltipTestAccess::Clock(controller, nullptr);
    input.Reset();
    std::printf("[PASS] TestRowTooltips\n");
    return 0;
#undef TIP_CHECK
}
