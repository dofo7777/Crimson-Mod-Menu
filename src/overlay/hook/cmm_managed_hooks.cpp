// 宿主托管的多模组安全 Hook 实现：W^X 跳板池、目标链原子重排、内联/虚表槽/导出/RTTI/扫描挂钩与模组启停联动
// Host-managed multi-mod safe hook implementation: W^X relay thunk pool, atomic target chain relinking, inline/vtable/export/RTTI/scan hooks, and mod-enable sync
#include "cmm_managed_hooks.h"
#include "cmm_function_hooks.h"
#include "../../core/cmm_cdal_interop.h"
#include "../../core/cmm_log.h"
#include "../../core/cmm_memory_scanner.h"
#include "../../mod_discovery/cmm_control_values.h"
#include "../../mod_discovery/cmm_registry.h"

#include "MinHook.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace cmm::hook {
namespace {

// 合法的 Hook 请求标志位掩码
// Mask of valid hook request flags
constexpr std::uint32_t kValidHookFlags =
    CRIMSON_HOOK_CREATE_DISABLED |
    CRIMSON_HOOK_VTABLE_SLOT |
    CRIMSON_HOOK_REJECT_PREEXISTING_DETOUR |
    CRIMSON_HOOK_ALLOW_NON_EXECUTABLE_TARGET |
    CRIMSON_HOOK_AUTO_DISABLE_WITH_MOD;

// 单个 8KB W^X 跳板页块可容纳的跳板槽数量（4KB 只读可执行代码页 + 4KB 可读写指针表页）
// Number of relay slots per 8 KB W^X slab (4 KB RX code page + 4 KB RW pointer page)
constexpr std::size_t kRelaysPerSlab = 256;
constexpr std::size_t kRelayCodeStride = 16;
constexpr std::size_t kPageBytes = 4096;

// 单个 W^X 原子跳板槽：code 位于 RX 页，target_slot 位于 RW 页且 8 字节对齐
// Single W^X atomic relay slot: code lives in the RX page, target_slot lives in the RW page (8-byte aligned)
struct RelaySlot {
    void* code = nullptr;
    void* volatile* target_slot = nullptr;

    explicit operator bool() const noexcept { return code != nullptr && target_slot != nullptr; }

