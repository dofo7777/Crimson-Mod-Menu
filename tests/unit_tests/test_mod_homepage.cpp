#include "overlay/ui/cmm_ui_controller.h"
#include "overlay/cmm_key_icons.h"
#include "bridge/cmm_i18n.h"
#include "core/cmm_browser_launcher.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <memory>
#include <objbase.h>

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

struct BrowserProbe {
    HANDLE entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::atomic<unsigned> calls{0};
    std::atomic<bool> timedOut{false};
    DWORD thread = 0;
    DWORD flags = 0;
    HWND owner = nullptr;
    HRESULT apartmentResult = E_FAIL;
    APTTYPE apartment = APTTYPE_CURRENT;
    std::wstring url;
    std::wstring verb;
    int show = 0;
    bool fail = false;

    ~BrowserProbe() {
        SetEvent(release);
        const auto start = GetTickCount64();
        while (cmm::IsBrowserLaunchPendingForTests() && GetTickCount64() - start < 10000) Sleep(1);
        cmm::SetBrowserShellExecuteForTests(nullptr);
        CloseHandle(entered);
        CloseHandle(release);
    }
};
BrowserProbe* browserProbe = nullptr;

BOOL WINAPI ProbeShellExecute(SHELLEXECUTEINFOW* request) {
    auto& probe = *browserProbe;
    ++probe.calls;
    probe.thread = GetCurrentThreadId();
    probe.flags = request->fMask;
    probe.owner = request->hwnd;
    probe.verb = request->lpVerb;
    probe.show = request->nShow;
    APTTYPEQUALIFIER qualifier{};
    probe.apartmentResult = CoGetApartmentType(&probe.apartment, &qualifier);
    SetEvent(probe.entered);
    // 五秒逃生期限防止错误地恢复同步启动时把测试本身卡死。
    // A five-second escape deadline keeps a synchronous-launch regression from hanging the test itself.
    if (WaitForSingleObject(probe.release, 5000) != WAIT_OBJECT_0) probe.timedOut.store(true);
    // 在调用方释放菜单及回调数据后再读取网址，验证请求拥有自己的字符串。
    // Read the URL after the caller releases the menu and callback data to verify request-owned string storage.
    probe.url = request->lpFile;
    if (probe.fail) { SetLastError(ERROR_NO_ASSOCIATION); return FALSE; }
    return TRUE;
}

