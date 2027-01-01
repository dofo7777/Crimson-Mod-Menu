#include "overlay/hook/cmm_method_hook_pool.h"
#include "overlay/hook/cmm_dxgi_bootstrap.h"
#include <MinHook.h>
#include <cstdio>
#include <thread>

namespace {
using TestFn = HRESULT(STDMETHODCALLTYPE*)(int);
volatile int offsets[9]{1, 2, 3, 4, 5, 6, 7, 8, 9};
HANDLE entered = nullptr, resume = nullptr;
std::atomic<bool> block{false};

template<int Slot> __declspec(noinline) HRESULT STDMETHODCALLTYPE Target(int value) {
    return value + offsets[Slot];
}

HRESULT Handler(TestFn original, int value) {
    if (block.load()) { SetEvent(entered); WaitForSingleObject(resume, 5000); }
    return original(value) + 100;
}
using Pool = cmm::hook::MethodHookPool<TestFn, &Handler>;

// 实际安装多个不同函数入口，验证转发身份、容量以及禁用后在途跳板仍可调用。
// Install real hooks on distinct entries to verify forwarding identity, capacity, and in-flight trampoline use after disable.
int RunHookPoolTest() {
#define POOL_CHECK(test) do { if (!(test)) { std::fprintf(stderr, "Hook pool failed at %d: %s\n", __LINE__, #test); return 1; } } while (false)
    const auto initialized = MH_Initialize();
    POOL_CHECK(initialized == MH_OK || initialized == MH_ERROR_ALREADY_INITIALIZED);
    cmm::hook::SetRuntimeHooksTeardownState(cmm::hook::kRuntimeHooksActive);
    TestFn volatile functions[]{&Target<0>, &Target<1>, &Target<2>, &Target<3>, &Target<4>,
                               &Target<5>, &Target<6>, &Target<7>, &Target<8>};
    struct Cleanup {
        ~Cleanup() {
            std::vector<cmm::hook::FunctionHook*> hooks;
            Pool::AppendHooks(hooks);
            cmm::hook::DisableFunctionHooks(hooks);
            if (cmm::hook::WaitForRuntimeHookCallsToDrain(5000)) cmm::hook::RemoveFunctionHooks(hooks);
            if (entered) CloseHandle(entered);
            if (resume) CloseHandle(resume);
            entered = resume = nullptr;
        }
    } cleanup;
    for (int i = 0; i < 8; ++i) {
        POOL_CHECK(Pool::Install(reinterpret_cast<void*>(functions[i])));
        POOL_CHECK(Pool::Install(reinterpret_cast<void*>(functions[i])));
        POOL_CHECK(functions[i](10) == 111 + i);
    }
    POOL_CHECK(!Pool::Install(reinterpret_cast<void*>(functions[8])));
    POOL_CHECK(functions[8](10) == 19);
    entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    resume = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    POOL_CHECK(entered && resume);
    block.store(true);
    HRESULT result = E_FAIL;
    std::thread worker([&] { result = functions[1](20); });
    const auto observed = WaitForSingleObject(entered, 5000);
    std::vector<cmm::hook::FunctionHook*> hooks;
    Pool::AppendHooks(hooks);
    const bool disabled = cmm::hook::DisableFunctionHooks(hooks);
    const bool pending = !cmm::hook::WaitForRuntimeHookCallsToDrain(0);
    SetEvent(resume);
    worker.join();
    block.store(false);
    POOL_CHECK(observed == WAIT_OBJECT_0 && disabled && pending && result == 122);
    POOL_CHECK(functions[1](20) == 22);
    return 0;
}

// 回归测试：14 字节内联跳转（FF 25 00 00 00 00 <addr>）被 MinHook 链式挂钩后，再被后来的 14 字节跳转覆写入口 +6 字节时，跳板不得回跳新钩子引发无限递归
// Regression test: when a 14-byte inline jump (FF 25 00 00 00 00 <addr>) is chained by MinHook and a later 14-byte detour overwrites target+6, the trampoline must not jump back into the new hook and recurse infinitely
TestFn g_chainMidOriginal = nullptr;
TestFn g_chainOuterNext = nullptr;
std::atomic<int> g_chainOuterCalls{0};

HRESULT STDMETHODCALLTYPE ChainInnerDetour(int value) {
    return value + 1;
}

HRESULT STDMETHODCALLTYPE ChainMidDetour(int value) {
    return g_chainMidOriginal(value) + 1000;
}

HRESULT STDMETHODCALLTYPE ChainOuterDetour(int value) {
    if (g_chainOuterCalls.fetch_add(1) > 4) return E_FAIL;
    return g_chainOuterNext(value) + 10000;
}

int RunChainedInlineDetourTest() {
    auto* stub = static_cast<std::uint8_t*>(
        VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    POOL_CHECK(stub != nullptr);
    struct FreeStub {
        std::uint8_t* ptr;
        ~FreeStub() { if (ptr) VirtualFree(ptr, 0, MEM_RELEASE); }
    } freeStub{stub};

    // 首次启用前由测试夹具切换入口，验证回滚保留新入口，并通过重试接入现有调用链。
    // Change the fixture entry just before enable, verify rollback preserves it, then join the chain on retry.
    std::memset(stub, 0x90, 16);
    cmm::hook::FunctionHook midHook{};
    g_chainMidOriginal = nullptr;
    cmm::hook::FunctionHookRequest request{
        &midHook, stub, reinterpret_cast<void*>(&ChainMidDetour), reinterpret_cast<void**>(&g_chainMidOriginal)};
    request.beforeEnableForTest = [](PVOID target) {
        auto* entry = static_cast<std::uint8_t*>(target);
        entry[0] = 0xFF; entry[1] = 0x25;
        std::memset(entry + 2, 0, 4);
        const auto innerAddr = reinterpret_cast<std::uintptr_t>(&ChainInnerDetour);
        std::memcpy(entry + 6, &innerAddr, sizeof(innerAddr));
        FlushInstructionCache(GetCurrentProcess(), entry, 16);
    };
    cmm::hook::DxgiBootstrapExport state{};
    bool rolledBack = false;
    state.Advance(100, [&](cmm::hook::HookInstallDiagnostic& detail) {
        const bool installed = cmm::hook::InstallFunctionHooks({request}, &detail);
        if (state.attempts == 1) {
            rolledBack = !installed && detail.retryableEntryChange && !midHook.installed &&
                         !g_chainMidOriginal && stub[0] == 0xFF && stub[1] == 0x25;
            request.beforeEnableForTest = nullptr;
        }
        return installed;
    });
    POOL_CHECK(rolledBack && state.installed && state.chainedEntry && state.attempts == 2);
    POOL_CHECK(g_chainMidOriginal != nullptr);

    // 3. 解析 MinHook 写入入口的 E9 目标（即中继跳板），再模拟后来者（如 Steam Overlay）覆写前 14 字节（含 stub+6）为新钩子
    // 3. Resolve MinHook's E9 entry target (its relay), then simulate a later hooker (such as Steam Overlay) overwriting bytes 0..13 (including stub+6)
    POOL_CHECK(stub[0] == 0xE9);
    std::array<std::uint8_t, 16> midEntry{};
    std::memcpy(midEntry.data(), stub, midEntry.size());
    std::int32_t rel = 0;
    std::memcpy(&rel, stub + 1, sizeof(rel));
    g_chainOuterNext = reinterpret_cast<TestFn>(stub + 5 + rel);

    const std::uintptr_t outerAddr = reinterpret_cast<std::uintptr_t>(&ChainOuterDetour);
    stub[0] = 0xFF; stub[1] = 0x25;
    std::memset(stub + 2, 0, 4);
    std::memcpy(stub + 6, &outerAddr, sizeof(outerAddr));
    FlushInstructionCache(GetCurrentProcess(), stub, 16);

    // 4. 调用入口：必须按 Outer -> Mid -> Inner 顺序各执行一次，绝不回跳 Outer 造成栈溢出
    // 4. Invoke entry: must run Outer -> Mid -> Inner once each without jumping back into Outer and overflowing the stack
    g_chainOuterCalls.store(0);
    const HRESULT chained = reinterpret_cast<TestFn>(stub)(7);
    POOL_CHECK(g_chainOuterCalls.load() == 1);
    POOL_CHECK(chained == 11008);

    // 先撤销测试夹具的外层，再正常卸载中间层，避免释放后仍持有测试地址。
    // Remove the fixture's outer layer before uninstalling the middle layer so the test address can be freed.
    std::memcpy(stub, midEntry.data(), midEntry.size());
    FlushInstructionCache(GetCurrentProcess(), stub, midEntry.size());
    POOL_CHECK(cmm::hook::RemoveFunctionHooks({&midHook}));
    POOL_CHECK(reinterpret_cast<TestFn>(stub)(7) == 8);
    return 0;
}

int TestDxgiBootstrapRetry() {
    using namespace cmm::hook;
    std::array<DxgiBootstrapExport, 3> exports{};
    const auto poll = [&](std::uint64_t tick) {
        for (unsigned i = 0; i < exports.size(); ++i) {
            exports[i].Advance(tick, [&](HookInstallDiagnostic& detail) {
                detail.retryableEntryChange = i == 0 && exports[i].attempts <= 2;
                return !detail.retryableEntryChange;
            });
        }
        return FactoryProgress(exports);
    };
    const auto partial = poll(100);
    POOL_CHECK(partial.installedMask == 0x6 && partial.nextAttempt == 350);
    POOL_CHECK(partial.directFactory1 && poll(349).installedMask == 0x6);
    POOL_CHECK(poll(350).installedMask == 0x7 && poll(5000).nextAttempt == DxgiBootstrapExport::kIdle);
    POOL_CHECK(exports[0].attempts == 3 && exports[1].attempts == 1 && exports[2].attempts == 1);
    exports[1].chainedEntry = true;
    POOL_CHECK(!FactoryProgress(exports).directFactory1);
    exports[1].chainedEntry = false;
    exports[1].attempts = 2;
    POOL_CHECK(!FactoryProgress(exports).directFactory1);

    DxgiBootstrapExport persistent{};
    for (auto tick : {100, 350, 1350, 5350, 20000}) {
        persistent.Advance(tick, [](HookInstallDiagnostic& detail) {
            detail.retryableEntryChange = true;
            return false;
        });
    }
    POOL_CHECK(persistent.attempts == 5 && persistent.nextAttempt == DxgiBootstrapExport::kIdle);
    persistent = {};
    for (auto tick : {100, 10000})
        persistent.Advance(tick, [](HookInstallDiagnostic&) { return false; });
    POOL_CHECK(persistent.attempts == 1 && !persistent.installed);
    std::printf("[PASS] TestDxgiBootstrapRetry\n");
    return 0;
}
}

int TestMethodHookPool() {
    if (TestDxgiBootstrapRetry()) return 1;
    if (RunHookPoolTest()) return 1;
    if (RunChainedInlineDetourTest()) return 1;
    std::printf("[PASS] TestMethodHookPool\n");
    return 0;
}
