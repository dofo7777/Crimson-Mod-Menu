// 验证诊断计数、重新启用规则、纯文本报告与诊断页内容，并在软件 D2D 目标上渲染真实页面。
// Verify diagnostic counters, re-enable rules, the plain-text report and page content, rendering the real page on a software D2D target.
#include "core/cmm_callback_watchdog.h"
#include "mod_discovery/cmm_diagnostics.h"
#include "mod_discovery/cmm_registry.h"
#include "overlay/cmm_overlay_assets.h"
#include "overlay/cmm_overlay_input.h"
#include "overlay/ui/cmm_ui_controller.h"
#include "bridge/cmm_i18n.h"
#include "crimson_mod_menu.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <wincodec.h>
#include <wrl/client.h>

#define DIAG_EXPECT(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #condition); return 1; } } while (0)

namespace {
struct DiagFixture {
    std::uint32_t previousTimeout = cmm::GetCallbackTimeoutMs();
    DiagFixture() { cmm::ModRegistry::Instance().Clear(); cmm::SetCallbackTimeoutMs(100); }
    ~DiagFixture() {
        cmm::StopCallbackWatchdog();
        cmm::ModRegistry::Instance().Clear();
        cmm::SetCallbackTimeoutMs(previousTimeout);
    }
};

struct PaintState {
    int calls = 0;
    DWORD delay = 0;
};

void Draw(const char*, const CrimsonOverlayRenderContext*, void* user) {
    auto& state = *static_cast<PaintState*>(user);
    ++state.calls;
    if (state.delay) Sleep(state.delay);
}

struct SpinState {
    std::atomic<bool> entered{false};
    std::atomic<bool> release{false};
    std::thread thread;
    ~SpinState() { release.store(true); if (thread.joinable()) thread.join(); }
};

void Spin(const char*, const CrimsonOverlayRenderContext*, void* user) {
    auto& state = *static_cast<SpinState*>(user);
    state.entered.store(true);
    // 五秒逃生期限避免回归时挂住整套测试。
    // A five-second escape deadline keeps a regression from hanging the whole suite.
    const auto started = GetTickCount64();
    while (!state.release.load() && GetTickCount64() - started < 5000) YieldProcessor();
}

bool Register(const char* id, CrimsonModRegistration reg = {}) {
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.struct_size = sizeof(reg);
    reg.mod_id = id;
    if (!reg.fallback_name) reg.fallback_name = id;
    return cmm::ModRegistry::Instance().RegisterMod(&reg);
}

bool Overlay(const char* id, CrimsonModOverlayRenderFn render, void* data) {
    CrimsonOverlayLayer layer{};
    layer.fields = CRIMSON_OVERLAY_ALL;
    layer.enabled = 1;
    layer.on_render = render;
    layer.user_data = data;
    return cmm::ModRegistry::Instance().SetOverlayLayer(id, "hud", &layer);
}

template<class Predicate>
bool Await(Predicate predicate) {
    const auto start = GetTickCount64();
    while (!predicate()) {
        if (GetTickCount64() - start >= 3000) return false;
        Sleep(5);
    }
    return true;
}

cmm::ModCallbackDiagnostics Stats(const char* id) {
    cmm::ModCallbackDiagnostics stats;
    cmm::GetModCallbackDiagnostics(id, stats);
    return stats;
}

const cmm::CallbackKindStats* Kind(const cmm::ModCallbackDiagnostics& stats, const char* name) {
    for (std::uint32_t i = 0; i < stats.kind_count; ++i)
        if (std::strcmp(stats.kinds[i].name, name) == 0) return &stats.kinds[i];
    return nullptr;
}

std::size_t IndexOf(const char* id) {
    const auto mods = cmm::ModRegistry::Instance().GetModsSnapshot();
    for (std::size_t i = 0; i < mods.size(); ++i) if (mods[i].mod_id == id) return i;
    return SIZE_MAX;
}

// 测试宿主模组复用生产诊断页构建与按钮处理。
// The test host mod reuses the production diagnostics page builder and button handler.
bool RegisterDiagnosticsHost() {
    CrimsonModRegistration reg{};
    reg.fallback_name = "Crimson Mod Menu";
    reg.get_tabs = [](const char* lang, CrimsonModTabList* out, void*) -> int {
        static thread_local std::string title;
        static thread_local CrimsonModTabDescriptor tabs[1];
        title = cmm::I18nManager::Instance().GetTextForLanguage(lang ? lang : "", "cmm_diag_tab", "Diagnostics");
        tabs[0] = {cmm::kDiagnosticsTabKey, title.c_str()};
        out->tabs = tabs;
        out->tab_count = 1;
        return 1;
    };
    reg.get_tab_content = [](const char* tab, const char* lang, CrimsonModTabContent* out, void*) -> int {
        return tab && std::strcmp(tab, cmm::kDiagnosticsTabKey) == 0 && cmm::BuildDiagnosticsTab(lang, out);
    };
    reg.on_button_clicked = [](const char*, const char* key, void*) { cmm::HandleDiagnosticsButton(key); };
    return Register(cmm::kDiagnosticsHostModId, reg);
}

const cmm::RegisteredTab* LoadDiagnosticsTab(std::vector<cmm::RegisteredMod>& mods) {
    auto& registry = cmm::ModRegistry::Instance();
    const auto index = IndexOf(cmm::kDiagnosticsHostModId);
    if (index == SIZE_MAX) return nullptr;
    registry.EnsureModTabsLoaded(index, "eng");
    registry.EnsureTabContentLoaded(index, 0, "eng");
    mods = registry.GetModsSnapshot();
    const auto& tabs = mods[index].tabs;
    return tabs.size() == 1 && tabs[0].content_loaded ? &tabs[0] : nullptr;
}

const cmm::RegisteredItem* FindItem(const cmm::RegisteredTab& tab, const std::string& key) {
    for (const auto& section : tab.sections)
        for (const auto& item : section.items) if (item.key == key) return &item;
    return nullptr;
}

bool HasSection(const cmm::RegisteredTab& tab, const std::string& key) {
    for (const auto& section : tab.sections) if (section.key == key) return true;
    return false;
}

// SEH 放在独立叶函数中，与回调边界的写法一致。
// Keep SEH in a separate leaf function, matching the callback boundaries.
void RaiseCaught(DWORD code) noexcept {
    __try { RaiseException(code, 0, 0, nullptr); }
    __except (cmm::NoteModCallbackException(GetExceptionCode())) {}
}

bool Contains(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

// 渲染宿主诊断页；设置 CMM_DUMP_DIAGNOSTICS=<png> 时把最终帧写入文件供人工检查。
// Render the host diagnostics page; with CMM_DUMP_DIAGNOSTICS=<png> the final frame is written for manual review.
int RenderDiagnosticsPage() {
    using namespace cmm;
    using namespace cmm::ui;
    using Microsoft::WRL::ComPtr;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    struct ComScope { HRESULT hr; ~ComScope() { if (SUCCEEDED(hr)) CoUninitialize(); } } comScope{com};
    auto& registry = ModRegistry::Instance();
    registry.Clear();
    SetCallbackTimeoutMs(100);

    // 一个超时后停用的模组与一个正常模组（含叠加层与热键）。
    // One mod disabled after a timeout and one healthy mod with an overlay and a hotkey.
    static PaintState slow{0, 140}, healthy{0, 0};
    CrimsonModRegistration reg{};
    reg.fallback_name = "Slow Weather Mod";
    reg.mod_version = "0.4.1";
    reg.mod_author = "example";
    DIAG_EXPECT(Register("slow_weather", reg) && Overlay("slow_weather", Draw, &slow));
    reg.fallback_name = "Example HUD";
    reg.mod_version = "2.1.0";
    DIAG_EXPECT(Register("example_hud", reg) && Overlay("example_hud", Draw, &healthy));
    const char* bindings[] = {"Keyboard:F7"};
    CrimsonHotkeyListener listener{sizeof(listener), bindings, 1, nullptr, nullptr,
        [](const CrimsonHotkeyEvent*, void*) {}, nullptr, 0, 1};
    DIAG_EXPECT(registry.SetHotkeyListener("example_hud", "toggle", &listener));
    DIAG_EXPECT(RegisterDiagnosticsHost());
    for (int i = 0; i < 3; ++i) registry.RenderOverlayLayers({});
    DIAG_EXPECT(AreModCallbacksDisabled("slow_weather") && !AreModCallbacksDisabled("example_hud"));
    DIAG_EXPECT(Stats("example_hud").calls == 3 && Stats("slow_weather").calls == 1);

    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> bitmap;
    ComPtr<ID2D1Factory> factory;
    ComPtr<ID2D1RenderTarget> target;
    ComPtr<IDWriteFactory> dwrite;
    constexpr UINT width = 1920, height = 1700;
    DIAG_EXPECT(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))));
    DIAG_EXPECT(SUCCEEDED(wic->CreateBitmap(width, height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)));
    DIAG_EXPECT(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())));
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    DIAG_EXPECT(SUCCEEDED(factory->CreateWicBitmapRenderTarget(bitmap.Get(), props, &target)));
    DIAG_EXPECT(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))));
    {
        UiController controller;
        DIAG_EXPECT(controller.Initialize(target.Get(), dwrite.Get(), GetModuleHandleW(nullptr)));
        controller.NotifyOpened();
        auto& model = controller.TestModel();
        model.inDetail = true;
        model.activeModId = kDiagnosticsHostModId;
        model.activeTabIndex = 0;
        model.fadeProgress = 1;
        OverlayInput::Instance().Reset();
        for (int frame = 0; frame < 4; ++frame) {
            model.fadeLastTick = GetTickCount64() - 16;
            target->BeginDraw();
            target->Clear(D2D1::ColorF(0.03f, 0.03f, 0.035f, 1));
            DIAG_EXPECT(controller.RenderFrame(target.Get(), float(width), float(height), "eng"));
            DIAG_EXPECT(SUCCEEDED(target->EndDraw()));
        }
        bool sawDisabled = false, sawReEnable = false;
        for (const auto& row : model.rows) {
            sawDisabled = sawDisabled || row.item.key == "Diagnostics.State:slow_weather";
            sawReEnable = sawReEnable || row.item.key == std::string(kDiagnosticsReEnablePrefix) + "slow_weather";
        }
        DIAG_EXPECT(sawDisabled && sawReEnable);
    }
    if (const char* dump = std::getenv("CMM_DUMP_DIAGNOSTICS")) {
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapEncoder> encoder;
        ComPtr<IWICBitmapFrameEncode> frame;
        const std::wstring path(dump, dump + std::strlen(dump));
        DIAG_EXPECT(SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)));
        DIAG_EXPECT(SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)));
        DIAG_EXPECT(SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)));
        DIAG_EXPECT(SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)));
        DIAG_EXPECT(SUCCEEDED(frame->WriteSource(bitmap.Get(), nullptr)));
        DIAG_EXPECT(SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit()));
        std::printf("[DUMP] diagnostics page -> %s\n", dump);
    }
    registry.Clear();
    OverlayAssets::Instance().ReleaseResources();
    return 0;
}
}

