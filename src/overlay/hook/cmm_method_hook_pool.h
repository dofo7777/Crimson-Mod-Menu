#pragma once

#include "cmm_function_hooks.h"
#include <array>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <type_traits>
#include <utility>

namespace cmm::hook {

// 同一接口方法可以同时来自原生实现和多个代理；每个入口持有自己的稳定跳板槽。
// One interface method may come from native and multiple proxy implementations; each entry owns a stable trampoline slot.
template<class Fn, auto Handler> class MethodHookPool;

template<class Result, class... Args, auto Handler>
class MethodHookPool<Result(STDMETHODCALLTYPE*)(Args...), Handler> {
public:
    static_assert(std::is_void_v<Result> || std::is_same_v<Result, HRESULT>);
    using Fn = Result(STDMETHODCALLTYPE*)(Args...);
    static constexpr std::size_t kCapacity = 8;

    static bool Install(void* target, HookInstallDiagnostic* diagnostic = nullptr) {
        if (!target) return false;
        std::lock_guard lock(Mutex());
        if (!IsRuntimeHooksActive()) {
            if (diagnostic) diagnostic->reason = "runtime_inactive";
            return false;
        }
        for (const auto& entry : Entries())
            if (GetFunctionHookTargetState(&entry.hook, target) == FunctionHookTargetState::Matching) {
                if (diagnostic) diagnostic->reason = "already_installed";
                return true;
            }
        for (std::size_t i = 0; i < kCapacity; ++i) {
            auto& entry = Entries()[i];
            if (!IsFunctionHookInstalled(&entry.hook)) {
                const bool ok = InstallFunctionHooks({{&entry.hook, target,
                    reinterpret_cast<void*>(Detours()[i]), reinterpret_cast<void**>(&entry.original)}}, diagnostic);
                if (ok && diagnostic) *diagnostic = {"installed", "MH_OK"};
                return ok;
            }
        }
        if (diagnostic) diagnostic->reason = "pool_full";
        return false;
    }

    static void AppendHooks(std::vector<FunctionHook*>& output) {
        std::lock_guard lock(Mutex());
        for (auto& entry : Entries()) if (entry.hook.installed) output.push_back(&entry.hook);
    }

    // 查询本池是否已持有目标地址的钩子（加锁读取）
    // Query whether this pool already holds a hook on the target address (read under lock)
    static bool HooksTarget(const void* target) {
        if (!target) return false;
        std::lock_guard lock(Mutex());
        for (const auto& entry : Entries())
            if (entry.hook.installed && entry.hook.target == target) return true;
        return false;
    }

    // 校验目标函数入口是否仍跳转到本池的任意跳板，用于诊断第三方是否移除或覆盖了本池的入口补丁
    // Verify the target entry still jumps to one of this pool's detours, diagnosing whether a third party removed or overlaid this pool's entry patch
    static bool OwnsEntryJump(const void* target) {
        if (!target) return false;
        std::lock_guard lock(Mutex());
        for (const auto& entry : Entries()) {
            if (!entry.hook.installed || entry.hook.target != target) continue;
            // 最多追踪 2 跳以穿透 MinHook 跨 2GB 分配的 relay 跳板
            // Follow up to 2 hops to pierce MinHook's >2GB allocated relay stub
            const std::uint8_t* cursor = static_cast<const std::uint8_t*>(target);
            for (int hop = 0; hop < 2; ++hop) {
                FunctionEntryDetour detour{};
                if (!DecodeFunctionEntryDetour(cursor, &detour)) break;
                for (const auto fn : Detours()) {
                    const std::uint8_t* detourAddress = nullptr;
                    static_assert(sizeof(detourAddress) == sizeof(fn));
                    std::memcpy(&detourAddress, &fn, sizeof(detourAddress));
                    if (detour.destination == detourAddress) return true;
                }
                cursor = detour.destination;
            }
            return false;
        }
        return false;
    }

private:
    struct Entry { FunctionHook hook{}; Fn original = nullptr; };
    // 保持进程期存储，避免 DLL 静态析构与仍在途的回调竞争。
    // Keep process lifetime storage to avoid DLL static destruction racing callbacks still in flight.
    static auto& Entries() { static auto* entries = new std::array<Entry, kCapacity>{}; return *entries; }
    static auto& Mutex() { static auto* mutex = new std::mutex; return *mutex; }

    template<std::size_t Slot> static Result STDMETHODCALLTYPE Invoke(Args... args) noexcept {
        ScopedRuntimeHookCall call;
        const auto original = Entries()[Slot].original;
        if (original) {
            try { return Handler(original, args...); }
            catch (...) {}
        }
        if constexpr (!std::is_void_v<Result>) return E_FAIL;
    }
    template<std::size_t... Slots> static constexpr auto MakeDetours(std::index_sequence<Slots...>) {
        return std::array<Fn, kCapacity>{&Invoke<Slots>...};
    }
    static const auto& Detours() {
        static constexpr auto functions = MakeDetours(std::make_index_sequence<kCapacity>{});
        return functions;
    }
};

}