    void SetTarget(void* target) const noexcept {
        if (target_slot) {
            InterlockedExchangePointer(target_slot, target);
        }
    }
};

// W^X 跳板页块池：已发布代码保留至进程退出，不猜测任意签名 detour 的退出时机。
// W^X relay slab pool: published code survives until process exit without guessing when arbitrary detours finish.
class RelayPool {
public:
    RelaySlot Allocate() {
        if (!free_slots_.empty()) {
            const RelaySlot slot = free_slots_.back();
            free_slots_.pop_back();
            return slot;
        }
        auto* base = static_cast<std::uint8_t*>(
            VirtualAlloc(nullptr, kPageBytes * 2, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (!base) return {};

        std::memset(base, 0xCC, kPageBytes);
        std::memset(base + kPageBytes, 0, kPageBytes);
        for (std::size_t i = 0; i < kRelaysPerSlab; ++i) {
            std::uint8_t* slotCode = base + i * kRelayCodeStride;
            const std::int32_t disp = static_cast<std::int32_t>(
                (kPageBytes + i * sizeof(void*)) - (i * kRelayCodeStride + 6));
            slotCode[0] = 0xFF;
            slotCode[1] = 0x25;
            std::memcpy(slotCode + 2, &disp, sizeof(disp));
        }

        DWORD oldProtect = 0;
        if (!VirtualProtect(base, kPageBytes, PAGE_EXECUTE_READ, &oldProtect)) {
            VirtualFree(base, 0, MEM_RELEASE);
            return {};
        }
        FlushInstructionCache(GetCurrentProcess(), base, kPageBytes);
        slabs_.push_back(base);

        free_slots_.reserve(free_slots_.size() + kRelaysPerSlab);
        for (std::size_t i = kRelaysPerSlab; i > 0; --i) {
            const std::size_t idx = i - 1;
            RelaySlot s;
            s.code = base + idx * kRelayCodeStride;
            s.target_slot = reinterpret_cast<void* volatile*>(base + kPageBytes + idx * sizeof(void*));
            free_slots_.push_back(s);
        }
        const RelaySlot out = free_slots_.back();
        free_slots_.pop_back();
        return out;
    }

private:
    std::vector<std::uint8_t*> slabs_;
    std::vector<RelaySlot> free_slots_;
};

// 目标链键：区分内联函数地址与虚表槽地址
// Target chain key: distinguishes inline function targets from vtable slot targets
struct TargetKey {
    void* target = nullptr;
    bool is_vtable_slot = false;

    bool operator==(const TargetKey& other) const noexcept {
        return target == other.target && is_vtable_slot == other.is_vtable_slot;
    }
};

struct TargetKeyHash {
    std::size_t operator()(const TargetKey& k) const noexcept {
        return std::hash<std::uintptr_t>{}(reinterpret_cast<std::uintptr_t>(k.target)) ^
               (k.is_vtable_slot ? 0x9e3779b97f4a7c15ull : 0ull);
    }
};

// 单个模组安装的 Hook 节点
// A single mod-owned hook node within a target chain
struct ManagedHookNode {
    CrimsonHookHandle handle = 0;
    std::uint64_t seq = 0;
    std::string mod_id;
    std::string hook_name;
    TargetKey key{};
    void* detour = nullptr;
    void** original_out = nullptr;
    std::int32_t priority = 0;
    std::uint32_t flags = 0;
    bool user_enabled = false;
    bool mod_enabled = true;
    RelaySlot next_relay{};

    bool IsEffectivelyEnabled() const noexcept {
        if (!user_enabled) return false;
        if ((flags & CRIMSON_HOOK_AUTO_DISABLE_WITH_MOD) != 0 && !mod_enabled) return false;
        return true;
    }
};

// Windows Hook 独立管理，不混入函数入口链或改变调用方指定的线程范围。
// Manage Windows hooks separately without joining function chains or changing caller-specified thread scope.
struct ManagedWindowsHook {
    std::string mod_id;
    HHOOK hook = nullptr;
    std::shared_ptr<void> callback_module;
};

// 手动卸载等待模组排空；自动清理无法证明回调退出，因此对应模块保留至进程退出。
// Manual removal awaits mod-side draining; automatic cleanup retains modules until process exit without drain evidence.
struct RetiredWindowsHookModule {
    std::string mod_id;
    std::shared_ptr<void> module;
    bool retain_until_exit = false;
};

// 单个目标地址上的多模组共享 Hook 链
// Shared multi-mod hook chain for a single target address
struct TargetChain {
    TargetKey key{};
    RelaySlot entry_relay{};
    void* real_trampoline = nullptr;
    std::array<std::uint8_t, 16> installed_entry_bytes{};
    std::size_t installed_entry_len = 0;
    bool preexisting_detour = false;
    bool detached = false;
    std::string preexisting_encoding;
    std::vector<std::shared_ptr<ManagedHookNode>> nodes;
};

// 仅替换预期槽值，避免覆盖同时安装或后装的外部 Hook。
// Replace only the expected slot value, preserving concurrent or later external hooks.
bool PatchVtableSlot(void* slot_address, void* expected, void* new_value) noexcept {
    if (!slot_address || !scanner::IsReadableMemory(slot_address, sizeof(void*))) return false;
    DWORD oldProtect = 0;
    if (!VirtualProtect(slot_address, sizeof(void*), PAGE_READWRITE, &oldProtect)) {
        return false;
    }
    void* prev = InterlockedCompareExchangePointer(
        reinterpret_cast<void* volatile*>(slot_address), new_value, expected);
    DWORD dummy = 0;
    if (!VirtualProtect(slot_address, sizeof(void*), oldProtect, &dummy)) {
        VirtualProtect(slot_address, sizeof(void*), oldProtect, &dummy);
        LogWarn("ManagedHook slot protection restore failed; ownership retained");
    }
    return prev == expected;
}

// 将 UTF-8 字符串拷贝至固定长度缓冲区（截断保底）
// Copy a UTF-8 string into a fixed-size buffer safely (truncation-safe)
void CopyBoundedString(char* dst, std::size_t cap, const std::string& src) noexcept {
    if (!dst || cap == 0) return;
    const std::size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

// 填充单个节点的诊断信息结构
// Populate a CrimsonHookInfo diagnostic struct for a single node
void FillHookInfoLocked(const TargetChain& chain, const ManagedHookNode& node,
                        std::uint32_t chainIndex, CrimsonHookInfo& out) noexcept {
    const std::uint32_t savedSize = out.struct_size;
    out = {};
    out.struct_size = savedSize;
    out.handle = node.handle;
    out.target = node.key.target;
    out.detour = node.detour;
    out.trampoline = node.next_relay.code;
    out.priority = node.priority;
    out.flags = node.flags;
    out.enabled = node.IsEffectivelyEnabled() ? 1 : 0;
    out.is_vtable_slot = node.key.is_vtable_slot ? 1 : 0;
    out.had_preexisting_detour = chain.preexisting_detour ? 1 : 0;
    out.chain_depth = static_cast<std::uint32_t>(chain.nodes.size());
    out.chain_index = chainIndex;
    HookModuleNameForAddress(node.key.target, out.target_module, sizeof(out.target_module));
    CopyBoundedString(out.owner_mod_id, sizeof(out.owner_mod_id), node.mod_id);
    CopyBoundedString(out.hook_name, sizeof(out.hook_name), node.hook_name);
}

// UTF-8 转宽字符（用于 GetModuleHandleW）
// Convert UTF-8 to wide string (for GetModuleHandleW)
std::wstring Utf8ToWide(const char* utf8) {
    if (!utf8 || !utf8[0]) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (n <= 1) return {};
    // 返回值 n 含终止 null，必须分配 n 个字符并检查第二次调用的返回值；只分配 n-1 会因缓冲不足让转换静默失败返回 0。
    // The return value n includes the terminating null, so n characters must be allocated and the second call's return value
    // checked; allocating only n-1 makes the conversion fail silently with 0 on an insufficient buffer.
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    if (MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out.data(), n) != n) return {};
    out.resize(static_cast<std::size_t>(n - 1));
    return out;
}

// 内部全局管理器状态
// Internal process-wide manager state
struct ManagedHookState {
    std::mutex mutex;
    RelayPool relay_pool;
    std::uint64_t next_handle = 1;
    std::uint64_t next_seq = 1;
    std::unordered_map<TargetKey, std::unique_ptr<TargetChain>, TargetKeyHash> chains;
    std::unordered_map<CrimsonHookHandle, std::shared_ptr<ManagedHookNode>> handles;
    std::unordered_map<void*, std::shared_ptr<ManagedWindowsHook>> windows_hooks;
    std::vector<RetiredWindowsHookModule> retired_windows_modules;
    // 函数 Hook detour 所在模块的保留引用：无法证明 detour 在移除时刻已经退出，模块保持加载至进程退出，
    // 避免模组注销卸载 DLL 后游戏线程仍在执行 detour 造成 UAF（与 Windows Hook 的 retain_until_exit 口径一致）。
    // Retained references to modules owning function-hook detours: detour exit cannot be proven at removal time, so the modules
    // stay loaded until process exit, preventing UAF when a game thread still executes the detour after the mod unloads its DLL
    // (same policy as retain_until_exit for Windows hooks).
    std::vector<HMODULE> retained_detour_modules;
    std::int32_t last_error_code = 0;
    std::string last_error_stage;

    void RecordErrorLocked(std::int32_t code, const char* stage) {
        last_error_code = code;
        last_error_stage = stage ? stage : "";
    }

    // 共用同一模块的引用控制块，避免删除节点时在管理器锁内执行 FreeLibrary。
    // Share one reference control block per module so node removal never calls FreeLibrary under the manager lock.
    std::shared_ptr<void> FindWindowsHookModuleLocked(HMODULE module) const {
        for (const auto& [_, node] : windows_hooks) {
            if (node->callback_module.get() == module) return node->callback_module;
        }
        for (const auto& retired : retired_windows_modules) {
            if (retired.module.get() == module) return retired.module;
        }
        return {};
    }

    bool RemoveWindowsHookLocked(const char* mod_id, void* handle, bool retainUntilExit) {
        const auto it = windows_hooks.find(handle);
        if (it == windows_hooks.end() || (mod_id && it->second->mod_id != mod_id)) return false;
        const auto& node = *it->second;
        auto retired = std::find_if(retired_windows_modules.begin(), retired_windows_modules.end(),
            [&](const RetiredWindowsHookModule& item) {
                return item.mod_id == node.mod_id && item.module == node.callback_module;
            });
        if (retired == retired_windows_modules.end()) {
            // 在卸钩之前完成分配，失败时仍有完整的活动所有权。
            // Allocate before unhooking so allocation failure leaves active ownership intact.
            retired_windows_modules.push_back({node.mod_id, node.callback_module, retainUntilExit});
        } else if (retainUntilExit) {
            retired->retain_until_exit = true;
        }
        if (!UnhookWindowsHookEx(node.hook)) {
            RecordErrorLocked(static_cast<std::int32_t>(GetLastError()), "windows_remove");
            return false;
        }
        windows_hooks.erase(it);
        return true;
    }

    // 按优先级降序、注册序号升序重排目标链，并原子刷新全部跳板槽
    // Sort the target chain by priority DESC then seq ASC, and atomically relink all relay slots
    static void RelinkChainLocked(TargetChain& chain) noexcept {
        std::sort(chain.nodes.begin(), chain.nodes.end(),
                  [](const std::shared_ptr<ManagedHookNode>& a, const std::shared_ptr<ManagedHookNode>& b) {
                      if (a->priority != b->priority) return a->priority > b->priority;
                      return a->seq < b->seq;
                  });

        void* nextTarget = chain.real_trampoline;
        for (auto it = chain.nodes.rbegin(); it != chain.nodes.rend(); ++it) {
            const auto& node = *it;
            if (node->IsEffectivelyEnabled()) {
                node->next_relay.SetTarget(nextTarget);
                nextTarget = node->detour;
            } else {
                node->next_relay.SetTarget(chain.real_trampoline);
            }
        }
        chain.entry_relay.SetTarget(nextTarget);
    }

    // 卸载目标链底层 Hook（当链上不再有任何节点时调用）
    // Tear down the underlying hook on a target chain (called when no nodes remain)
    static bool TeardownChainLocked(TargetChain& chain) noexcept {
        if (chain.detached) return true;
        chain.entry_relay.SetTarget(chain.real_trampoline);
        if (chain.key.is_vtable_slot) {
            void* current = nullptr;
            std::memcpy(&current, chain.key.target, sizeof(current));
            chain.detached = current == chain.real_trampoline ||
                PatchVtableSlot(chain.key.target, chain.entry_relay.code, chain.real_trampoline);

        } else {
            // 仅当入口字节仍与本管理器启用时写入的字节完全一致、且 CDAL 未在同目标挂接活动钩子时才恢复，否则保留直通跳板避免覆盖外部钩子。
            // Only restore entry bytes if they still match what this manager wrote on enable and CDAL has no active hook at the target; otherwise keep the relay as a pass-through so an external hook chained on top is never overwritten.
            bool entryOverwrittenExternally = false;
            if (chain.installed_entry_len > 0 &&
                IsReadableImageMemory(chain.key.target, chain.installed_entry_len)) {
                entryOverwrittenExternally = std::memcmp(
                    chain.key.target,
                    chain.installed_entry_bytes.data(),
                    chain.installed_entry_len) != 0;
            }
            const auto cdal = cdal_interop::ProbeCdalInspect();
            const std::uint32_t cdalCount = cdal_interop::CountCdalHooksNearTarget(cdal, chain.key.target);
            if (entryOverwrittenExternally || cdalCount > 0) {
                LogInfo("ManagedHook teardown kept pass-through relay (entry_changed=%d cdal_hooks=%u)",
                        entryOverwrittenExternally ? 1 : 0,
                        static_cast<unsigned>(cdalCount));
                chain.detached = true;
            } else {
                chain.detached = MH_RemoveHookRetainingTrampoline(chain.key.target) == MH_OK;
            }
        }
        return chain.detached;
    }

    // 在已持有 mutex 的情况下安装单个节点
    // Install a single hook node while holding mutex
    CrimsonHookHandle InstallLocked(const char* mod_id, const CrimsonHookRequest* request, bool modCurrentlyEnabled) {
        if (!mod_id || !SafeModId(mod_id) || !request || request->struct_size != sizeof(CrimsonHookRequest)) {
            return 0;
        }
        if (!request->target || !request->detour) return 0;
        if ((request->flags & ~kValidHookFlags) != 0) return 0;

        const bool isVtable = (request->flags & CRIMSON_HOOK_VTABLE_SLOT) != 0;
        const bool allowNonExec = (request->flags & CRIMSON_HOOK_ALLOW_NON_EXECUTABLE_TARGET) != 0;
        const bool rejectPreexisting = (request->flags & CRIMSON_HOOK_REJECT_PREEXISTING_DETOUR) != 0;
        const bool startDisabled = (request->flags & CRIMSON_HOOK_CREATE_DISABLED) != 0;

        if (isVtable) {
            if (!scanner::IsReadableMemory(request->target, sizeof(void*))) return 0;
            void* currentFn = nullptr;
            std::memcpy(&currentFn, request->target, sizeof(currentFn));
            if (!currentFn || (!allowNonExec && !scanner::IsExecutableMemory(currentFn))) return 0;
        } else {
            if (!allowNonExec && !scanner::IsExecutableMemory(request->target)) return 0;
        }
        if (!allowNonExec && !scanner::IsExecutableMemory(request->detour)) return 0;

        const TargetKey key{request->target, isVtable};
        TargetChain* chain = nullptr;
        bool createdNewChain = false;

        auto chainIt = chains.find(key);
        if (chainIt != chains.end()) {
            chain = chainIt->second.get();
            if (chain->detached || (rejectPreexisting && chain->preexisting_detour)) return 0;
        } else {
            auto newChain = std::make_unique<TargetChain>();
            newChain->key = key;
            newChain->entry_relay = relay_pool.Allocate();
            if (!newChain->entry_relay) return 0;

            if (isVtable) {
                void* origFn = nullptr;
                std::memcpy(&origFn, request->target, sizeof(origFn));
                newChain->real_trampoline = origFn;
                newChain->entry_relay.SetTarget(origFn);
                if (!PatchVtableSlot(request->target, origFn, newChain->entry_relay.code)) {
                    return 0;
                }
                newChain->entry_relay.SetTarget(newChain->real_trampoline);
            } else {
                FunctionEntryDetour existing{};
                const bool hasExisting = DecodeFunctionEntryDetour(
                    static_cast<const std::uint8_t*>(request->target), &existing);
                const auto cdal = cdal_interop::ProbeCdalInspect();
                cdal_interop::CdalHookInfo firstCdalHook{};
                const std::uint32_t cdalHooksAtTarget = cdal_interop::CountCdalHooksNearTarget(
                    cdal, request->target, 16, &firstCdalHook);
                if ((hasExisting || cdalHooksAtTarget > 0) && rejectPreexisting) {
                    RecordErrorLocked(1, cdalHooksAtTarget > 0 ? "reject_preexisting_cdal_hook" : "reject_preexisting_detour");
                    return 0;
                }
                if (cdalHooksAtTarget > 0) {
                    LogInfo("ManagedHook detected %u existing CDAL hook(s) near target (first_owner='%s' kind=%u priority=%d chain_index=%u); installing host-owned MinHook relay",
                            static_cast<unsigned>(cdalHooksAtTarget),
                            (firstCdalHook.owner && firstCdalHook.owner[0]) ? firstCdalHook.owner : "unknown",
                            static_cast<unsigned>(firstCdalHook.kind),
                            static_cast<int>(firstCdalHook.priority),
                            static_cast<unsigned>(firstCdalHook.chain_index));
                }
                newChain->preexisting_detour = hasExisting || (cdalHooksAtTarget > 0);
                if (hasExisting && existing.encoding) {
                    newChain->preexisting_encoding = existing.encoding;
                } else if (cdalHooksAtTarget > 0) {
                    newChain->preexisting_encoding = "cdal_detected";
                }

                const MH_STATUS initStatus = MH_Initialize();
                if (initStatus != MH_OK && initStatus != MH_ERROR_ALREADY_INITIALIZED) {
                    return 0;
                }
                void* trampoline = nullptr;
                const MH_STATUS createStatus = MH_CreateHook(
                    request->target, newChain->entry_relay.code, &trampoline);
                if (createStatus != MH_OK || !trampoline) {
                    RecordErrorLocked(static_cast<std::int32_t>(createStatus), "create");
                    return 0;
                }
                newChain->real_trampoline = trampoline;
                newChain->entry_relay.SetTarget(trampoline);

                const MH_STATUS enableStatus = MH_EnableHook(request->target);
                if (enableStatus != MH_OK) {
                    RecordErrorLocked(static_cast<std::int32_t>(enableStatus), "enable");
                    MH_RemoveHook(request->target);
                    return 0;
                }
                // 记录 MinHook 启用后实际写入入口的跳转字节，供卸载时检测外部叠挂。
                // Snapshot the entry jump bytes written by MinHook on enable so teardown can detect external chaining.
                FunctionEntryDetour installedDetour{};
                if (DecodeFunctionEntryDetour(
                        static_cast<const std::uint8_t*>(request->target), &installedDetour) &&
                    installedDetour.overwrittenBytes > 0 &&
                    installedDetour.overwrittenBytes <= newChain->installed_entry_bytes.size() &&
                    IsReadableImageMemory(request->target, installedDetour.overwrittenBytes)) {
                    std::memcpy(newChain->installed_entry_bytes.data(),
                                request->target,
                                installedDetour.overwrittenBytes);
                    newChain->installed_entry_len = installedDetour.overwrittenBytes;
                }
            }
            chain = newChain.get();
            chains.emplace(key, std::move(newChain));
            createdNewChain = true;
        }

        const RelaySlot nextRelay = relay_pool.Allocate();
        if (!nextRelay) {
            if (createdNewChain) {
                if (TeardownChainLocked(*chain)) chains.erase(key);
            }
            return 0;
        }
        nextRelay.SetTarget(chain->real_trampoline);

        // detour 位于模组模块内：安装成功即保留该模块引用至进程退出（见 retained_detour_modules 注释）。
        // 取不到模块句柄说明 detour 不在已加载模块中，无法保证移除安全，按失败处理。
        // The detour lives in the mod's module: a successful install retains a module reference until process exit (see
        // retained_detour_modules). If no module handle can be resolved, the detour is not in a loaded module and removal
        // safety cannot be guaranteed, so the install fails.
        HMODULE detourModule = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                reinterpret_cast<LPCWSTR>(request->detour), &detourModule) || !detourModule) {
            RecordErrorLocked(static_cast<std::int32_t>(GetLastError()), "detour_module_pin");
            if (createdNewChain) {
                if (TeardownChainLocked(*chain)) chains.erase(key);
            }
            return 0;
        }
        // 引用故意不配对 FreeLibrary：保留至进程退出
        // The reference is deliberately never paired with FreeLibrary: retained until process exit
        retained_detour_modules.push_back(detourModule);

        auto node = std::make_shared<ManagedHookNode>();
        node->handle = next_handle++;
        node->seq = next_seq++;
        node->mod_id = mod_id;
        if (request->hook_name && request->hook_name[0]) {
            node->hook_name = request->hook_name;
        }
        node->key = key;
        node->detour = request->detour;
        node->original_out = request->original_out;
        node->priority = request->priority;
        node->flags = request->flags;
        node->user_enabled = !startDisabled;
        node->mod_enabled = modCurrentlyEnabled;
        node->next_relay = nextRelay;

        if (node->original_out) {
            *node->original_out = node->next_relay.code;
        }

        chain->nodes.push_back(node);
        handles.emplace(node->handle, node);
        RelinkChainLocked(*chain);

        LogInfo("ManagedHook installed: mod='%s' name='%s' handle=%llu kind=%s chain_depth=%zu enabled=%d",
                node->mod_id.c_str(),
                node->hook_name.empty() ? "-" : node->hook_name.c_str(),
                static_cast<unsigned long long>(node->handle),
                isVtable ? "vtable" : "inline",
                chain->nodes.size(),
                node->IsEffectivelyEnabled() ? 1 : 0);
        return node->handle;
    }