int TestModDiagnostics() {
    DiagFixture fixture;
    auto& registry = cmm::ModRegistry::Instance();

    // 正常调用只增加调用次数与耗时，不产生错误。
    // Healthy calls only add call counts and durations without errors.
    PaintState healthy;
    DIAG_EXPECT(Register("diag_healthy") && Overlay("diag_healthy", Draw, &healthy));
    registry.RenderOverlayLayers({});
    registry.RenderOverlayLayers({});
    auto stats = Stats("diag_healthy");
    DIAG_EXPECT(stats.calls == 2 && stats.timeouts == 0 && stats.exceptions == 0 && !stats.last_error.callback);
    DIAG_EXPECT(Kind(stats, "overlay.on_render") && Kind(stats, "overlay.on_render")->calls == 2);
    DIAG_EXPECT(stats.running == 0 && cmm::ClassifyModHealth(stats) == cmm::ModHealth::Ok);
    DIAG_EXPECT(cmm::ReEnableModCallbacks("diag_healthy") == cmm::CallbackReEnableResult::NotDisabled);
    DIAG_EXPECT(cmm::ReEnableModCallbacks("diag_unknown") == cmm::CallbackReEnableResult::NotDisabled);

    // 被拦截的异常计入对应回调类别，并记录 SEH 代码；模组保持可用。
    // Caught exceptions count toward their callback kind with the SEH code recorded; the mod stays enabled.
    const auto generation = cmm::GetCallbackDiagnosticsGeneration();
    CrimsonModRegistration reg{};
    reg.get_tabs = [](const char*, CrimsonModTabList*, void*) -> int {
        RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
        return 1;
    };
    reg.on_setting_changed = [](const char*, const char*, const CrimsonSettingValue*, void*) {
        RaiseException(EXCEPTION_INT_DIVIDE_BY_ZERO, 0, 0, nullptr);
    };
    DIAG_EXPECT(Register("diag_fault", reg));
    registry.EnsureModTabsLoaded(IndexOf("diag_fault"), "eng");
    stats = Stats("diag_fault");
    DIAG_EXPECT(stats.exceptions == 1 && stats.timeouts == 0 && !stats.disabled);
    DIAG_EXPECT(Kind(stats, "get_tabs") && Kind(stats, "get_tabs")->exceptions == 1);
    DIAG_EXPECT(stats.last_error.callback && std::strcmp(stats.last_error.callback, "get_tabs") == 0);
    DIAG_EXPECT(!stats.last_error.timeout && stats.last_error.exception_code == EXCEPTION_ACCESS_VIOLATION && stats.last_error.system_time);
    DIAG_EXPECT(cmm::ClassifyModHealth(stats) == cmm::ModHealth::Exceptions);
    DIAG_EXPECT(cmm::GetCallbackDiagnosticsGeneration() != generation);
    DIAG_EXPECT(registry.RefreshTab("diag_fault", ""));
    registry.EnsureModTabsLoaded(IndexOf("diag_fault"), "eng");
    DIAG_EXPECT(Stats("diag_fault").exceptions == 2 && !cmm::AreModCallbacksDisabled("diag_fault"));

    // 嵌套调用中的异常只记到最内层模组。
    // An exception inside a nested call is attributed only to the innermost mod.
    {
        cmm::CallbackWatchScope outer("diag_outer", "outer", 0);
        {
            cmm::CallbackWatchScope inner("diag_inner", "inner", 0);
            RaiseCaught(0xE0000001u);
            DIAG_EXPECT(inner.Finish());
        }
        DIAG_EXPECT(outer.Finish());
    }
    DIAG_EXPECT(Stats("diag_inner").exceptions == 1 && Stats("diag_inner").last_error.exception_code == 0xE0000001u);
    DIAG_EXPECT(Stats("diag_outer").exceptions == 0 && Stats("diag_outer").calls == 1);

    // 返回时发现的超时：计数、停用，调用已返回所以允许恢复，恢复后重新被调用。
    // A timeout detected at return counts and disables; the call has returned so re-enabling is allowed and calls resume.
    PaintState slow{0, 140};
    DIAG_EXPECT(Register("diag_slow") && Overlay("diag_slow", Draw, &slow));
    registry.RenderOverlayLayers({});
    stats = Stats("diag_slow");
    DIAG_EXPECT(stats.disabled && stats.timeouts == 1 && stats.calls == 1 && stats.running == 0);
    DIAG_EXPECT(stats.last_error.timeout && stats.last_error.elapsed_ms >= 100 && stats.slowest_us >= 100000);
    DIAG_EXPECT(stats.slowest_name && std::strcmp(stats.slowest_name, "overlay.on_render") == 0);
    DIAG_EXPECT(Kind(stats, "overlay.on_render") && Kind(stats, "overlay.on_render")->timeouts == 1);
    DIAG_EXPECT(cmm::ClassifyModHealth(stats) == cmm::ModHealth::Disabled);
    registry.RenderOverlayLayers({});
    DIAG_EXPECT(slow.calls == 1);
    slow.delay = 0;
    DIAG_EXPECT(cmm::ReEnableModFromDiagnostics("diag_slow") == cmm::CallbackReEnableResult::Enabled);
    DIAG_EXPECT(!cmm::AreModCallbacksDisabled("diag_slow"));
    registry.RenderOverlayLayers({});
    DIAG_EXPECT(slow.calls == 2 && Stats("diag_slow").calls == 2 && Stats("diag_slow").timeouts == 1);
    // 再次超时会再次停用并累加计数。
    // Timing out again disables the mod again and accumulates the count.
    slow.delay = 140;
    registry.RenderOverlayLayers({});
    DIAG_EXPECT(cmm::AreModCallbacksDisabled("diag_slow") && Stats("diag_slow").timeouts == 2);

    // 仍在执行的超时调用：拒绝恢复，诊断页显示等待；返回后才允许恢复。
    // A timed-out call still running: re-enabling is refused and the page shows a wait note; allowed only after it returns.
    DIAG_EXPECT(cmm::StartCallbackWatchdog());
    SpinState blocked;
    DIAG_EXPECT(Register("diag_blocked") && Overlay("diag_blocked", Spin, &blocked));
    blocked.thread = std::thread([&] { registry.RenderOverlayLayers({}); });
    DIAG_EXPECT(Await([&] { return blocked.entered.load(); }));
    DIAG_EXPECT(Await([&] { return cmm::AreModCallbacksDisabled("diag_blocked"); }));
    stats = Stats("diag_blocked");
    DIAG_EXPECT(stats.running == 1 && stats.running_ms >= 100 && stats.timeouts == 1 && stats.calls == 0);
    DIAG_EXPECT(cmm::ClassifyModHealth(stats) == cmm::ModHealth::DisabledRunning);
    DIAG_EXPECT(cmm::ReEnableModCallbacks("diag_blocked") == cmm::CallbackReEnableResult::StillRunning);
    DIAG_EXPECT(cmm::HandleDiagnosticsButton("Diagnostics.ReEnable:diag_blocked"));
    DIAG_EXPECT(cmm::AreModCallbacksDisabled("diag_blocked"));

    // 诊断页：停用且已返回的模组有带确认框的恢复按钮，仍在执行的只有等待说明。
    // Diagnostics page: a disabled mod whose call returned gets a confirmed re-enable button; a running one only gets a wait note.
    DIAG_EXPECT(RegisterDiagnosticsHost());
    std::vector<cmm::RegisteredMod> mods;
    const auto* tab = LoadDiagnosticsTab(mods);
    DIAG_EXPECT(tab && HasSection(*tab, "sec_diag_overview") && HasSection(*tab, "sec_diag_diag_slow"));
    const auto* slowButton = FindItem(*tab, "Diagnostics.ReEnable:diag_slow");
    DIAG_EXPECT(slowButton && slowButton->control_type == CRIMSON_CONTROL_BUTTON && !slowButton->confirm_message.empty());
    DIAG_EXPECT(!FindItem(*tab, "Diagnostics.ReEnable:diag_blocked") && FindItem(*tab, "Diagnostics.Wait:diag_blocked"));
    DIAG_EXPECT(!FindItem(*tab, "Diagnostics.ReEnable:diag_healthy") && !FindItem(*tab, "Diagnostics.ReEnable:diag_fault"));
    const auto* badge = FindItem(*tab, "Diagnostics.State:diag_slow");
    DIAG_EXPECT(badge && badge->control_type == CRIMSON_CONTROL_STATUS_BADGE && badge->status_tone == CRIMSON_STATUS_ERROR);
    DIAG_EXPECT(badge->current_value.str_val == "Disabled after timeout");
    const auto* faultBadge = FindItem(*tab, "Diagnostics.State:diag_fault");
    const auto* healthyBadge = FindItem(*tab, "Diagnostics.State:diag_healthy");
    DIAG_EXPECT(faultBadge && faultBadge->status_tone == CRIMSON_STATUS_WARNING);
    DIAG_EXPECT(healthyBadge && healthyBadge->status_tone == CRIMSON_STATUS_OK);
    const auto* table = FindItem(*tab, "Diagnostics.Calls:diag_fault");
    DIAG_EXPECT(table && table->control_type == CRIMSON_CONTROL_TABLE && table->table_column_count == 6);
    DIAG_EXPECT(table->table_row_count == 1 && table->table_cells[0] == "get_tabs" && table->table_cells[3] == "2");
    const auto* faultInfo = FindItem(*tab, "Diagnostics.Info:diag_fault");
    const auto* healthyInfo = FindItem(*tab, "Diagnostics.Info:diag_healthy");
    DIAG_EXPECT(faultInfo && Contains(faultInfo->description, "0xC0000005 EXCEPTION_ACCESS_VIOLATION"));
    DIAG_EXPECT(healthyInfo && Contains(healthyInfo->description, "Overlay layers: 1"));

    // 中文页使用本地化文案。
    // The Chinese page uses localized text.
    registry.RefreshTab(cmm::kDiagnosticsHostModId, cmm::kDiagnosticsTabKey);
    registry.EnsureModTabsLoaded(IndexOf(cmm::kDiagnosticsHostModId), "zho-cn");
    registry.EnsureTabContentLoaded(IndexOf(cmm::kDiagnosticsHostModId), 0, "zho-cn");
    mods = registry.GetModsSnapshot();
    DIAG_EXPECT(mods[IndexOf(cmm::kDiagnosticsHostModId)].tabs.size() == 1);
    const auto& zhTab = mods[IndexOf(cmm::kDiagnosticsHostModId)].tabs[0];
    const auto* zhBadge = FindItem(zhTab, "Diagnostics.State:diag_slow");
    DIAG_EXPECT(zhTab.title == "诊断" && zhBadge && zhBadge->current_value.str_val == "超时后已停用");

    // 阻塞调用返回后递增生成号，诊断页随之刷新并出现恢复按钮。
    // When the blocked call returns the generation advances, the page refreshes and offers re-enabling.
    cmm::RefreshDiagnosticsIfChanged();
    const auto beforeReturn = cmm::GetCallbackDiagnosticsGeneration();
    blocked.release.store(true);
    blocked.thread.join();
    DIAG_EXPECT(cmm::GetCallbackDiagnosticsGeneration() != beforeReturn);
    DIAG_EXPECT(Stats("diag_blocked").running == 0 && Stats("diag_blocked").calls == 1);
    DIAG_EXPECT(cmm::RefreshDiagnosticsIfChanged() && !cmm::RefreshDiagnosticsIfChanged());
    tab = LoadDiagnosticsTab(mods);
    DIAG_EXPECT(tab && FindItem(*tab, "Diagnostics.ReEnable:diag_blocked") && !FindItem(*tab, "Diagnostics.Wait:diag_blocked"));
    cmm::StopCallbackWatchdog();

    // 通过诊断页按钮恢复（与菜单确认后相同的分发路径）。
    // Re-enable through the page button, the same dispatch path as after the menu's confirmation.
    const auto hostIndex = IndexOf(cmm::kDiagnosticsHostModId);
    std::size_t section = SIZE_MAX, item = SIZE_MAX;
    for (std::size_t s = 0; s < tab->sections.size(); ++s)
        for (std::size_t i = 0; i < tab->sections[s].items.size(); ++i)
            if (tab->sections[s].items[i].key == "Diagnostics.ReEnable:diag_blocked") { section = s; item = i; }
    DIAG_EXPECT(section != SIZE_MAX);
    DIAG_EXPECT(registry.InteractWithItem(hostIndex, 0, section, item, 0));
    DIAG_EXPECT(!cmm::AreModCallbacksDisabled("diag_blocked"));
    tab = LoadDiagnosticsTab(mods);
    DIAG_EXPECT(tab && !FindItem(*tab, "Diagnostics.ReEnable:diag_blocked"));
    const auto* blockedBadge = FindItem(*tab, "Diagnostics.State:diag_blocked");
    DIAG_EXPECT(blockedBadge && blockedBadge->status_tone == CRIMSON_STATUS_OK);

    // 纯文本报告包含每个模组的状态、计数与最近错误。
    // The plain-text report includes each mod's state, counters and last error.
    const auto report = cmm::FormatDiagnosticsReport(registry.GetDiagnosticsSnapshot(), cmm::GetCallbackTimeoutMs());
    DIAG_EXPECT(Contains(report, "Crimson Mod Menu diagnostics report") && Contains(report, "Callback timeout: 100 ms"));
    DIAG_EXPECT(Contains(report, "(diag_fault)\n  State: Exceptions caught"));
    DIAG_EXPECT(Contains(report, "Last error: get_tabs raised 0xC0000005 EXCEPTION_ACCESS_VIOLATION at "));
    DIAG_EXPECT(Contains(report, "(diag_slow)\n  State: Disabled after timeout"));
    DIAG_EXPECT(Contains(report, "Last error: overlay.on_render timed out after "));
    DIAG_EXPECT(Contains(report, "    get_tabs: calls=2 timeouts=0 exceptions=2"));
    DIAG_EXPECT(Contains(report, "Overlay layers: 1  Hotkey listeners: 0"));
    DIAG_EXPECT(Contains(report, "API: ABI v1"));
    DIAG_EXPECT(Contains(cmm::FormatDiagnosticsReport({}, 0), "Callback timeout: off\nMods: 0\n"));

    // 复制按钮把同一份报告写入剪贴板。
    // The copy button puts the same report on the clipboard.
    DIAG_EXPECT(cmm::HandleDiagnosticsButton(cmm::kDiagnosticsCopyKey));
    const auto clipboard = cmm::OverlayInput::ReadClipboardUtf8(nullptr);
    DIAG_EXPECT(Contains(clipboard, "Crimson Mod Menu diagnostics report") && Contains(clipboard, "(diag_slow)"));
    tab = LoadDiagnosticsTab(mods);
    const auto* copyButton = tab ? FindItem(*tab, cmm::kDiagnosticsCopyKey) : nullptr;
    DIAG_EXPECT(copyButton && copyButton->description == "Report copied to the clipboard.");
    DIAG_EXPECT(!cmm::HandleDiagnosticsButton("Other.Button") && !cmm::HandleDiagnosticsButton(nullptr));

    if (RenderDiagnosticsPage() != 0) return 1;
    std::printf("[PASS] TestModDiagnostics\n");
    return 0;
}
