// 模组菜单覆盖层的函数 Hook 事务层：基于 MinHook 批量安装/卸载函数钩子，并提供运行时在途调用守卫与函数入口跳板诊断。
// Mod-menu overlay function-hook transaction layer: batch installs/removes function hooks via MinHook, plus runtime in-flight call guards and function-entry detour diagnostics.
#include "cmm_function_hooks.h"
#include "../../core/cmm_log.h"
#include "../../core/cmm_memory_scanner.h"

#include <MinHook.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <utility>

namespace cmm::hook {
namespace {

// 安装/卸载事务的互斥锁
// Mutex serializing hook install/remove transactions
std::mutex g_functionHooksMutex;
// 多个模组可准备同一映像，成功后不再重复占用预留槽。
// Multiple mods may prepare the same image; successful preparation does not consume another reserved slot.
std::vector<std::pair<std::uintptr_t, std::size_t>> g_preparedHookModules;
// 运行时 Hook 生命周期状态：0=活动，1=开始卸载，2=已卸载
// Runtime hook lifecycle state: 0=active, 1=teardown started, 2=torn down
std::atomic<int> g_runtimeHooksTornDown{kRuntimeHooksActive};
// 当前在途（正在执行的）Hook 回调计数
// Count of in-flight (currently executing) hook callbacks
std::atomic<std::uint32_t> g_activeRuntimeHookCalls{0};

// 解析地址所属模块的文件名（转 UTF-8），用于日志诊断；失败时返回占位串
// Resolve the UTF-8 file name of the module containing the address, for log diagnostics; returns a placeholder on failure
std::string HookModuleNameString(const void* address) {
    if (!address) return "n/a";
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(address), &module) ||
        !module) {
        return "unknown";
    }
    std::array<wchar_t, 32768> path{};
    const DWORD length = GetModuleFileNameW(
        module, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return "unknown";
    const wchar_t* name = path.data();
    // 取最后一个路径分隔符之后的文件名
    // Keep only the file name after the last path separator
    for (const wchar_t* cursor = path.data(); *cursor; ++cursor) {
        if (*cursor == L'\\' || *cursor == L'/') name = cursor + 1;
    }
    const int bytes = WideCharToMultiByte(
        CP_UTF8, 0, name, -1, nullptr, 0, nullptr, nullptr);
    if (bytes <= 1) return "unknown";
    std::string result(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, name, -1, result.data(), bytes, nullptr, nullptr);
    result.pop_back();
    return result;
}

// 记录 Hook 失败的结构化告警：目标地址打码，只输出所在模块名
// Log a structured warning for a hook failure: target address redacted, only module names reported
void LogFunctionHookFailure(const char* stage, int requestIndex,
                            const FunctionHookRequest* request,
                            MH_STATUS result) {
    const std::string targetModule =
        HookModuleNameString(request ? request->target : nullptr);
    const std::string replacementModule =
        HookModuleNameString(request ? request->replacement : nullptr);
    LogWarn("function_hook_failed=1; stage=%s; request_index=%d; status=%d; "
            "status_name=%s; target_module=%s; replacement_module=%s; "
            "target_location_redacted=1",
            stage ? stage : "unknown", requestIndex, static_cast<int>(result),
            MH_StatusToString(result), targetModule.c_str(),
            replacementModule.c_str());
}

// 把 MH_CreateHook 的失败原因映射为可读诊断标签
// Map an MH_CreateHook failure reason to a readable diagnostic label
const char* FunctionHookCreateFailureReasonName(
    MH_CREATE_HOOK_FAILURE_REASON reason) {
    switch (reason) {
        case MH_CREATE_HOOK_FAILURE_TRAMPOLINE_BUFFER:
            return "trampoline_buffer_allocation";
        case MH_CREATE_HOOK_FAILURE_HOOK_ENTRY:
            return "hook_entry_allocation";
        case MH_CREATE_HOOK_FAILURE_TRAMPOLINE_DECODE:
            return "trampoline_decode";
        default:
            return "unknown";
    }
}

// 输出 MH_CreateHook 的诊断详情（VirtualAlloc/VirtualQuery 尝试与失败计数）
// Emit MH_CreateHook diagnostic details (VirtualAlloc/VirtualQuery attempt and failure counters)
void LogFunctionHookCreateFailureDetail(
    const MH_CREATE_HOOK_DIAGNOSTIC& diagnostic) {
    LogWarn("function_hook_create_detail=%s; virtual_alloc_attempts=%u; "
            "virtual_alloc_last_error=%lu; virtual_query_calls=%u; "
            "virtual_query_failures=%u; virtual_query_last_error=%lu",
            FunctionHookCreateFailureReasonName(diagnostic.reason),
            diagnostic.virtualAllocAttempts,
            static_cast<unsigned long>(diagnostic.virtualAllocError),
            diagnostic.virtualQueryCalls,
            diagnostic.virtualQueryFailures,
            static_cast<unsigned long>(diagnostic.virtualQueryLastError));
}

// 回滚失败时保留 Hook 所有权：把请求信息写回 hook 描述
// On rollback failure, retain hook ownership by writing the request info back into the hook descriptor
void RetainFunctionHookRequest(const FunctionHookRequest& request) {
    request.hook->target = request.target;
    request.hook->original = request.original;
    request.hook->replacement = request.replacement;
    request.hook->installed = true;
}

// 回滚成功时清空 hook 描述与原函数槽
// On successful rollback, clear the hook descriptor and the original-function slot
void ClearFunctionHookRequest(const FunctionHookRequest& request) {
    *request.original = nullptr;
    *request.hook = {};
}

// 计算带符号相对（RIP 相对）跳转的目标地址，全程做溢出保护
// Compute the destination of a signed relative (RIP-relative) jump with overflow checks throughout
bool ResolveSignedRelativeAddress(const std::uint8_t* instruction,
                                  std::size_t instructionSize,
                                  std::int32_t displacement,
                                  const std::uint8_t** destination) {
    if (!instruction || !destination) return false;
    const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(instruction);
    if (instructionSize > std::numeric_limits<std::uintptr_t>::max() - address)
        return false;
    const std::uintptr_t next = address + instructionSize;
    // 负位移：向低地址回退
    // Negative displacement: step back toward lower addresses
    if (displacement < 0) {
        const std::uintptr_t magnitude = static_cast<std::uintptr_t>(
            -static_cast<std::int64_t>(displacement));
        if (magnitude > next) return false;
        *destination = reinterpret_cast<const std::uint8_t*>(next - magnitude);
        return true;
    }
    // 正位移：向高地址前进
    // Positive displacement: step forward toward higher addresses
    const std::uintptr_t positive = static_cast<std::uintptr_t>(displacement);
    if (positive > std::numeric_limits<std::uintptr_t>::max() - next)
        return false;
    *destination = reinterpret_cast<const std::uint8_t*>(next + positive);
    return true;
}

} // namespace