    // 在已持有 mutex 的情况下移除单个节点
    // Remove a single node while holding mutex
    bool RemoveLocked(const char* mod_id, CrimsonHookHandle handle) {
        auto it = handles.find(handle);
        if (it == handles.end()) return false;
        auto node = it->second;
        if (mod_id && node->mod_id != mod_id) return false;

        auto chainIt = chains.find(node->key);
        if (chainIt != chains.end()) {
            TargetChain& chain = *chainIt->second;
            if (chain.nodes.size() == 1 && !TeardownChainLocked(chain)) return false;
            node->user_enabled = false;
            node->next_relay.SetTarget(chain.real_trampoline);
            std::erase_if(chain.nodes, [&](const std::shared_ptr<ManagedHookNode>& n) {
                return n->handle == handle;
            });
            if (chain.nodes.empty()) {
                chains.erase(chainIt);
            } else {
                RelinkChainLocked(chain);
            }
        }
        handles.erase(it);
        return true;
    }
};

ManagedHookState& State() {
    // 旧 original 指针只引用独立代码页与数据页，宿主停止后仍然有效。
    // Retired original pointers only reference standalone code and data pages and survive host shutdown.
    static auto* s = new ManagedHookState;
    return *s;
}

} // namespace

ManagedHookManager& ManagedHookManager::Instance() {
    static ManagedHookManager instance;
    return instance;
}

