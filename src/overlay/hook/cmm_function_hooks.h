#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace cmm::hook {

// 运行时 Hook 生命周期状态（对齐 CrimsonRoute g_runtimeHooksTornDown）
inline constexpr int kRuntimeHooksActive = 0;
inline constexpr int kRuntimeHooksTeardownStarted = 1;
inline constexpr int kRuntimeHooksTornDown = 2;

// 单个函数 Hook 描述（对齐 CrimsonRoute FunctionHook）
struct FunctionHook {
    PVOID target = nullptr;
    PVOID* original = nullptr;
    PVOID replacement = nullptr;
    bool installed = false;
};

// 批量 Hook 安装请求（对齐 CrimsonRoute FunctionHookRequest）
struct FunctionHookRequest {
    FunctionHook* hook = nullptr;
    PVOID target = nullptr;
    PVOID replacement = nullptr;
    PVOID* original = nullptr;
};

enum class FunctionHookTargetState : std::uint8_t {
    NotInstalled = 0,
    Matching,
    Different
};

struct FunctionEntryDetour {
    std::size_t overwrittenBytes = 0;
    const std::uint8_t* destination = nullptr;
    const char* encoding = nullptr;
};

// 覆盖 MinHook、主模块 IAT 与窗口消息回调的在途调用计数守卫（对齐 CrimsonRoute ScopedRuntimeHookCall）
class ScopedRuntimeHookCall {
public:
    ScopedRuntimeHookCall() noexcept;
    ScopedRuntimeHookCall(const ScopedRuntimeHookCall&) = delete;
    ScopedRuntimeHookCall& operator=(const ScopedRuntimeHookCall&) = delete;
    ~ScopedRuntimeHookCall();
};

// 生命周期状态控制与在途回调排空
int GetRuntimeHooksTeardownState() noexcept;
void SetRuntimeHooksTeardownState(int state) noexcept;
bool IsRuntimeHooksActive() noexcept;
std::uint32_t GetActiveRuntimeHookCallCount() noexcept;
bool WaitForRuntimeHookCallsToDrain(DWORD timeoutMilliseconds);

// 内存与入口跳板诊断辅助（对齐 CrimsonRoute）
bool IsReadableImageMemory(const void* pointer, std::size_t size);
bool IsCommittedExecutableDetourTarget(const void* address);
bool DecodeFunctionEntryDetour(const std::uint8_t* entry, FunctionEntryDetour* detour);
const char* HookModuleNameForAddress(const void* address, char* buffer, std::size_t bufferSize);

// 通用函数 Hook 事务层（对齐 CrimsonRoute InstallFunctionHooks / RemoveFunctionHooks）
bool IsFunctionHookInstalled(const FunctionHook* hook);
FunctionHookTargetState GetFunctionHookTargetState(const FunctionHook* hook, const void* target);
bool InstallFunctionHooks(const std::vector<FunctionHookRequest>& requests);
bool RemoveFunctionHooks(const std::vector<FunctionHook*>& hooks);

} // namespace cmm::hook