// RAII 守卫：构造时在途调用计数 +1
// RAII guard: increments the in-flight call count on construction
ScopedRuntimeHookCall::ScopedRuntimeHookCall() noexcept {
    g_activeRuntimeHookCalls.fetch_add(1, std::memory_order_acq_rel);
}

// 析构时在途调用计数 -1
// Decrements the in-flight call count on destruction
ScopedRuntimeHookCall::~ScopedRuntimeHookCall() {
    g_activeRuntimeHookCalls.fetch_sub(1, std::memory_order_acq_rel);
}

// 读取运行时 Hook 卸载状态
// Read the runtime hook teardown state
int GetRuntimeHooksTeardownState() noexcept {
    return g_runtimeHooksTornDown.load(std::memory_order_acquire);
}

// 设置运行时 Hook 卸载状态
// Set the runtime hook teardown state
void SetRuntimeHooksTeardownState(int state) noexcept {
    std::lock_guard<std::mutex> lock(g_functionHooksMutex);
    if (state != kRuntimeHooksActive) g_preparedHookModules.clear();
    g_runtimeHooksTornDown.store(state, std::memory_order_release);
}

// 运行时 Hook 是否仍处于活动状态
// Whether runtime hooks are still active
bool IsRuntimeHooksActive() noexcept {
    return g_runtimeHooksTornDown.load(std::memory_order_acquire) ==
        kRuntimeHooksActive;
}