ManagedHookManager::~ManagedHookManager() = default;

void* ManagedHookManager::InstallWindowsHook(const char* mod_id, std::int32_t hook_id,
                                            void* callback, std::uint32_t thread_id) {
    if (!mod_id || !SafeModId(mod_id) || !callback || !scanner::IsExecutableMemory(callback)) return nullptr;
    if (hook_id == WH_GETMESSAGE) {
        if (!thread_id) return nullptr;
        HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, thread_id);
        if (!thread) return nullptr;
        const DWORD process = GetProcessIdOfThread(thread);
        CloseHandle(thread);
        if (process != GetCurrentProcessId()) return nullptr;
    } else if ((hook_id != WH_KEYBOARD_LL && hook_id != WH_MOUSE_LL) || thread_id != 0) {
        return nullptr;
    }

    auto node = std::make_shared<ManagedWindowsHook>();
    node->mod_id = mod_id;
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                           reinterpret_cast<LPCWSTR>(callback), &module)) return nullptr;
    std::shared_ptr<void> acquired(module, [](void* value) { FreeLibrary(static_cast<HMODULE>(value)); });
    auto& st = State();
    {
        std::lock_guard<std::mutex> lock(st.mutex);
        node->callback_module = st.FindWindowsHookModuleLocked(module);
        if (!node->callback_module) node->callback_module = acquired;
        // 先发布所有权容器，再注册系统 Hook，避免安装成功后分配失败遗失句柄。
        // Allocate the ownership entry before registering the system hook to avoid losing an installed handle.
        void* handle = node.get();
        st.windows_hooks.emplace(handle, node);
        node->hook = SetWindowsHookExW(hook_id, reinterpret_cast<HOOKPROC>(callback), module, thread_id);
        if (!node->hook) {
            st.RecordErrorLocked(static_cast<std::int32_t>(GetLastError()), "windows_install");
            st.windows_hooks.erase(handle);
            return nullptr;
        }
    }
    return node.get();
}

