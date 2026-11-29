// 验证模组启停：配置往返、注册时应用、叠加层/热键/页面/弹窗屏蔽、监听通知次数、需重启路径与模组列表交互。
// Verify mod enabling: config round trip, application at registration, overlay/hotkey/page/dialog gating, listener call counts,
// the restart-required path and mod list interaction.
#include "crimson_mod_menu.hpp"
#include "test_api_access.h"
#include "mod_discovery/cmm_registry.h"
#include "overlay/cmm_overlay.h"
#include "overlay/cmm_overlay_input.h"
#include "overlay/cmm_overlay_assets.h"
#include "overlay/ui/cmm_ui_controller.h"
#include "core/cmm_config.h"
#include "bridge/cmm_i18n.h"

#include <d2d1.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace cmm::ui {
struct ModEnablerTestAccess {
    static void Layout(UiController& c, InputDevice device = InputDevice::KeyboardMouse) {
        c.ComputeLayout(ComputeViewportMetrics(1920, 1080), device, "eng");
    }
    static void Input(UiController& c, const std::vector<OverlayAction>& actions, MouseState mouse = {}) {
        c.ProcessInputs(ComputeViewportMetrics(1920, 1080), actions, mouse, "eng");
    }
};
}

namespace {
struct EnableEvents {
    int calls = 0;
    int last = -1;
};
void RecordEnabled(void* user, int enabled) {
    auto& events = *static_cast<EnableEvents*>(user);
    ++events.calls;
    events.last = enabled;
}
void RecordHotkey(const CrimsonHotkeyEvent*, void* user) { ++*static_cast<int*>(user); }
void CountDraw(const char*, const CrimsonOverlayRenderContext*, void* user) { ++*static_cast<int*>(user); }

bool RegisterNamed(const char* id, const char* name, const char* version = "1.0.0", const char* author = "Tester") {
    CrimsonModRegistration reg{};
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.struct_size = sizeof(reg);
    reg.mod_id = id;
    reg.fallback_name = name;
    reg.mod_version = version;
    reg.mod_author = author;
    reg.get_tabs = [](const char*, CrimsonModTabList* out, void*) -> int {
        static CrimsonModTabDescriptor tab{"settings", "Settings"};
        out->tabs = &tab; out->tab_count = 1; return 1;
    };
    reg.get_tab_content = [](const char*, const char*, CrimsonModTabContent* out, void*) -> int {
        static CrimsonModSettingItem item = crimson::Toggle("flag", "Flag", false);
        static CrimsonModSection section{"main", "Main", &item, 1};
        out->sections = &section; out->section_count = 1; return 1;
    };
    return TestApi().register_mod(&reg) != 0;
}

std::size_t RowOf(const cmm::ui::UiModel& model, const std::string& id) {
    for (std::size_t i = 0; i < model.rows.size(); ++i) if (model.rows[i].mod_id == id) return i;
    return SIZE_MAX;
}
}