// 读取当前在途 Hook 回调计数
// Read the current in-flight hook callback count
std::uint32_t GetActiveRuntimeHookCallCount() noexcept {
    return g_activeRuntimeHookCalls.load(std::memory_order_acquire);
}

// 轮询等待在途 Hook 回调排空；连续 3 次读到 0 才视为稳定，超时返回 false
// Poll until in-flight hook callbacks drain; only 3 consecutive zero reads count as stable, returns false on timeout
bool WaitForRuntimeHookCallsToDrain(DWORD timeoutMilliseconds) {
    const ULONGLONG start = GetTickCount64();
    unsigned stableZeroSamples = 0;
    for (;;) {
        if (g_activeRuntimeHookCalls.load(std::memory_order_acquire) == 0) {
            // 连续 3 次为 0 才认为稳定，避免瞬时抖动误判
            // Require 3 consecutive zeros to avoid misreading transient jitter
            if (++stableZeroSamples >= 3) return true;
        } else {
            stableZeroSamples = 0;
        }
        if (GetTickCount64() - start >= timeoutMilliseconds) return false;
        Sleep(1);
    }
}

bool PrepareModuleHookMemory(const char* module_name_utf8) {
    // 查询期间保持命名模块的引用，防止读取 PE 头时模块被另一线程卸载。
    // Hold a named module reference while querying its PE headers to prevent concurrent unloading.
    HMODULE heldModule = nullptr;
    if (module_name_utf8 && module_name_utf8[0]) {
        const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            module_name_utf8, -1, nullptr, 0);
        if (count <= 1 || count > 32768) return false;
        std::wstring name(static_cast<std::size_t>(count), L'\0');
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, module_name_utf8,
                -1, name.data(), count) != count ||
            !GetModuleHandleExW(0, name.c_str(), &heldModule)) return false;
    }
    struct ModuleReference {
        HMODULE value;
        ~ModuleReference() { if (value) FreeLibrary(value); }
    } moduleReference{heldModule};
    CrimsonModuleInfo image{};
    image.struct_size = sizeof(image);
    if (!scanner::QueryModuleInfo(module_name_utf8, &image) || !image.base_address || !image.image_size) return false;

    std::lock_guard<std::mutex> lock(g_functionHooksMutex);
    if (!IsRuntimeHooksActive()) return false;
    const MH_STATUS initialized = MH_Initialize();
    if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED) return false;
    if (initialized == MH_OK) g_preparedHookModules.clear();
    const auto base = reinterpret_cast<std::uintptr_t>(image.base_address);
    const auto key = std::make_pair(base, image.image_size);
    if (std::find(g_preparedHookModules.begin(), g_preparedHookModules.end(), key) != g_preparedHookModules.end()) return true;
    if (g_preparedHookModules.size() >= 128) return false;

    // 中点两侧保留映像半径和 64 KiB 余量，使整张映像到预留页均在 rel32 范围内。
    // Leave the image radius and a 64 KiB margin around its midpoint so the reserved page remains within rel32 reach of the entire image.
    constexpr std::uintptr_t kRel32Reach = 0x7fff0000;
    constexpr std::uintptr_t kPreferredRange = 0x40000000;
    const auto radius = image.image_size / 2 + image.image_size % 2;
    if (radius >= kRel32Reach || image.image_size > std::numeric_limits<std::uintptr_t>::max() - base) return false;
    const auto range = std::min(kPreferredRange, kRel32Reach - radius);
    if (range < 0x10000) return false;
    const MH_STATUS result = MH_ReserveTrampolineMemory(
        reinterpret_cast<void*>(base + image.image_size / 2), range);
    if (result != MH_OK) {
        LogWarn("optional_hook_memory_unavailable=1; status=%d; module=%s",
            static_cast<int>(result), HookModuleNameString(image.base_address).c_str());
        return false;
    }
    g_preparedHookModules.push_back(key);
    return true;
}