bool ManagedHookManager::RemoveWindowsHook(const char* mod_id, void* handle) {
    if (!mod_id || !SafeModId(mod_id) || !handle) return false;
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.RemoveWindowsHookLocked(mod_id, handle, false);
}

void ManagedHookManager::ReleaseRetiredWindowsHooks(const std::string& mod_id) {
    if (mod_id.empty()) return;
    std::vector<std::shared_ptr<void>> released;
    auto& st = State();
    {
        std::lock_guard<std::mutex> lock(st.mutex);
        released.reserve(st.retired_windows_modules.size());
        for (auto it = st.retired_windows_modules.begin(); it != st.retired_windows_modules.end();) {
            if (it->mod_id == mod_id && !it->retain_until_exit) {
                released.push_back(std::move(it->module));
                it = st.retired_windows_modules.erase(it);
            } else {
                ++it;
            }
        }
    }
}

CrimsonHookHandle ManagedHookManager::Install(const char* mod_id, const CrimsonHookRequest* request) {
    const bool modEnabled = (mod_id && SafeModId(mod_id)) ? ModRegistry::Instance().IsModEnabled(mod_id) : true;
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.InstallLocked(mod_id, request, modEnabled);
}

bool ManagedHookManager::InstallBatch(const char* mod_id, const CrimsonHookRequest* requests,
                                      std::uint32_t count, CrimsonHookHandle* out_handles) {
    if (!mod_id || !SafeModId(mod_id) || !requests || count == 0 || !out_handles) return false;
    std::memset(out_handles, 0, static_cast<std::size_t>(count) * sizeof(CrimsonHookHandle));
    const bool modEnabled = ModRegistry::Instance().IsModEnabled(mod_id);

    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mutex);
    std::vector<CrimsonHookHandle> installed;
    installed.reserve(count);

    for (std::uint32_t i = 0; i < count; ++i) {
        const CrimsonHookHandle h = st.InstallLocked(mod_id, &requests[i], modEnabled);
        if (h == 0) {
            // 回滚失败的句柄仍交还调用方，不能丢失尚存 Hook 的所有权。
            // Return handles whose rollback failed so callers retain ownership of surviving hooks.
            for (std::size_t index = installed.size(); index > 0; --index) {
                if (st.RemoveLocked(mod_id, installed[index - 1])) out_handles[index - 1] = 0;
            }
            return false;
        }
        installed.push_back(h);
        out_handles[i] = h;
    }
    return true;
}

