#include "overlay/ui/cmm_ui_controller.h"
#include "overlay/cmm_key_icons.h"
#include "bridge/cmm_i18n.h"
#include <algorithm>
#include <cstdio>

namespace cmm::ui {
struct ModHomepageTestAccess {
    static void Layout(UiController& c, InputDevice device = InputDevice::KeyboardMouse) {
        c.ComputeLayout(ComputeViewportMetrics(1920, 1080), device, "eng");
    }
    static void Input(UiController& c, const std::vector<OverlayAction>& actions, MouseState mouse = {}) {
        c.ProcessInputs(ComputeViewportMetrics(1920, 1080), actions, mouse, "eng");
    }
    static void Launcher(UiController& c, void (*launch)(const std::wstring&)) { c.m_openHomepageForTests = launch; }
};
}

namespace {
struct HomepageData {
    const char* url = nullptr;
    int calls = 0;
    bool success = true;
};
int Homepage(const char*, CrimsonModHomepage* page, void* data) {
    auto& value = *static_cast<HomepageData*>(data);
    ++value.calls;
    page->title = "Homepage";
    page->url = value.url;
    return value.success;
}
std::vector<std::wstring> opened;
void RecordOpen(const std::wstring& url) { opened.push_back(url); }
}

// 验证真实主页回调、输入路由与焦点切换，系统启动用记录器替代以免测试打开浏览器。
// Exercise real homepage callbacks, input routing and focus changes, replacing shell launch with a recorder.
int TestModHomepage() {
    using namespace cmm;
    using namespace cmm::ui;
#define HOME_CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "Homepage check failed at %d: %s\n", __LINE__, #condition); return 1; } } while (false)
    auto& registry = ModRegistry::Instance();
    auto& input = OverlayInput::Instance();
    registry.Clear();
    input.Reset();
    input.SetTextEditing(false, false);
    input.SetMenuOpen(true);
    struct Cleanup {
        ~Cleanup() {
            ModRegistry::Instance().Clear();
            auto& input = OverlayInput::Instance();
            input.SetVirtualGamepadState({});
            input.CancelKeybindCapture();
            input.SetTextEditing(false, false);
            input.SetMenuOpen(false);
            input.Reset();
        }
    } cleanup;
    HomepageData linked{"  HTTPS://example.com/mod?q=1&lang=en  "}, empty, invalid{"file:///C:/example.exe"}, failed{"https://example.org", 0, false};
    auto add = [&](const char* id, HomepageData& data) {
        CrimsonModRegistration reg{};
        reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
        reg.struct_size = sizeof(reg);
        reg.mod_id = id;
        reg.has_homepage = 1;
        reg.get_homepage = Homepage;
        reg.user_data = &data;
        return registry.RegisterMod(&reg);
    };
    HOME_CHECK(add("linked", linked) && add("empty", empty) && add("invalid", invalid) && add("failed", failed));
    HOME_CHECK(registry.GetModHomepageUrl("failed", "eng").empty());
    HOME_CHECK(registry.GetModHomepageUrl("failed", "eng").empty() && failed.calls == 1);
    for (const auto* value : {"", "http://", "https:///missing", "https://example.org/a\nb", "javascript:alert(1)", "C:\\mod.exe"}) {
        invalid.url = value;
        HOME_CHECK(add("invalid", invalid));
        HOME_CHECK(registry.GetModHomepageUrl("invalid", "eng").empty());
    }
    UiController controller;
    ModHomepageTestAccess::Launcher(controller, RecordOpen);
    auto& model = controller.TestModel();
    model.Rebuild("eng");
    HOME_CHECK(linked.calls == 0);
    ModHomepageTestAccess::Layout(controller);
    auto guide = [&]() {
        return std::find_if(model.keyguides.begin(), model.keyguides.end(), [](const auto& key) {
            return key.action == OverlayAction::OpenModHomepage;
        });
    };
    HOME_CHECK(guide() != model.keyguides.end() && linked.calls == 1);
    HOME_CHECK(guide()->iconAtlas == AtlasId::Keyguide01 && guide()->iconSrc.left == KeyIconRectForVK('H').x);
    ModHomepageTestAccess::Layout(controller);
    HOME_CHECK(linked.calls == 1);
    HOME_CHECK(I18nManager::Instance().GetTextForLanguage("zho-cn", "cmm_key_open_homepage") == "浏览器打开");
    opened.clear();
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'H', 0);
    auto actions = input.ConsumePendingActions();
    HOME_CHECK(std::count(actions.begin(), actions.end(), OverlayAction::OpenModHomepage) == 1);
    ModHomepageTestAccess::Input(controller, actions);
    HOME_CHECK(opened.size() == 1 && opened.back() == L"HTTPS://example.com/mod?q=1&lang=en");
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'H', LPARAM{1} << 30);
    HOME_CHECK(input.ConsumePendingActions().empty());
    input.HandleWin32Message(nullptr, WM_KEYUP, 'H', 0);
    const auto bounds = guide()->bounds;
    MouseState click{};
    click.valid = click.leftClicked = true;
    click.x = (bounds.left + bounds.right) * .5f;
    click.y = (bounds.top + bounds.bottom) * .5f;
    ModHomepageTestAccess::Input(controller, {}, click);
    HOME_CHECK(opened.size() == 2);
    XINPUT_GAMEPAD pad{};
    pad.wButtons = XINPUT_GAMEPAD_LEFT_THUMB;
    input.SetVirtualGamepadState(pad);
    actions = input.ConsumePendingActions();
    HOME_CHECK(std::count(actions.begin(), actions.end(), OverlayAction::OpenModHomepage) == 1);
    ModHomepageTestAccess::Layout(controller, InputDevice::Gamepad);
    HOME_CHECK(guide()->iconAtlas == AtlasId::Keyguide00 && guide()->iconSrc.left == PadIconRectForBit(6).x);
    ModHomepageTestAccess::Input(controller, actions);
    HOME_CHECK(opened.size() == 3);
    input.SetVirtualGamepadState(pad);
    HOME_CHECK(input.ConsumePendingActions().empty());
    input.SetVirtualGamepadState({});
    for (std::size_t row : {1u, 2u, 3u}) {
        model.selectedRowIndex = row;
        ModHomepageTestAccess::Layout(controller);
        HOME_CHECK(guide() == model.keyguides.end());
        ModHomepageTestAccess::Input(controller, {OverlayAction::OpenModHomepage});
        HOME_CHECK(opened.size() == 3);
    }
    model.inDetail = true;
    model.activeModId = "linked";
    model.Rebuild("eng");
    ModHomepageTestAccess::Layout(controller);
    HOME_CHECK(guide() != model.keyguides.end());
    ModHomepageTestAccess::Input(controller, {OverlayAction::OpenModHomepage});
    HOME_CHECK(opened.size() == 4);
    // 文本输入和按键录制保留 H 的原本含义，底层主页快捷键不得穿透。
    // Text entry and binding capture retain the meaning of H without leaking a homepage shortcut.
    model.isEditingText = true;
    model.editingRowIndex = SIZE_MAX;
    input.SetTextEditing(true, false);
    input.HandleWin32Message(nullptr, WM_KEYDOWN, 'H', 0);
    input.HandleWin32Message(nullptr, WM_CHAR, 'h', 0);
    HOME_CHECK(input.ConsumePendingActions().empty());
    ModHomepageTestAccess::Input(controller, {OverlayAction::OpenModHomepage});
    HOME_CHECK(opened.size() == 4 && model.Editor().text == "h");
    model.isEditingText = false;
    input.SetTextEditing(false, false);
    model.capturingRowIndex = 0;
    ModHomepageTestAccess::Input(controller, {OverlayAction::OpenModHomepage});
    HOME_CHECK(opened.size() == 4);
    model.capturingRowIndex = SIZE_MAX;
    model.confirmModal.active = true;
    ModHomepageTestAccess::Layout(controller);
    HOME_CHECK(guide() == model.keyguides.end());
    ModHomepageTestAccess::Input(controller, {OverlayAction::OpenModHomepage});
    HOME_CHECK(opened.size() == 4);
    model.confirmModal.active = false;
    model.fileBrowser.active = true;
    model.fileBrowser.currentDir = "C:\\";
    input.SetActiveDevice(InputDevice::KeyboardMouse);
    ModHomepageTestAccess::Input(controller, {OverlayAction::OpenModHomepage});
    HOME_CHECK(!model.fileBrowser.editingPath && opened.size() == 4);
    input.SetActiveDevice(InputDevice::Gamepad);
    ModHomepageTestAccess::Input(controller, {OverlayAction::OpenModHomepage});
    HOME_CHECK(model.fileBrowser.editingPath && opened.size() == 4);
    model.fileBrowser = {};
    model.isEditingText = false;
    input.SetTextEditing(false, false);
    model.inDetail = false;
    model.selectedRowIndex = 0;
    model.Rebuild("eng");
    HOME_CHECK(registry.UnregisterMod("linked"));
    ModHomepageTestAccess::Input(controller, {OverlayAction::OpenModHomepage});
    HOME_CHECK(opened.size() == 4);
    std::printf("[PASS] TestModHomepage\n");
    return 0;
#undef HOME_CHECK
}