// 校验 [pointer, pointer+size) 是否完全落在已提交且可读（非 GUARD/NOACCESS）的内存页中
// Verify that [pointer, pointer+size) lies entirely in committed, readable (not GUARD/NOACCESS) pages
bool IsReadableImageMemory(const void* pointer, std::size_t size) {
    if (!pointer || size == 0) return false;
    const std::uintptr_t begin = reinterpret_cast<std::uintptr_t>(pointer);
    if (size > std::numeric_limits<std::uintptr_t>::max() - begin) return false;
    const std::uintptr_t end = begin + size;
    std::uintptr_t cursor = begin;
    while (cursor < end) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<const void*>(cursor), &info,
                         sizeof(info)) != sizeof(info) ||
            info.State != MEM_COMMIT ||
            (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) {
            return false;
        }
        const std::uintptr_t regionBegin =
            reinterpret_cast<std::uintptr_t>(info.BaseAddress);
        if (info.RegionSize == 0 ||
            info.RegionSize >
                std::numeric_limits<std::uintptr_t>::max() - regionBegin) {
            return false;
        }
        const std::uintptr_t regionEnd = regionBegin + info.RegionSize;
        if (regionEnd <= cursor) return false;
        // 跳到下一个内存区域继续检查
        // Skip ahead to the next memory region and keep checking
        cursor = regionEnd;
    }
    return true;
}

// 判断地址是否位于已提交的可执行页（疑似 Detour 跳转目标）
// Check whether the address lies in committed executable pages (a plausible detour target)
bool IsCommittedExecutableDetourTarget(const void* address) {
    if (!address) return false;
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(address, &info, sizeof(info)) != sizeof(info) ||
        info.State != MEM_COMMIT ||
        (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) {
        return false;
    }
    // 只接受可执行保护属性白名单
    // Only accept whitelisted execute-protection flags
    switch (info.Protect & 0xffu) {
        case PAGE_EXECUTE:
        case PAGE_EXECUTE_READ:
        case PAGE_EXECUTE_READWRITE:
        case PAGE_EXECUTE_WRITECOPY:
            return true;
        default:
            return false;
    }
}

// 解码函数入口已存在的跳转（E9/EB/FF 25/48 B8/49 BB 等编码），用于识别链式 Hook
// Decode a pre-existing jump at the function entry (E9 / EB / FF 25 / 48 B8 / 49 BB encodings) to detect chained hooks
bool DecodeFunctionEntryDetour(const std::uint8_t* entry,
                               FunctionEntryDetour* detour) {
    if (detour) *detour = {};
    if (!entry || !detour || !IsReadableImageMemory(entry, 2)) return false;

    const std::uint8_t* destination = nullptr;
    std::size_t overwrittenBytes = 0;
    const char* encoding = nullptr;
    // E9 rel32：5 字节近跳转
    // E9 rel32: 5-byte near jump
    if (entry[0] == 0xe9) {
        std::int32_t displacement = 0;
        if (!IsReadableImageMemory(entry, 5)) return false;
        std::memcpy(&displacement, entry + 1, sizeof(displacement));
        if (!ResolveSignedRelativeAddress(entry, 5, displacement, &destination))
            return false;
        overwrittenBytes = 5;
        encoding = "rel32_jump";
    // EB rel8：2 字节短跳转
    // EB rel8: 2-byte short jump
    } else if (entry[0] == 0xeb) {
        if (!IsReadableImageMemory(entry, 2) ||
            !ResolveSignedRelativeAddress(
                entry, 2, static_cast<std::int8_t>(entry[1]), &destination)) {
            return false;
        }
        overwrittenBytes = 2;
        encoding = "rel8_jump";
    // FF 25 [RIP+disp]：间接跳转；disp==0 时为 14 字节内联形式
    // FF 25 [RIP+disp]: indirect jump; 14-byte inline form when disp==0
    } else if (entry[0] == 0xff && entry[1] == 0x25) {
        std::int32_t displacement = 0;
        if (!IsReadableImageMemory(entry, 6)) return false;
        std::memcpy(&displacement, entry + 2, sizeof(displacement));
        const std::uint8_t* pointerSlot = nullptr;
        if (!ResolveSignedRelativeAddress(entry, 6, displacement, &pointerSlot) ||
            !IsReadableImageMemory(pointerSlot, sizeof(destination))) {
            return false;
        }
        std::memcpy(&destination, pointerSlot, sizeof(destination));
        overwrittenBytes = displacement == 0 ? 14 : 6;
        encoding = displacement == 0 ? "rip_indirect_jump_inline"
                                     : "rip_indirect_jump";
        if (displacement == 0 && !IsReadableImageMemory(entry, overwrittenBytes))
            return false;
    // 48 B8 mov rax, imm64 + FF E0 jmp rax
    // 48 B8 mov rax, imm64 + FF E0 jmp rax
    } else if (entry[0] == 0x48 && entry[1] == 0xb8) {
        if (!IsReadableImageMemory(entry, 12) ||
            entry[10] != 0xff || entry[11] != 0xe0) {
            return false;
        }
        std::memcpy(&destination, entry + 2, sizeof(destination));
        overwrittenBytes = 12;
        encoding = "mov_rax_jump_rax";
    // 49 BB/BA mov r11/r10, imm64 + 41 FF E3/E2 jmp r11/r10
    // 49 BB/BA mov r11/r10, imm64 + 41 FF E3/E2 jmp r11/r10
    } else if (entry[0] == 0x49 && (entry[1] == 0xbb || entry[1] == 0xba)) {
        if (!IsReadableImageMemory(entry, 13) ||
            entry[10] != 0x41 || entry[11] != 0xff ||
            entry[12] != (entry[1] == 0xbb ? 0xe3 : 0xe2)) {
            return false;
        }
        std::memcpy(&destination, entry + 2, sizeof(destination));
        overwrittenBytes = 13;
        encoding = entry[1] == 0xbb ? "mov_r11_jump_r11" : "mov_r10_jump_r10";
    }
    // 目标必须有效、不是入口自身、且位于可执行页
    // Destination must be valid, not the entry itself, and in executable pages
    if (!destination || destination == entry ||
        !IsCommittedExecutableDetourTarget(destination)) {
        return false;
    }
    detour->overwrittenBytes = overwrittenBytes;
    detour->destination = destination;
    detour->encoding = encoding;
    return true;
}