CrimsonHookHandle ManagedHookManager::InstallExport(const char* mod_id,
                                                    const char* module_name_utf8,
                                                    const char* proc_name_utf8,
                                                    const CrimsonHookRequest* request) {
    if (!mod_id || !SafeModId(mod_id) || !proc_name_utf8 || !proc_name_utf8[0] ||
        !request || request->struct_size != sizeof(CrimsonHookRequest)) {
        return 0;
    }
    HMODULE mod = nullptr;
    if (!module_name_utf8 || !module_name_utf8[0]) {
        mod = GetModuleHandleW(nullptr);
    } else {
        const std::wstring wide = Utf8ToWide(module_name_utf8);
        if (wide.empty()) return 0;
        mod = GetModuleHandleW(wide.c_str());
    }
    if (!mod) return 0;
    void* proc = reinterpret_cast<void*>(GetProcAddress(mod, proc_name_utf8));
    if (!proc) return 0;

    CrimsonHookRequest resolved = *request;
    resolved.target = proc;
    return Install(mod_id, &resolved);
}

CrimsonHookHandle ManagedHookManager::InstallRttiVtable(const char* mod_id,
                                                        const CrimsonRttiVtableRequest* rtti_request,
                                                        const CrimsonHookRequest* hook_request,
                                                        CrimsonRttiVtableResult* out_rtti_result) {
    if (!mod_id || !SafeModId(mod_id) || !rtti_request || !hook_request ||
        hook_request->struct_size != sizeof(CrimsonHookRequest)) {
        return 0;
    }
    CrimsonRttiVtableResult localResult{};
    localResult.struct_size = sizeof(localResult);
    CrimsonRttiVtableResult* resultPtr = out_rtti_result ? out_rtti_result : &localResult;

    if (!scanner::FindRttiVtable(rtti_request, resultPtr) || !resultPtr->slot_address) {
        return 0;
    }
    CrimsonHookRequest resolved = *hook_request;
    resolved.target = resultPtr->slot_address;
    resolved.flags |= CRIMSON_HOOK_VTABLE_SLOT;
    return Install(mod_id, &resolved);
}

CrimsonHookHandle ManagedHookManager::ScanAndInstall(const char* mod_id,
                                                     const CrimsonScanRequest* scan_request,
                                                     const CrimsonHookRequest* hook_request,
                                                     CrimsonScanResult* out_scan_result) {
    if (!mod_id || !SafeModId(mod_id) || !scan_request || !hook_request ||
        hook_request->struct_size != sizeof(CrimsonHookRequest)) {
        return 0;
    }
    CrimsonScanResult localResult{};
    localResult.struct_size = sizeof(localResult);
    CrimsonScanResult* resultPtr = out_scan_result ? out_scan_result : &localResult;

    if (!scanner::ScanPattern(scan_request, resultPtr) || !resultPtr->match_address) {
        return 0;
    }
    CrimsonHookRequest resolvedHook = *hook_request;
    resolvedHook.target = resultPtr->match_address;
    return Install(mod_id, &resolvedHook);
}