int TestModEnabler() {
    using namespace cmm;
    using namespace cmm::ui;
#define ENABLE_CHECK(x) do { if (!(x)) { std::fprintf(stderr, "Mod enabler check failed at %d: %s\n", __LINE__, #x); return 1; } } while (false)
    auto& registry = ModRegistry::Instance();
    auto& config = HostConfigStore::Instance();
    auto& input = OverlayInput::Instance();
    registry.Clear();
    // 前置测试可能留下打开页面的请求；先完成并关闭，避免热键被菜单状态屏蔽。
    // Earlier tests may leave a page-open request; fulfill and close it so menu state does not block hotkeys.
    Overlay::Instance().Open();
    Overlay::Instance().Close();
    Overlay::Instance().FinishClose();
    input.Reset();
    input.SetTextEditing(false, false);
    const std::wstring previousPath = config.GetPath();
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const auto iniPath = std::filesystem::path(exe).parent_path() / L"cmm_test_mod_enabled.ini";
    std::error_code ec;
    std::filesystem::remove(iniPath, ec);
    struct Cleanup {
        std::wstring path;
        ~Cleanup() {
            ModRegistry::Instance().Clear();
            auto& input = OverlayInput::Instance();
            input.SetTextEditing(false, false);
            input.SetMenuOpen(false);
            input.Reset();
            auto& config = HostConfigStore::Instance();
            config.SetPath(path);
            config.ResetDefaults();
            for (const auto* id : {"alpha", "beta", "gamma", "photo_mode", "weather_control", "better_hud"})
                config.UpdateModEnabled(id, true);
        }
    } cleanup{previousPath};

    // 1. 持久化往返：[Mods] 小节写入 0/1，恢复宿主默认值不清除，重新加载后保持。
    // 1. Persistence round trip: the [Mods] section stores 0/1, host defaults keep it and a reload restores it.
    config.SetPath(iniPath.wstring());
    const auto defaults = config.Load();
    ENABLE_CHECK(defaults.mod_enabled.empty() && config.IsModEnabled("alpha"));
    config.UpdateModEnabled("alpha", false);
    config.UpdateModEnabled("beta", true);
    ENABLE_CHECK(config.SaveNow());
    {
        std::ifstream file(iniPath, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        ENABLE_CHECK(text.find("[Mods]") != std::string::npos && text.find("alpha=0") != std::string::npos &&
            text.find("beta=1") != std::string::npos && text.find("[Localization]") != std::string::npos);
    }
    config.ResetDefaults();
    ENABLE_CHECK(!config.IsModEnabled("alpha") && config.IsModEnabled("beta"));
    config.UpdateModEnabled("alpha", true);
    const auto reloaded = config.Load();
    ENABLE_CHECK(reloaded.mod_enabled.size() == 2 && !reloaded.mod_enabled.at("alpha") && reloaded.mod_enabled.at("beta"));
    ENABLE_CHECK(!config.IsModEnabled("alpha") && config.IsModEnabled("beta") && config.IsModEnabled("gamma"));

    // 2. 注册时应用保存的选择；未注册 ID 返回保存的选择；宿主不可禁用；参数无效返回 -1。
    // 2. Registration applies the stored choice; unregistered IDs report it; the host cannot be disabled; invalid input returns -1.
    ENABLE_CHECK(CrimsonModMenu_IsModEnabled("alpha") == 0 && CrimsonModMenu_IsModEnabled("unknown_mod") == 1);
    ENABLE_CHECK(CrimsonModMenu_IsModEnabled(nullptr) == -1 && CrimsonModMenu_IsModEnabled("") == -1 &&
        CrimsonModMenu_IsModEnabled("bad id") == -1);
    ENABLE_CHECK(RegisterNamed("CDModMenu", "Crimson Mod Menu") && RegisterNamed("alpha", "Alpha") && RegisterNamed("beta", "Beta"));
    ENABLE_CHECK(!registry.IsModEnabled("alpha") && registry.IsModEnabled("beta"));
    ENABLE_CHECK(!registry.SetModEnabled("CDModMenu", false) && registry.IsModEnabled("CDModMenu"));
    ENABLE_CHECK(!registry.SetModEnabled("missing", false) && config.IsModEnabled("missing"));
    crimson::Client client;
    ENABLE_CHECK(client.Connect() && client.HasEnableSwitch());
    crimson::Mod alpha(client, "alpha"), beta(client, "beta");
    ENABLE_CHECK(!alpha.IsEnabled() && beta.IsEnabled());

    // 3. 监听：无效标志与未注册模组被拒绝；每次实际变化恰好调用一次，重复设置不调用。
    // 3. Listener: invalid flags and unregistered mods are rejected; each actual change calls it exactly once, repeats do not.
    EnableEvents alphaEvents, betaEvents;
    ENABLE_CHECK(!CrimsonModMenu_SetEnabledListener("missing", &RecordEnabled, &alphaEvents, 0));
    ENABLE_CHECK(!CrimsonModMenu_SetEnabledListener("alpha", &RecordEnabled, &alphaEvents, 2));
    ENABLE_CHECK(!CrimsonModMenu_SetEnabledListener(nullptr, &RecordEnabled, &alphaEvents, 0));
    ENABLE_CHECK(alpha.SetEnabledListener(&RecordEnabled, &alphaEvents));
    ENABLE_CHECK(registry.SetModEnabled("alpha", false) && alphaEvents.calls == 0);
    ENABLE_CHECK(registry.SetModEnabled("alpha", true) && alphaEvents.calls == 1 && alphaEvents.last == 1);
    ENABLE_CHECK(registry.SetModEnabled("alpha", true) && alphaEvents.calls == 1);
    ENABLE_CHECK(config.IsModEnabled("alpha") && alpha.IsEnabled());
    // 同名重注册保留监听，并重新应用保存的选择。
    // Re-registering the same ID keeps the listener and reapplies the stored choice.
    ENABLE_CHECK(RegisterNamed("alpha", "Alpha"));
    ENABLE_CHECK(registry.SetModEnabled("alpha", false) && alphaEvents.calls == 2 && alphaEvents.last == 0);
    ENABLE_CHECK(!alpha.IsEnabled() && !config.IsModEnabled("alpha"));

    // 4. 禁用模组的叠加层不绘制，图层自身状态保持；热键不触发且重新启用后须重新按下。
    // 4. A disabled mod's overlay is not drawn while the layer state is kept; hotkeys do not fire and need a fresh press after re-enabling.
    int alphaDraws = 0, betaDraws = 0, alphaKeys = 0;
    CrimsonOverlayLayer layer{};
    layer.fields = CRIMSON_OVERLAY_ALL;
    layer.on_render = &CountDraw;
    layer.enabled = 1;
    layer.user_data = &alphaDraws;
    ENABLE_CHECK(alpha.SetOverlay("hud", &layer));
    ENABLE_CHECK(!registry.HasEnabledOverlayLayers());
    registry.RenderOverlayLayers({});
    ENABLE_CHECK(alphaDraws == 0 && registry.OverlayState("alpha", "hud") == 2);
    layer.user_data = &betaDraws;
    ENABLE_CHECK(beta.SetOverlay("hud", &layer));
    ENABLE_CHECK(registry.HasEnabledOverlayLayers());
    registry.RenderOverlayLayers({});
    ENABLE_CHECK(alphaDraws == 0 && betaDraws == 1);
    ENABLE_CHECK(alpha.ListenHotkey("toggle", "F7", &RecordHotkey, &alphaKeys));
    HotkeyInputSnapshot keys;
    keys.foreground = true;
    auto sample = [&] { registry.DispatchHotkeys(keys); };
    auto release = [&] { keys.keys.fill(false); sample(); };
    release(); keys.keys[VK_F7] = true; sample(); sample();
    ENABLE_CHECK(alphaKeys == 0);
    ENABLE_CHECK(registry.SetModEnabled("alpha", true) && alphaEvents.calls == 3 && alphaEvents.last == 1);
    sample();
    ENABLE_CHECK(alphaKeys == 0);
    release(); keys.keys[VK_F7] = true; sample();
    ENABLE_CHECK(alphaKeys == 1);
    registry.RenderOverlayLayers({});
    ENABLE_CHECK(alphaDraws == 1 && betaDraws == 2);

    // 5. 禁用会关闭模组的自定义页面并取消其弹窗；禁用期间不能打开页面或显示弹窗。
    // 5. Disabling closes the mod's custom page and cancels its dialogs; while disabled it cannot open pages or show dialogs.
    CrimsonModCustomPageCallbacks page{};
    page.on_render = [](const char*, const CrimsonCustomRenderContext*, void*) {};
    ENABLE_CHECK(registry.OpenCustomPage("alpha", "page", &page, nullptr) && registry.GetActiveCustomPage().active);
    int dialogResult = -1;
    CrimsonDialogOptions dialog{};
    dialog.message = "Question";
    dialog.on_result = [](CrimsonDialogHandle, CrimsonDialogResult result, void* user) { *static_cast<int*>(user) = result; };
    dialog.user_data = &dialogResult;
    ENABLE_CHECK(registry.ShowDialog("alpha", dialog) != 0);
    ENABLE_CHECK(registry.SetModEnabled("alpha", false) && alphaEvents.calls == 4 && alphaEvents.last == 0);
    ENABLE_CHECK(!registry.GetActiveCustomPage().active && !registry.GetActiveDialog());
    registry.DispatchDialogResults();
    ENABLE_CHECK(dialogResult == CRIMSON_DIALOG_CANCELLED);
    ENABLE_CHECK(!registry.OpenCustomPage("alpha", "page", &page, nullptr) && registry.ShowDialog("alpha", dialog) == 0);
    release(); keys.keys[VK_F7] = true; sample();
    ENABLE_CHECK(alphaKeys == 1);

    // 6. 需要重启的模组：切换只保存选择并排队一条重启提示，生效状态与监听均不变。
    // 6. Restart-required mods: toggling only stores the choice and queues one restart notice; effective state and listener stay unchanged.
    ENABLE_CHECK(beta.SetEnabledListener(&RecordEnabled, &betaEvents, CRIMSON_MOD_ENABLE_REQUIRES_RESTART));
    ENABLE_CHECK(registry.SetModEnabled("beta", false));
    ENABLE_CHECK(betaEvents.calls == 0 && registry.IsModEnabled("beta") && !config.IsModEnabled("beta"));
    auto notice = registry.GetActiveDialog();
    ENABLE_CHECK(notice && notice->restart_notice && !notice->on_result && notice->mod_id == "beta" &&
        notice->message.find("Beta") != std::string::npos &&
        notice->message.find(I18nManager::Instance().GetText("cmm_restart_mod_toggle")) != std::string::npos);
    ENABLE_CHECK(registry.SetModEnabled("beta", true) && registry.SetModEnabled("beta", false));
    ENABLE_CHECK(registry.GetActiveDialog()->handle == notice->handle && betaEvents.calls == 0);
    ENABLE_CHECK(registry.CompleteDialog(notice->handle, CRIMSON_DIALOG_YES));
    registry.DispatchDialogResults();
    ENABLE_CHECK(!registry.GetActiveDialog());
    registry.RenderOverlayLayers({});
    ENABLE_CHECK(betaDraws == 3);
    // 重启后重新注册即采用保存的选择。
    // Registering again after a restart adopts the stored choice.
    ENABLE_CHECK(TestApi().unregister_mod("beta") && RegisterNamed("beta", "Beta"));
    ENABLE_CHECK(!registry.IsModEnabled("beta") && !beta.IsEnabled());
    ENABLE_CHECK(registry.SetModEnabled("beta", true) && registry.IsModEnabled("beta") && betaEvents.calls == 0);
    ENABLE_CHECK(beta.SetEnabledListener(&RecordEnabled, &betaEvents, CRIMSON_MOD_ENABLE_REQUIRES_RESTART));

    // 7. 配置加载晚于注册时补应用保存的选择，并通知一次。
    // 7. Stored choices are applied once to mods registered before the config loaded, with a single notification.
    EnableEvents gammaEvents;
    ENABLE_CHECK(RegisterNamed("gamma", "Gamma") && registry.IsModEnabled("gamma"));
    ENABLE_CHECK(CrimsonModMenu_SetEnabledListener("gamma", &RecordEnabled, &gammaEvents, 0));
    config.UpdateModEnabled("gamma", false);
    registry.ApplyStoredModEnabledStates();
    registry.ApplyStoredModEnabledStates();
    ENABLE_CHECK(!registry.IsModEnabled("gamma") && gammaEvents.calls == 1 && gammaEvents.last == 0);
    ENABLE_CHECK(TestApi().unregister_mod("gamma"));

    // 8. 模组列表：禁用行变暗并带徽章，不能进入设置页；R / 按键提示点击切换，标签随状态变化。
    // 8. Mod list: the disabled row is dimmed with a badge and cannot open its settings; R or a key guide click toggles it, with the label following the state.
    input.SetMenuOpen(true);
    input.SetActiveDevice(InputDevice::KeyboardMouse);
    UiController controller;
    auto& model = controller.TestModel();
    model.Rebuild("eng");
    const auto alphaRow = RowOf(model, "alpha");
    ENABLE_CHECK(alphaRow != SIZE_MAX && model.rows[alphaRow].mod_disabled && !model.rows[alphaRow].mod_restart_pending);
    ENABLE_CHECK(!model.rows[RowOf(model, "beta")].mod_disabled);
    model.selectedRowIndex = alphaRow;
    ModEnablerTestAccess::Layout(controller);
    auto toggleGuide = [&] {
        return std::find_if(model.keyguides.begin(), model.keyguides.end(), [](const auto& k) { return k.action == OverlayAction::ResetDefault; });
    };
    // 文案随当前语言，按同一语言表比较。
    // Texts follow the active language, so compare against the same table.
    const auto text = [](const char* key) { return I18nManager::Instance().GetText(key); };
    ENABLE_CHECK(toggleGuide() != model.keyguides.end() && toggleGuide()->label == Utf8ToWide(text("cmm_key_mod_enable")) &&
        toggleGuide()->holdMs == 0);
    ModEnablerTestAccess::Input(controller, {OverlayAction::Activate});
    ENABLE_CHECK(!model.inDetail && model.statusBanner == text("cmm_status_mod_disabled_open"));
    // 直接置于禁用模组的详情态也会退回列表。
    // Forcing the detail view of a disabled mod also falls back to the list.
    model.inDetail = true; model.activeModId = "alpha";
    model.Rebuild("eng");
    ENABLE_CHECK(!model.inDetail && model.activeModId.empty());
    model.selectedRowIndex = RowOf(model, "alpha");
    // 真实按键链路：R 在列表中产生切换动作。
    // Real key path: R produces the toggle action in the list.
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'R', 0);
    auto actions = input.ConsumePendingActions();
    input.HandleWin32Message(nullptr, WM_KEYUP, 'R', 0);
    ENABLE_CHECK(std::count(actions.begin(), actions.end(), OverlayAction::ResetDefault) == 1);
    ModEnablerTestAccess::Input(controller, actions);
    ENABLE_CHECK(registry.IsModEnabled("alpha") && alphaEvents.calls == 5 && model.statusBanner == text("cmm_status_mod_enabled"));
    model.Rebuild("eng");
    ENABLE_CHECK(!model.rows[RowOf(model, "alpha")].mod_disabled);
    model.selectedRowIndex = RowOf(model, "alpha");
    ModEnablerTestAccess::Layout(controller);
    ENABLE_CHECK(toggleGuide() != model.keyguides.end() && toggleGuide()->label == Utf8ToWide(text("cmm_key_mod_disable")));
    const auto bounds = toggleGuide()->bounds;
    MouseState click{};
    click.valid = click.leftClicked = true;
    click.x = (bounds.left + bounds.right) * 0.5f;
    click.y = (bounds.top + bounds.bottom) * 0.5f;
    ModEnablerTestAccess::Input(controller, {}, click);
    ENABLE_CHECK(!registry.IsModEnabled("alpha") && alphaEvents.calls == 6 && model.statusBanner == text("cmm_status_mod_disabled"));
    // 宿主行没有切换提示，切换动作也不改变其状态。
    // The host row has no toggle guide and the toggle action leaves it unchanged.
    model.Rebuild("eng");
    model.selectedRowIndex = RowOf(model, "CDModMenu");
    ModEnablerTestAccess::Layout(controller);
    ENABLE_CHECK(toggleGuide() == model.keyguides.end());
    ModEnablerTestAccess::Input(controller, {OverlayAction::ResetDefault});
    ENABLE_CHECK(registry.IsModEnabled("CDModMenu"));
    // 需要重启的模组在列表中显示待重启徽章，并弹出重启提示而非横幅。
    // A restart-required mod shows the pending-restart badge in the list and raises the restart notice instead of a banner.
    model.statusBanner.clear();
    model.selectedRowIndex = RowOf(model, "beta");
    ModEnablerTestAccess::Input(controller, {OverlayAction::ResetDefault});
    ENABLE_CHECK(registry.IsModEnabled("beta") && !config.IsModEnabled("beta") && model.statusBanner.empty());
    ENABLE_CHECK(registry.GetActiveDialog() && registry.GetActiveDialog()->restart_notice);
    model.Rebuild("eng");
    ENABLE_CHECK(model.rows[RowOf(model, "beta")].mod_restart_pending && !model.rows[RowOf(model, "beta")].mod_disabled);
    registry.CompleteDialog(registry.GetActiveDialog()->handle, CRIMSON_DIALOG_YES);
    registry.DispatchDialogResults();

    const auto& i18n = I18nManager::Instance();
    ENABLE_CHECK(i18n.GetTextForLanguage("zho-cn", "cmm_mod_badge_disabled") == "已禁用");
    ENABLE_CHECK(i18n.GetTextForLanguage("zho-cn", "cmm_key_mod_enable") == "启用");
    ENABLE_CHECK(i18n.GetTextForLanguage("ger", "cmm_mod_badge_restart") == "Wirksam nach Neustart");

    // 9. 可选目检：CMM_DUMP_MOD_ENABLER=<png> 时渲染真实模组列表（一个禁用、一个待重启）。
    // 9. Optional visual check: with CMM_DUMP_MOD_ENABLER=<png>, render the real mod list (one disabled, one pending restart).
    if (const char* dump = std::getenv("CMM_DUMP_MOD_ENABLER")) {
        using Microsoft::WRL::ComPtr;
        registry.Clear();
        ENABLE_CHECK(RegisterNamed("CDModMenu", "Crimson Mod Menu", "1.0.0", "dofo7777"));
        ENABLE_CHECK(RegisterNamed("photo_mode", "Photo Mode", "2.1.0", "Lens"));
        ENABLE_CHECK(RegisterNamed("weather_control", "Weather Control", "0.9.4", "Skywatch"));
        ENABLE_CHECK(RegisterNamed("better_hud", "Better HUD", "1.3.2", "Pixel"));
        ENABLE_CHECK(CrimsonModMenu_SetEnabledListener("better_hud", nullptr, nullptr, CRIMSON_MOD_ENABLE_REQUIRES_RESTART));
        ENABLE_CHECK(registry.SetModEnabled("weather_control", false) && registry.SetModEnabled("better_hud", false));
        registry.ClearDialogs();
        ENABLE_CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
        struct ComScope { ~ComScope() { CoUninitialize(); } } comScope;
        ComPtr<IWICImagingFactory> wic;
        ComPtr<IWICBitmap> bitmap;
        ComPtr<ID2D1Factory> factory;
        ComPtr<ID2D1RenderTarget> target;
        ComPtr<IDWriteFactory> dwrite;
        ENABLE_CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))));
        ENABLE_CHECK(SUCCEEDED(wic->CreateBitmap(1920, 1080, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)));
        ENABLE_CHECK(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())));
        const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        ENABLE_CHECK(SUCCEEDED(factory->CreateWicBitmapRenderTarget(bitmap.Get(), props, &target)));
        ENABLE_CHECK(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))));
        // 截图固定使用英文，与系统语言无关。
        // The screenshot always uses English regardless of the system language.
        const auto previousLanguage = I18nManager::Instance().GetActiveLanguage();
        I18nManager::Instance().SetActiveLanguage("eng");
        {
            UiController view;
            ENABLE_CHECK(view.Initialize(target.Get(), dwrite.Get(), GetModuleHandleW(nullptr)));
            view.NotifyOpened();
            auto& viewModel = view.TestModel();
            viewModel.Rebuild("eng");
            const auto focus = RowOf(viewModel, "weather_control");
            ENABLE_CHECK(focus != SIZE_MAX);
            for (int frame = 0; frame < 40; ++frame) {
                viewModel.selectedRowIndex = focus;
                viewModel.fadeProgress = 1;
                viewModel.fadeLastTick = GetTickCount64() - 16;
                target->BeginDraw();
                target->Clear(D2D1::ColorF(0.07f, 0.075f, 0.08f, 1));
                ENABLE_CHECK(view.RenderFrame(target.Get(), 1920, 1080, I18nManager::Instance().GetActiveLanguage()));
                ENABLE_CHECK(SUCCEEDED(target->EndDraw()));
                Sleep(10);
            }
            const std::filesystem::path filename(dump);
            if (filename.has_parent_path()) std::filesystem::create_directories(filename.parent_path(), ec);
            ComPtr<IWICStream> stream;
            ComPtr<IWICBitmapEncoder> encoder;
            ComPtr<IWICBitmapFrameEncode> frame;
            ENABLE_CHECK(SUCCEEDED(wic->CreateStream(&stream)));
            ENABLE_CHECK(SUCCEEDED(stream->InitializeFromFilename(filename.c_str(), GENERIC_WRITE)));
            ENABLE_CHECK(SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)));
            ENABLE_CHECK(SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)));
            ENABLE_CHECK(SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)));
            ENABLE_CHECK(SUCCEEDED(frame->Initialize(nullptr)));
            ENABLE_CHECK(SUCCEEDED(frame->WriteSource(bitmap.Get(), nullptr)));
            ENABLE_CHECK(SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit()));
            std::printf("[INFO] mod enabler frame written to %s\n", dump);
        }
        OverlayAssets::Instance().ReleaseResources();
        I18nManager::Instance().SetActiveLanguage(previousLanguage);
    }
    std::filesystem::remove(iniPath, ec);
    std::printf("[PASS] TestModEnabler\n");
    return 0;
#undef ENABLE_CHECK
}