// 沿入口跳转穿透无模块归属的中继跳板（如 MinHook 跨 2GB relay），最多追踪 maxHops 跳
// Follow entry jumps through unowned relay stubs (such as MinHook's >2GB relay) for up to maxHops hops
const void* ResolveFunctionEntryDetourTarget(const void* entry,
                                             std::size_t maxHops) {
    const void* current = entry;
    for (std::size_t hop = 0; hop < maxHops && current; ++hop) {
        FunctionEntryDetour detour{};
        if (!DecodeFunctionEntryDetour(
                static_cast<const std::uint8_t*>(current), &detour)) {
            break;
        }
        current = detour.destination;
        // 落点已归属具体 PE 模块时停止追踪，避免穿透第三方 Hook 本身
        // Stop once the destination belongs to a concrete PE module so we do not pierce third-party hooks themselves
        if (HookModuleNameString(current) != "unknown") break;
    }
    return current;
}

// 把地址所属模块名安全拷贝到调用方缓冲区（截断保底）并返回该缓冲区
// Safely copy the module name for the address into the caller's buffer (truncation-safe) and return it
const char* HookModuleNameForAddress(const void* address, char* buffer,
                                     std::size_t bufferSize) {
    if (!buffer || bufferSize == 0) return "unknown";
    const std::string name = HookModuleNameString(address);
    const std::size_t copyLen =
        (name.size() < bufferSize - 1) ? name.size() : (bufferSize - 1);
    std::memcpy(buffer, name.data(), copyLen);
    buffer[copyLen] = '\0';
    return buffer;
}

// 查询 hook 是否已安装（加锁读取）
// Query whether the hook is installed (under lock)
bool IsFunctionHookInstalled(const FunctionHook* hook) {
    std::lock_guard<std::mutex> lock(g_functionHooksMutex);
    return hook && hook->installed;
}

// 查询 hook 的目标地址与给定地址是否一致（NotInstalled/Matching/Different）
// Compare the hook's target against the given address (NotInstalled / Matching / Different)
FunctionHookTargetState GetFunctionHookTargetState(const FunctionHook* hook,
                                                   const void* target) {
    std::lock_guard<std::mutex> lock(g_functionHooksMutex);
    if (!hook || !hook->installed) return FunctionHookTargetState::NotInstalled;
    return hook->target == target ? FunctionHookTargetState::Matching
                                  : FunctionHookTargetState::Different;
}