bool ManagedHookManager::Enable(const char* mod_id, CrimsonHookHandle handle) {
    if (!mod_id || !SafeModId(mod_id) || handle == 0) return false;
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mutex);
    auto it = st.handles.find(handle);
    if (it == st.handles.end() || it->second->mod_id != mod_id) return false;
    auto& node = it->second;
    if (node->user_enabled) return true;
    auto chainIt = st.chains.find(node->key);
    if (chainIt == st.chains.end()) return false;
    node->user_enabled = true;
    st.RelinkChainLocked(*chainIt->second);
    return true;
}

bool ManagedHookManager::Disable(const char* mod_id, CrimsonHookHandle handle) {
    if (!mod_id || !SafeModId(mod_id) || handle == 0) return false;
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mutex);
    auto it = st.handles.find(handle);
    if (it == st.handles.end() || it->second->mod_id != mod_id) return false;
    auto& node = it->second;
    if (!node->user_enabled) return true;
    auto chainIt = st.chains.find(node->key);
    if (chainIt == st.chains.end()) return false;
    node->user_enabled = false;
    st.RelinkChainLocked(*chainIt->second);
    return true;
}

bool ManagedHookManager::SetBatchEnabled(const char* mod_id, const CrimsonHookHandle* handles,
                                         std::uint32_t count, bool enabled) {
    if (!mod_id || !SafeModId(mod_id)) return false;
    if (count > 0 && !handles) return false;

    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mutex);
    std::vector<TargetChain*> dirtyChains;
    const auto markDirty = [&](TargetChain* c) {
        if (std::find(dirtyChains.begin(), dirtyChains.end(), c) == dirtyChains.end()) {
            dirtyChains.push_back(c);
        }
    };

    if (!handles && count == 0) {
        for (auto& [_, node] : st.handles) {
            if (node->mod_id != mod_id) continue;
            if (node->user_enabled != enabled) {
                node->user_enabled = enabled;
                if (auto chainIt = st.chains.find(node->key); chainIt != st.chains.end()) {
                    markDirty(chainIt->second.get());
                }
            }
        }
    } else {
        // 先校验所有句柄均归属该模组，避免部分更新
        // Validate ownership of every handle first to avoid partial updates
        for (std::uint32_t i = 0; i < count; ++i) {
            auto it = st.handles.find(handles[i]);
            if (it == st.handles.end() || it->second->mod_id != mod_id) return false;
        }
        for (std::uint32_t i = 0; i < count; ++i) {
            auto& node = st.handles[handles[i]];
            if (node->user_enabled != enabled) {
                node->user_enabled = enabled;
                if (auto chainIt = st.chains.find(node->key); chainIt != st.chains.end()) {
                    markDirty(chainIt->second.get());
                }
            }
        }
    }

    for (TargetChain* c : dirtyChains) {
        st.RelinkChainLocked(*c);
    }
    return true;
}

bool ManagedHookManager::SetPriority(const char* mod_id, CrimsonHookHandle handle, std::int32_t new_priority) {
    if (!mod_id || !SafeModId(mod_id) || handle == 0) return false;
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mutex);
    auto it = st.handles.find(handle);
    if (it == st.handles.end() || it->second->mod_id != mod_id) return false;
    auto& node = it->second;
    if (node->priority == new_priority) return true;
    auto chainIt = st.chains.find(node->key);
    if (chainIt == st.chains.end()) return false;
    node->priority = new_priority;
    st.RelinkChainLocked(*chainIt->second);
    return true;
}

bool ManagedHookManager::Remove(const char* mod_id, CrimsonHookHandle handle) {
    if (!mod_id || !SafeModId(mod_id) || handle == 0) return false;
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mutex);
    return st.RemoveLocked(mod_id, handle);
}

bool ManagedHookManager::GetInfo(CrimsonHookHandle handle, CrimsonHookInfo* out_info) {
    if (handle == 0 || !out_info || out_info->struct_size != sizeof(CrimsonHookInfo)) return false;
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mutex);
    auto it = st.handles.find(handle);
    if (it == st.handles.end()) return false;
    const auto& node = it->second;
    auto chainIt = st.chains.find(node->key);
    if (chainIt == st.chains.end()) return false;
    const TargetChain& chain = *chainIt->second;

    std::uint32_t index = 0;
    for (std::size_t i = 0; i < chain.nodes.size(); ++i) {
        if (chain.nodes[i]->handle == handle) {
            index = static_cast<std::uint32_t>(i);
            break;
        }
    }
    FillHookInfoLocked(chain, *node, index, *out_info);
    return true;
}

bool ManagedHookManager::ListTargetHooks(void* target, bool is_vtable_slot,
                                         CrimsonHookInfo* out_infos, std::uint32_t max_count,
                                         std::uint32_t* out_total_count) {
    if (out_total_count) *out_total_count = 0;
    if (!target) return false;
    if (max_count > 0 && !out_infos) return false;

    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mutex);
    auto chainIt = st.chains.find(TargetKey{target, is_vtable_slot});
    if (chainIt == st.chains.end()) return true;

    const TargetChain& chain = *chainIt->second;
    const auto total = static_cast<std::uint32_t>(chain.nodes.size());
    if (out_total_count) *out_total_count = total;

    const std::uint32_t copyCount = std::min(total, max_count);
    for (std::uint32_t i = 0; i < copyCount; ++i) {
        if (out_infos[i].struct_size == 0) out_infos[i].struct_size = sizeof(CrimsonHookInfo);
        if (out_infos[i].struct_size != sizeof(CrimsonHookInfo)) return false;
        FillHookInfoLocked(chain, *chain.nodes[i], i, out_infos[i]);
    }
    return true;
}

