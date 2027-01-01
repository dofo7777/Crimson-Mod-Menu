#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <vector>

// 本文件：通用函数 Hook 事务层声明 —— MinHook 封装、运行时生命周期状态、在途调用守卫与入口跳板诊断
// This file: declares the generic function-hook transaction layer — MinHook wrapper, runtime lifecycle state, in-flight call guard, and entry-trampoline diagnostics.

namespace cmm::hook {

// 运行时 Hook 生命周期状态
// Runtime hook lifecycle states
inline constexpr int kRuntimeHooksActive = 0;
inline constexpr int kRuntimeHooksTeardownStarted = 1;
inline constexpr int kRuntimeHooksTornDown = 2;

// 单个函数 Hook 描述
// Single function-hook descriptor
struct FunctionHook {
    PVOID target = nullptr;
    PVOID* original = nullptr;
    PVOID replacement = nullptr;
    bool installed = false;
};

// 批量 Hook 安装请求
// Batched hook installation request
struct FunctionHookRequest {
    FunctionHook* hook = nullptr;
    PVOID target = nullptr;
    PVOID replacement = nullptr;
    PVOID* original = nullptr;
#ifdef CMM_UNIT_TESTS
    // 在测试夹具内精确复现创建与启用之间的入口变化。
    // Reproduce an entry change between creation and enable in a test fixture.
    void (*beforeEnableForTest)(PVOID) = nullptr;
#endif
};

// Hook 目标当前状态（用于幂等安装判断）
// Current state of a hook target (used for idempotent installation)
enum class FunctionHookTargetState : std::uint8_t {
    // 尚未安装
    // Not installed
    NotInstalled = 0,
    // 已安装且目标一致
    // Installed and the target matches
    Matching,
    // 已被第三方改写
    // Overwritten by a third party
    Different
};

// 函数入口跳板解码结果
// Decoded function-entry trampoline info
struct FunctionEntryDetour {
    std::size_t overwrittenBytes = 0;
    const std::uint8_t* destination = nullptr;
    const char* encoding = nullptr;
};

// 覆盖 MinHook、主模块 IAT 与窗口消息回调的在途调用计数守卫
// In-flight call counter guard covering MinHook, the host module IAT and window-message callbacks
class ScopedRuntimeHookCall {
public:
    ScopedRuntimeHookCall() noexcept;
    ScopedRuntimeHookCall(const ScopedRuntimeHookCall&) = delete;
    ScopedRuntimeHookCall& operator=(const ScopedRuntimeHookCall&) = delete;
    ~ScopedRuntimeHookCall();
};

// 生命周期状态控制与在途回调排空
// Lifecycle state control and in-flight callback draining
int GetRuntimeHooksTeardownState() noexcept;
void SetRuntimeHooksTeardownState(int state) noexcept;
bool IsRuntimeHooksActive() noexcept;
std::uint32_t GetActiveRuntimeHookCallCount() noexcept;
// 等待在途钩子调用全部排空（超时返回 false）
// Wait until all in-flight hook calls drain (returns false on timeout)
bool WaitForRuntimeHookCallsToDrain(DWORD timeoutMilliseconds);

// 提前为已加载模块预留 rel32 可达的跳板页；空名称代表主程序，失败只表示可选准备不可用。
// Reserve a rel32-reachable trampoline page early for a loaded module; an empty name selects the executable, and failure only disables this optional preparation.
bool PrepareModuleHookMemory(const char* module_name_utf8);

// 内存与入口跳板诊断辅助
// Memory and entry-trampoline diagnostic helpers
bool IsReadableImageMemory(const void* pointer, std::size_t size);
bool IsCommittedExecutableDetourTarget(const void* address);
bool DecodeFunctionEntryDetour(const std::uint8_t* entry, FunctionEntryDetour* detour);
// 沿入口跳转穿透无模块归属的中继跳板（如 MinHook 跨 2GB relay），返回最终落点地址
// Follow entry jumps through unowned relay stubs (such as MinHook's >2GB relay) and return the final destination
const void* ResolveFunctionEntryDetourTarget(const void* entry, std::size_t maxHops = 3);
// 查询地址所属模块名
// Resolve the module name owning the given address
const char* HookModuleNameForAddress(const void* address, char* buffer, std::size_t bufferSize);

// 通用函数 Hook 事务层
// Generic function-hook transaction layer
bool IsFunctionHookInstalled(const FunctionHook* hook);
FunctionHookTargetState GetFunctionHookTargetState(const FunctionHook* hook, const void* target);
// 批量排队安装（MH_QueueEnableHook + MH_ApplyQueued），失败时原子回滚
// Batched queued install (MH_QueueEnableHook + MH_ApplyQueued) with atomic rollback on failure
struct HookInstallDiagnostic {
    const char* reason = "unknown";
    const char* status = "not_called";
    bool chainedEntry = false;
    // 仅单入口启用时发生竞争且事务已完整回滚，才允许调用方重新安装。
    // A caller may retry only a single entry that raced during enable and rolled back completely.
    bool retryableEntryChange = false;
};
bool InstallFunctionHooks(const std::vector<FunctionHookRequest>& requests,
                          HookInstallDiagnostic* diagnostic = nullptr);
// 批量禁用但不释放 trampoline（卸载前先禁用，再排空在途调用）
// Batched disable that keeps the trampolines allocated (disable first, then drain in-flight calls before removal)
bool DisableFunctionHooks(const std::vector<FunctionHook*>& hooks);
// 批量卸载（先禁用再移除），跳板保留至进程退出以保护在途 detour；单个失败不中断遍历，失败项保留描述供重试
// Batched removal (disable then remove); trampolines are retained until process exit to protect in-flight detours, and a single
// failure does not stop the traversal — failed entries keep their descriptor for a retry
bool RemoveFunctionHooks(const std::vector<FunctionHook*>& hooks);

} // namespace cmm::hook