// 批量安装函数 Hook：校验请求 -> 初始化 MinHook -> 逐个 CreateHook -> QueueEnable + ApplyQueued；任一阶段失败则整体回滚
// Batch-install function hooks: validate requests -> initialize MinHook -> CreateHook one by one -> QueueEnable + ApplyQueued; any failure rolls the whole batch back
bool InstallFunctionHooks(const std::vector<FunctionHookRequest>& requests,
                          HookInstallDiagnostic* diagnostic) {
    if (diagnostic) *diagnostic = {};
    const auto failure = [diagnostic](const char* reason, MH_STATUS status) {
        if (diagnostic) *diagnostic = {reason, MH_StatusToString(status)};
    };
    std::lock_guard<std::mutex> lock(g_functionHooksMutex);
    // 空请求列表直接失败
    // Reject an empty request list
    if (requests.empty()) {
        if (diagnostic) diagnostic->reason = "empty_request_list";
        LogFunctionHookFailure("empty_request_list", -1, nullptr,
                               MH_ERROR_NOT_CREATED);
        return false;
    }
    // 运行时 Hook 已卸载则拒绝安装
    // Refuse to install once runtime hooks have been torn down
    if (g_runtimeHooksTornDown.load(std::memory_order_acquire) !=
        kRuntimeHooksActive) {
        if (diagnostic) diagnostic->reason = "runtime_hooks_torn_down";
        LogFunctionHookFailure("runtime_hooks_torn_down", -1, nullptr,
                               MH_ERROR_DISABLED);
        return false;
    }
    // 预校验所有请求，避免安装到一半才发现非法项
    // Pre-validate every request to avoid half-installed batches
    for (std::size_t requestIndex = 0; requestIndex < requests.size();
         ++requestIndex) {
        const FunctionHookRequest& request = requests[requestIndex];
        if (!request.hook || !request.target || !request.replacement ||
            !request.original || request.hook->installed) {
            if (diagnostic) diagnostic->reason = "invalid_request";
            LogFunctionHookFailure("invalid_request",
                                   static_cast<int>(requestIndex), &request,
                                   MH_ERROR_NOT_CREATED);
            return false;
        }
    }

    // 初始化 MinHook（已初始化则幂等返回）
    // Initialize MinHook (idempotent if already initialized)
    const MH_STATUS initializeResult = MH_Initialize();
    if (initializeResult != MH_OK &&
        initializeResult != MH_ERROR_ALREADY_INITIALIZED) {
        failure("initialize", initializeResult);
        LogFunctionHookFailure("initialize", -1, nullptr, initializeResult);
        return false;
    }

    MH_STATUS result = MH_OK;
    std::size_t failedRequestIndex = requests.size();
    for (std::size_t requestIndex = 0; requestIndex < requests.size();
         ++requestIndex) {
        const FunctionHookRequest& request = requests[requestIndex];
        // 安装前解码入口已有跳板，用于链式 Hook 诊断
        // Decode any pre-existing entry detour before hooking, for chained-hook diagnostics
        FunctionEntryDetour existingDetour{};
        const bool chainsExistingEntry = DecodeFunctionEntryDetour(
            reinterpret_cast<const std::uint8_t*>(request.target),
            &existingDetour);
        result = MH_CreateHook(request.target, request.replacement,
                               request.original);
        if (result != MH_OK) {
            failure("create", result);
            failedRequestIndex = requestIndex;
            break;
        }
        // 入口已有跳转：记录链式信息（trampoline 已创建）
        // Entry already detoured: log chaining info (trampoline created)
        if (chainsExistingEntry) {
            if (diagnostic) diagnostic->chainedEntry = true;
            const std::string destinationModule =
                HookModuleNameString(existingDetour.destination);
            LogInfo("preexisting_entry_transfer=1; request_index=%u; "
                    "encoding=%s; overwritten_bytes=%llu; "
                    "destination_module=%s; chain_status=trampoline_created; "
                    "target_location_redacted=1",
                    static_cast<unsigned>(requestIndex),
                    existingDetour.encoding,
                    static_cast<unsigned long long>(
                        existingDetour.overwrittenBytes),
                    destinationModule.c_str());
        }
    }

    // Create 阶段失败：回滚此前已创建的 Hook
    // Create phase failed: roll back hooks created so far
    if (result != MH_OK) {
        MH_CREATE_HOOK_DIAGNOSTIC createFailureDiagnostic{};
        MH_GetLastCreateHookDiagnostic(&createFailureDiagnostic);
        std::size_t retainedHookCount = 0;
        for (std::size_t index = 0; index < failedRequestIndex; ++index) {
            const FunctionHookRequest& request = requests[index];
            // 尝试移除已创建的 Hook；移除失败则保留所有权并告警
            // Try removing the created hook; on failure retain ownership and warn
            const MH_STATUS removeResult = MH_RemoveHook(request.target);
            if (removeResult == MH_OK) {
                ClearFunctionHookRequest(request);
            } else {
                RetainFunctionHookRequest(request);
                ++retainedHookCount;
                LogFunctionHookFailure("rollback_create_remove",
                                       static_cast<int>(index), &request,
                                       removeResult);
            }
        }
        LogFunctionHookFailure(
            "create", static_cast<int>(failedRequestIndex),
            failedRequestIndex < requests.size() ? &requests[failedRequestIndex]
                                                 : nullptr,
            result);
        if (retainedHookCount != 0) {
            LogWarn("function_hook_rollback_incomplete=1; retained_hooks=%u; "
                    "ownership_retained=1",
                    static_cast<unsigned>(retainedHookCount));
        }
        LogFunctionHookCreateFailureDetail(createFailureDiagnostic);
        return false;
    }

    // 第二阶段：入队启用全部 Hook
    // Phase 2: queue-enable all hooks
    for (std::size_t requestIndex = 0; requestIndex < requests.size();
         ++requestIndex) {
        result = MH_QueueEnableHook(requests[requestIndex].target);
        if (result != MH_OK) {
            failure("queue_enable", result);
            failedRequestIndex = requestIndex;
            break;
        }
    }
    // 应用队列，使 Hook 正式生效
    // Apply the queue so the hooks take effect
    if (result == MH_OK) {
#ifdef CMM_UNIT_TESTS
        for (const auto& request : requests)
            if (request.beforeEnableForTest) request.beforeEnableForTest(request.target);
#endif
        result = MH_ApplyQueued();
        if (result != MH_OK) {
            failure("apply_queued", result);
            if (requests.size() == 1) failedRequestIndex = 0;
        }
    }

    // Enable 阶段失败：先入队禁用、再移除，尽量整体回滚
    // Enable phase failed: queue-disable then remove, rolling back as a whole
    if (result != MH_OK) {
        MH_STATUS queueDisableResult = MH_OK;
        for (const FunctionHookRequest& request : requests) {
            const MH_STATUS disableResult = MH_QueueDisableHook(request.target);
            if (queueDisableResult == MH_OK && disableResult != MH_OK)
                queueDisableResult = disableResult;
        }
        const MH_STATUS applyDisableResult = MH_ApplyQueued();
        std::size_t retainedHookCount = 0;
        for (std::size_t index = 0; index < requests.size(); ++index) {
            const FunctionHookRequest& request = requests[index];
            // Enable 回滚同样先移除；失败则保留所有权
            // Enable-phase rollback also removes first; on failure ownership is retained
            const MH_STATUS removeResult = MH_RemoveHook(request.target);
            if (removeResult == MH_OK) {
                ClearFunctionHookRequest(request);
            } else {
                RetainFunctionHookRequest(request);
                ++retainedHookCount;
                LogFunctionHookFailure("rollback_enable_remove",
                                       static_cast<int>(index), &request,
                                       removeResult);
            }
        }
        if (diagnostic && requests.size() == 1 &&
            result == MH_ERROR_HOOK_PATCH_MODIFIED && queueDisableResult == MH_OK &&
            applyDisableResult == MH_OK && retainedHookCount == 0) {
            diagnostic->retryableEntryChange = true;
        }
        LogFunctionHookFailure(
            "enable",
            failedRequestIndex < requests.size()
                ? static_cast<int>(failedRequestIndex)
                : -1,
            failedRequestIndex < requests.size() ? &requests[failedRequestIndex]
                                                 : nullptr,
            result);
        if (queueDisableResult != MH_OK) {
            LogFunctionHookFailure("rollback_disable_queue", -1, nullptr,
                                   queueDisableResult);
        }
        if (applyDisableResult != MH_OK) {
            LogFunctionHookFailure("rollback_disable_apply", -1, nullptr,
                                   applyDisableResult);
        }
        if (retainedHookCount != 0) {
            LogWarn("function_hook_rollback_incomplete=1; retained_hooks=%u; "
                    "ownership_retained=1",
                    static_cast<unsigned>(retainedHookCount));
        }
        return false;
    }

    // 全部成功：把请求信息写回各 hook 描述，标记 installed
    // All succeeded: write request info back into each hook descriptor and mark it installed
    for (const FunctionHookRequest& request : requests)
        RetainFunctionHookRequest(request);
    return true;
}