bool ManagedHookManager::InspectTargetDetour(const void* target, CrimsonDetourInfo* out_info) {
    if (!scanner::InspectDetour(target, out_info)) return false;
    if (out_info->has_detour)
        HookModuleNameForAddress(out_info->destination, out_info->destination_module,
                                sizeof(out_info->destination_module));
    return true;
}
bool ManagedHookManager::ListModHooks(const char* mod_id, CrimsonHookInfo* out_infos,
                                      std::uint32_t max_count, std::uint32_t* out_total_count) {
    if (out_total_count) *out_total_count = 0;
    if (mod_id && !SafeModId(mod_id)) return false;
    if (max_count > 0 && !out_infos) return false;

    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mutex);
    std::uint32_t total = 0;
    std::uint32_t copied = 0;
    for (const auto& [_, chainPtr] : st.chains) {
        const TargetChain& chain = *chainPtr;
        for (std::size_t i = 0; i < chain.nodes.size(); ++i) {
            const auto& node = *chain.nodes[i];
            if (mod_id && node.mod_id != mod_id) continue;
            if (copied < max_count) {
                if (out_infos[copied].struct_size == 0) out_infos[copied].struct_size = sizeof(CrimsonHookInfo);
                if (out_infos[copied].struct_size != sizeof(CrimsonHookInfo)) return false;
                FillHookInfoLocked(chain, node, static_cast<std::uint32_t>(i), out_infos[copied]);
                ++copied;
            }
            ++total;
        }
    }
    if (out_total_count) *out_total_count = total;
    return true;
}

bool ManagedHookManager::GetDiagnostics(CrimsonHookDiagnostics* out_diag) {
    if (!out_diag || out_diag->struct_size != sizeof(CrimsonHookDiagnostics)) return false;
    const std::uint32_t savedSize = out_diag->struct_size;
    *out_diag = {};
    out_diag->struct_size = savedSize;

    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mutex);
    out_diag->total_hooks = static_cast<std::uint32_t>(st.handles.size());
    out_diag->total_targets = static_cast<std::uint32_t>(st.chains.size());
    for (const auto& [_, chainPtr] : st.chains) {
        const TargetChain& chain = *chainPtr;
        const auto depth = static_cast<std::uint32_t>(chain.nodes.size());
        if (depth > 1) ++out_diag->shared_targets;
        if (depth > out_diag->max_chain_depth) out_diag->max_chain_depth = depth;
        if (chain.key.is_vtable_slot) ++out_diag->vtable_targets;
        else ++out_diag->inline_targets;
        if (chain.preexisting_detour) ++out_diag->preexisting_detour_targets;
        for (const auto& node : chain.nodes) {
            if (node->IsEffectivelyEnabled()) ++out_diag->enabled_hooks;
        }
    }
    out_diag->last_error_code = st.last_error_code;
    CopyBoundedString(out_diag->last_error_stage, sizeof(out_diag->last_error_stage), st.last_error_stage);
    return true;
}

void ManagedHookManager::SyncModEnabledState(const std::string& mod_id, bool mod_enabled) {
    if (mod_id.empty()) return;
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mutex);
    std::vector<TargetChain*> dirtyChains;
    for (auto& [_, node] : st.handles) {
        if (node->mod_id != mod_id) continue;
        if (node->mod_enabled == mod_enabled) continue;
        node->mod_enabled = mod_enabled;
        if ((node->flags & CRIMSON_HOOK_AUTO_DISABLE_WITH_MOD) != 0) {
            if (auto chainIt = st.chains.find(node->key); chainIt != st.chains.end()) {
                if (std::find(dirtyChains.begin(), dirtyChains.end(), chainIt->second.get()) == dirtyChains.end()) {
                    dirtyChains.push_back(chainIt->second.get());
                }
            }
        }
    }
    for (TargetChain* c : dirtyChains) {
        st.RelinkChainLocked(*c);
    }
}

bool ManagedHookManager::RemoveModHooks(const std::string& mod_id) {
    if (mod_id.empty()) return false;
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mutex);
    std::vector<CrimsonHookHandle> toRemove;
    for (const auto& [h, node] : st.handles) {
        if (node->mod_id == mod_id) toRemove.push_back(h);
    }
    bool removed = true;
    for (CrimsonHookHandle h : toRemove)
        if (!st.RemoveLocked(mod_id.c_str(), h)) removed = false;
    for (auto it = st.windows_hooks.begin(); it != st.windows_hooks.end();) {
        const auto current = it++;
        if (current->second->mod_id == mod_id && !st.RemoveWindowsHookLocked(mod_id.c_str(), current->first, true))
            removed = false;
    }
    return removed;
}

bool ManagedHookManager::Shutdown() {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.mutex);
    bool detached = true;
    for (auto it = st.windows_hooks.begin(); it != st.windows_hooks.end();) {
        const auto current = it++;
        if (!st.RemoveWindowsHookLocked(nullptr, current->first, true)) detached = false;
    }
    for (auto& [_, chain] : st.chains) {
        for (const auto& node : chain->nodes) {
            node->user_enabled = false;
            node->next_relay.SetTarget(chain->real_trampoline);
        }
        if (!st.TeardownChainLocked(*chain)) detached = false;
    }
    if (!detached) return false;
    st.chains.clear();
    st.handles.clear();
    return true;
}

} // namespace cmm::hook