bool AwaitBrowserIdle() {
    const auto start = GetTickCount64();
    while (cmm::IsBrowserLaunchPendingForTests()) {
        if (GetTickCount64() - start >= 3000) return false;
        Sleep(1);
    }
    return true;
}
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
    auto add = [&](const char* id, HomepageData& data, bool homepageTab = true) {
        CrimsonModRegistration reg{};
        reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
        reg.struct_size = sizeof(reg);
        reg.mod_id = id;
        reg.has_homepage = homepageTab ? 1 : 0;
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
    HOME_CHECK(I18nManager::Instance().GetTextForLanguage("zho-cn", "cmm_key_open_homepage") == "模组主页");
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

    // 只提供外部链接时仍显示入口，但不插入简介页签。
    // A link-only registration still exposes the action without inserting an introduction tab.
    HOME_CHECK(add("linked", linked, false));
    HOME_CHECK(registry.GetModHomepageUrl("linked", "eng") == "HTTPS://example.com/mod?q=1&lang=en");
    const auto linkOnlyMods = registry.GetModsSnapshot();
    const auto linkOnly = std::find_if(linkOnlyMods.begin(), linkOnlyMods.end(), [](const auto& mod) { return mod.mod_id == "linked"; });
    HOME_CHECK(linkOnly != linkOnlyMods.end() && linkOnly->tabs.empty());
    HOME_CHECK(registry.UnregisterMod("linked"));

    // 经过真实 H 输入链路阻塞系统启动，验证菜单继续导航且资源销毁无需等待浏览器。
    // Block shell dispatch through the real H input path and verify menu navigation and resource teardown continue without waiting.
    {
        BrowserProbe probe;
        HOME_CHECK(probe.entered && probe.release);
        browserProbe = &probe;
        SetBrowserShellExecuteForTests(ProbeShellExecute);
        HOME_CHECK(!OpenBrowserAsync(L"") && !IsBrowserLaunchPendingForTests());
        std::string ownedUrl = "https://example.org/" + std::string(256, 'x') + "?language=zho-cn&name=\xe6\xb5\x8b\xe8\xaf\x95";
        const auto expectedUrl = Utf8ToWide(ownedUrl);
        linked.url = ownedUrl.c_str();
        HOME_CHECK(add("linked", linked));
        auto asyncController = std::make_unique<UiController>();
        asyncController->TestModel().inDetail = true;
        asyncController->TestModel().activeModId = "linked";
        asyncController->TestModel().Rebuild("eng");
        input.SetActiveDevice(InputDevice::KeyboardMouse);
        input.HandleWin32Message(nullptr, WM_KEYDOWN, 'H', 0);
        actions = input.ConsumePendingActions();
        HOME_CHECK(std::count(actions.begin(), actions.end(), OverlayAction::OpenModHomepage) == 1);
        const auto start = GetTickCount64();
        ModHomepageTestAccess::Input(*asyncController, actions);
        HOME_CHECK(GetTickCount64() - start < 1000);
        HOME_CHECK(WaitForSingleObject(probe.entered, 3000) == WAIT_OBJECT_0);
        HOME_CHECK(probe.thread != GetCurrentThreadId() && IsBrowserLaunchPendingForTests());
        // 进程中的首个 STA 会报告 MAINSTA，两者均满足 Shell 的单线程单元要求。
        // The first STA in the process reports MAINSTA; both satisfy Shell's single-threaded apartment requirement.
        HOME_CHECK(SUCCEEDED(probe.apartmentResult) && (probe.apartment == APTTYPE_STA || probe.apartment == APTTYPE_MAINSTA));
        HOME_CHECK(probe.owner == nullptr && probe.verb == L"open" && probe.show == SW_SHOWNORMAL);
        HOME_CHECK((probe.flags & SEE_MASK_NOASYNC) && (probe.flags & SEE_MASK_FLAG_NO_UI));
        HOME_CHECK(!(probe.flags & SEE_MASK_ASYNCOK));
        ModHomepageTestAccess::Input(*asyncController, {OverlayAction::OpenModHomepage});
        HOME_CHECK(probe.calls.load() == 1);
        ModHomepageTestAccess::Input(*asyncController, {OverlayAction::BackOrClose});
        HOME_CHECK(!asyncController->TestModel().inDetail);
        const auto teardownStart = GetTickCount64();
        asyncController.reset();
        HOME_CHECK(GetTickCount64() - teardownStart < 1000 && IsBrowserLaunchPendingForTests());
        HOME_CHECK(registry.UnregisterMod("linked"));
        ownedUrl.assign(2048, 'z');
        linked.url = nullptr;
        SetEvent(probe.release);
        HOME_CHECK(AwaitBrowserIdle() && !probe.timedOut.load() && probe.url == expectedUrl);

        // 失败必须释放忙碌状态，下一次请求仍可正常提交。
        // Failure must release the busy state so a subsequent request can still be submitted.
        probe.fail = true;
        HOME_CHECK(OpenBrowserAsync(L"https://example.org/failure"));
        HOME_CHECK(AwaitBrowserIdle() && probe.calls.load() == 2 && probe.url == L"https://example.org/failure");
        probe.fail = false;
        HOME_CHECK(OpenBrowserAsync(L"https://example.org/retry"));
        HOME_CHECK(AwaitBrowserIdle() && probe.calls.load() == 3 && probe.url == L"https://example.org/retry");
        input.HandleWin32Message(nullptr, WM_KEYUP, 'H', 0);
    }
    std::printf("[PASS] TestModHomepage\n");
    return 0;
#undef HOME_CHECK
}