// 批量禁用函数 Hook 但保留 trampoline：之后不再有新调用进入，在途调用仍可安全返回原函数
// Batch-disable function hooks but keep their trampolines: no new calls enter, in-flight calls can still return through the original
bool DisableFunctionHooks(const std::vector<FunctionHook*>& hooks) {
    std::lock_guard<std::mutex> lock(g_functionHooksMutex);
    bool success = true;
    for (FunctionHook* hook : hooks) {
        if (!hook || !hook->installed || !hook->target) continue;
        const auto result = MH_DisableHook(hook->target);
        if (result != MH_OK && result != MH_ERROR_DISABLED) {
            LogFunctionHookFailure("disable", -1, nullptr, result);
            success = false;
        }
    }
    return success;
}

// 批量卸载函数 Hook：先逐个禁用，再逐个移除并清空描述；单个失败不中断遍历，失败项保留描述供下次重试。
// Batch-remove function hooks: disable each one, then remove each and clear the descriptor; a single failure does not stop the
// traversal, and failed entries keep their descriptor so a later call can retry.
// 移除使用 MH_RemoveHookRetainingTrampoline。
// Removal uses MH_RemoveHookRetainingTrampoline.
// 无法证明"已进入 detour 但尚未增加在途计数"的线程已经退出（入口跳转与计数增加之间存在窗口）。
// A thread that entered the detour but has not yet incremented the in-flight counter cannot be proven to have exited.
// 释放跳板会让这类在途调用跳进已释放内存，因此跳板保留至进程退出。
// Freeing the trampoline would let such an in-flight call jump into freed memory, so trampolines are retained until process exit.
bool RemoveFunctionHooks(const std::vector<FunctionHook*>& hooks) {
    std::lock_guard<std::mutex> lock(g_functionHooksMutex);
    // 收集仍处于安装状态且字段完整的有效 Hook
    // Collect hooks that are still installed with all fields intact
    std::vector<FunctionHook*> active;
    active.reserve(hooks.size());
    for (FunctionHook* hook : hooks) {
        if (hook && hook->installed && hook->target && hook->original &&
            hook->replacement) {
            active.push_back(hook);
        }
    }
    if (active.empty()) return true;

    // 先禁用全部活动 Hook；逐个记录失败但继续处理其余 Hook
    // Disable all active hooks first; record each failure but keep processing the rest
    bool success = true;
    for (FunctionHook* hook : active) {
        const auto result = MH_DisableHook(hook->target);
        if (result != MH_OK && result != MH_ERROR_DISABLED) {
            LogFunctionHookFailure("disable", -1, nullptr, result);
            success = false;
        }
    }
    for (FunctionHook* hook : active) {
        const MH_STATUS removeResult = MH_RemoveHookRetainingTrampoline(hook->target);
        if (removeResult != MH_OK) {
            const FunctionHookRequest request{
                hook, hook->target, hook->replacement, hook->original};
            LogFunctionHookFailure("remove", -1, &request, removeResult);
            success = false;
            continue;
        }
        // 跳板保留至进程退出（见函数头注释）；调用方的强类型原函数槽随描述一并清空。
        // The trampoline is retained until process exit (see the function-header comment); the caller's typed original slot is cleared together with the descriptor.
        *hook = {};
    }
    return success;
}

} // namespace cmm::hook
