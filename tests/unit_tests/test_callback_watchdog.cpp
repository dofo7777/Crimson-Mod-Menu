// 验证仍在执行的回调超时、跨回调停用、线程亲和性与配置持久化。
// Verify timeouts during active calls, quarantine across callbacks, thread affinity and config persistence.
#include "core/cmm_callback_watchdog.h"
#include "core/cmm_config.h"
#include "mod_discovery/cmm_registry.h"
#include "crimson_mod_menu.hpp"

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>

#define WATCH_EXPECT(condition) do { if (!(condition)) { \
    std::printf("[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #condition); return 1; } } while (0)

namespace {
struct WatchdogFixture {
    std::uint32_t previousTimeout = cmm::GetCallbackTimeoutMs();
    WatchdogFixture() { cmm::ModRegistry::Instance().Clear(); cmm::SetCallbackTimeoutMs(100); }
    ~WatchdogFixture() {
        cmm::StopCallbackWatchdog();
        cmm::ModRegistry::Instance().Clear();
        cmm::SetCallbackTimeoutMs(previousTimeout);
    }
};

struct CallState {
    int calls = 0;
    DWORD thread = 0;
    DWORD delay = 0;
};

void Draw(const char*, const CrimsonOverlayRenderContext*, void* user) {
    auto& state = *static_cast<CallState*>(user);
    ++state.calls;
    state.thread = GetCurrentThreadId();
    if (state.delay) Sleep(state.delay);
}

bool Register(const char* id, CrimsonModRegistration reg = {}) {
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.struct_size = sizeof(reg);
    reg.mod_id = id;
    reg.fallback_name = id;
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

struct BlockedCall {
    std::atomic<bool> entered{false};
    std::atomic<bool> release{false};
    std::atomic<bool> returned{false};
    std::thread thread;
    ~BlockedCall() { release.store(true); if (thread.joinable()) thread.join(); }
};

template<class Predicate>
bool Await(Predicate predicate) {
    const auto start = GetTickCount64();
    while (!predicate()) {
        if (GetTickCount64() - start >= 3000) return false;
        Sleep(5);
    }
    return true;
}

void Spin(const char*, const CrimsonOverlayRenderContext*, void* user) {
    auto& state = *static_cast<BlockedCall*>(user);
    state.entered.store(true);
    // 测试自身保留五秒逃生期限，避免回归错误永久挂住整套测试。
    // Keep a five-second escape deadline in the test itself so regressions cannot hang the entire suite.
    const auto started = GetTickCount64();
    while (!state.release.load() && GetTickCount64() - started < 5000) YieldProcessor();
    state.returned.store(true);
}
}

int TestCallbackWatchdog() {
    WatchdogFixture fixture;
    auto& registry = cmm::ModRegistry::Instance();
    CallState healthy;
    WATCH_EXPECT(Register("watch_healthy") && Overlay("watch_healthy", Draw, &healthy));
    registry.RenderOverlayLayers({});
    WATCH_EXPECT(healthy.calls == 1 && healthy.thread == GetCurrentThreadId());
    WATCH_EXPECT(!cmm::AreModCallbacksDisabled("watch_healthy"));

    // 无后台计时器时也在返回处检查超时，并使同模组其他回调失效。
    // Even without a background timer, check elapsed time at return and block other callbacks of the same mod.
    CallState slow{0, 0, 140};
    int saves = 0;
    CrimsonModRegistration reg{};
    reg.user_data = &saves;
    reg.on_save_config = [](const CrimsonModConfigEntry*, std::uint32_t, void* user) { ++*static_cast<int*>(user); };
    WATCH_EXPECT(Register("watch_slow", reg) && Overlay("watch_slow", Draw, &slow));
    registry.RenderOverlayLayers({});
    WATCH_EXPECT(cmm::AreModCallbacksDisabled("watch_slow"));
    registry.RenderOverlayLayers({});
    WATCH_EXPECT(slow.calls == 1 && healthy.calls == 3);
    WATCH_EXPECT(!registry.SaveMod(1) && saves == 0);
    WATCH_EXPECT(registry.GetModsSnapshot()[1].has_unsaved_changes);
    WATCH_EXPECT(registry.UnregisterMod("watch_slow") && Register("watch_slow", reg));
    WATCH_EXPECT(!registry.SaveMod(1) && saves == 0);

    // 查询返回超时结果时丢弃数据，避免把迟到响应发布到菜单。
    // Discard a timed-out query result so late responses do not populate the menu.
    reg = {};
    reg.get_mod_info = [](const char*, CrimsonModInfo* info, void*) {
        Sleep(140);
        info->mod_name = "late response";
        return 1;
    };
    WATCH_EXPECT(Register("watch_query", reg));
    registry.EnsureModListInfoLoaded("eng");
    WATCH_EXPECT(cmm::AreModCallbacksDisabled("watch_query"));
    WATCH_EXPECT(registry.GetModsSnapshot()[2].mod_name != "late response");

    reg = {};
    reg.get_tabs = [](const char*, CrimsonModTabList*, void*) -> int {
        RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
        return 1;
    };
    WATCH_EXPECT(Register("watch_exception", reg));
    registry.EnsureModTabsLoaded(3, "eng");
    WATCH_EXPECT(!cmm::AreModCallbacksDisabled("watch_exception"));

    WATCH_EXPECT(Register("watch_dialog"));
    CrimsonDialogOptions options{};
    options.message = "timeout test";
    options.on_result = [](CrimsonDialogHandle, CrimsonDialogResult, void*) { Sleep(140); };
    const auto dialog = registry.ShowDialog("watch_dialog", options);
    WATCH_EXPECT(dialog && registry.CompleteDialog(dialog, CRIMSON_DIALOG_YES));
    registry.DispatchDialogResults();
    WATCH_EXPECT(cmm::AreModCallbacksDisabled("watch_dialog"));

    // 关闭监测允许慢调用，但已经停用的模组仍保持停用。
    // Disabling monitoring allows slow calls while previously quarantined mods remain blocked.
    cmm::SetCallbackTimeoutMs(0);
    CallState disabled{0, 0, 140};
    WATCH_EXPECT(Register("watch_off") && Overlay("watch_off", Draw, &disabled));
    registry.RenderOverlayLayers({});
    WATCH_EXPECT(disabled.calls == 1 && !cmm::AreModCallbacksDisabled("watch_off"));
    WATCH_EXPECT(slow.calls == 1 && !registry.SaveMod(1));
    registry.Clear();
    cmm::SetCallbackTimeoutMs(100);

    reg = {};
    reg.on_save_config = [](const CrimsonModConfigEntry*, std::uint32_t, void*) { Sleep(140); };
    WATCH_EXPECT(Register("watch_save", reg));
    WATCH_EXPECT(!registry.SaveMod(0));
    WATCH_EXPECT(cmm::AreModCallbacksDisabled("watch_save") && registry.GetModsSnapshot()[0].has_unsaved_changes);

    WATCH_EXPECT(Register("watch_page"));
    int inputs = 0;
    CrimsonModCustomPageCallbacks callbacks{};
    callbacks.on_render = [](const char*, const CrimsonCustomRenderContext*, void*) { Sleep(140); };
    callbacks.on_input = [](const char*, const CrimsonCustomInputEvent*, void* user) {
        ++*static_cast<int*>(user);
        return 1;
    };
    WATCH_EXPECT(registry.OpenCustomPage("watch_page", "page", &callbacks, &inputs));
    registry.RenderCustomPage({});
    WATCH_EXPECT(cmm::AreModCallbacksDisabled("watch_page"));
    WATCH_EXPECT(!registry.DispatchCustomPageInput({}) && inputs == 0);
    WATCH_EXPECT(registry.CloseCustomPage("watch_page"));

    reg = {};
    reg.on_custom_row_input = [](const char*, const char*, const CrimsonCustomInputEvent*, void*) {
        Sleep(140);
        return 1;
    };
    WATCH_EXPECT(Register("watch_row", reg));
    WATCH_EXPECT(!registry.DispatchCustomRowInput("watch_row", "tab", "item", {}));
    WATCH_EXPECT(cmm::AreModCallbacksDisabled("watch_row"));
    registry.Clear();

    // 忙循环必须在尚未返回时被发现；停止监视器不依赖该循环结束。
    // Detect a busy loop before it returns; stopping monitoring must not depend on that loop finishing.
    WATCH_EXPECT(cmm::StartCallbackWatchdog());
    WATCH_EXPECT(cmm::StartCallbackWatchdog());
    BlockedCall blocked;
    WATCH_EXPECT(Register("watch_blocked") && Overlay("watch_blocked", Spin, &blocked));
    blocked.thread = std::thread([&] { registry.RenderOverlayLayers({}); });
    WATCH_EXPECT(Await([&] { return blocked.entered.load(); }));
    WATCH_EXPECT(Await([&] { return cmm::AreModCallbacksDisabled("watch_blocked"); }));
    WATCH_EXPECT(!blocked.returned.load());
    registry.RenderOverlayLayers({});
    WATCH_EXPECT(!blocked.returned.load());
    cmm::StopCallbackWatchdog();
    WATCH_EXPECT(!blocked.returned.load());
    blocked.release.store(true);
    blocked.thread.join();
    WATCH_EXPECT(blocked.returned.load());
    WATCH_EXPECT(cmm::StartCallbackWatchdog());
    cmm::StopCallbackWatchdog();

    // 同线程嵌套和跨线程并发各自维护记录，正常调用不会污染其他模组状态。
    // Nested calls and concurrent threads keep distinct records without contaminating healthy mods.
    {
        cmm::CallbackWatchScope outer("watch_nested", "outer", 0);
        cmm::CallbackWatchScope inner("watch_nested", "inner", 0);
        WATCH_EXPECT(outer && inner);
        WATCH_EXPECT(inner.Finish() && outer.Finish());
    }
    std::atomic<int> completed{0};
    auto invoke = [&] {
        for (int i = 0; i < 500; ++i) {
            cmm::CallbackWatchScope scope("watch_parallel", "parallel", 0);
            if (scope && scope.Finish()) ++completed;
        }
    };
    std::thread first(invoke), second(invoke);
    first.join();
    second.join();
    WATCH_EXPECT(completed == 1000 && !cmm::AreModCallbacksDisabled("watch_parallel"));
    std::printf("[PASS] TestCallbackWatchdog\n");
    return 0;
}

int TestCallbackTimeoutConfig() {
    auto& store = cmm::HostConfigStore::Instance();
    const auto oldPath = store.GetPath();
    wchar_t executable[MAX_PATH]{};
    GetModuleFileNameW(nullptr, executable, MAX_PATH);
    const auto path = std::filesystem::path(executable).parent_path() / "cmm_timeout_test.ini";
    struct Restore {
        cmm::HostConfigStore& store;
        std::wstring oldPath;
        std::filesystem::path path;
        ~Restore() {
            store.SetPath(oldPath);
            store.ResetDefaults();
            std::error_code error;
            std::filesystem::remove(path, error);
        }
    } restore{store, oldPath, path};
    store.SetPath(path.wstring());
    struct Case { const char* value; std::uint32_t expected; };
    const Case cases[] = {
        {"0", 0}, {"100", 100}, {" 3000 ", 3000}, {"60000", 60000},
        {"99", 2000}, {"60001", 2000}, {"-1", 2000}, {"100junk", 2000},
        {"4294967296", 2000}, {"", 2000}, {"abc", 2000}
    };
    for (const auto& test : cases) {
        { std::ofstream out(path); out << "[Safety]\nCallbackTimeoutMs=" << test.value << '\n'; }
        WATCH_EXPECT(store.Load().callback_timeout_ms == test.expected);
        WATCH_EXPECT(cmm::GetCallbackTimeoutMs() == test.expected);
        WATCH_EXPECT(store.SaveNow());
        WATCH_EXPECT(store.Load().callback_timeout_ms == test.expected);
    }
    { std::ofstream out(path); out << "[General]\nAutoSave=false\n"; }
    WATCH_EXPECT(store.Load().callback_timeout_ms == 2000);
    store.ResetDefaults();
    WATCH_EXPECT(cmm::GetCallbackTimeoutMs() == 2000);
    std::printf("[PASS] TestCallbackTimeoutConfig\n");
    return 0;
}
