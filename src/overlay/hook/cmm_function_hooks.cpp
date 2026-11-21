#include "cmm_function_hooks.h"
#include "../../core/cmm_log.h"

#include <MinHook.h>

#include <array>
#include <atomic>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>

namespace cmm::hook {
namespace {

std::mutex g_functionHooksMutex;
std::atomic<int> g_runtimeHooksTornDown{kRuntimeHooksActive};
std::atomic<std::uint32_t> g_activeRuntimeHookCalls{0};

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

void RetainFunctionHookRequest(const FunctionHookRequest& request) {
    request.hook->target = request.target;
    request.hook->original = request.original;
    request.hook->replacement = request.replacement;
    request.hook->installed = true;
}

void ClearFunctionHookRequest(const FunctionHookRequest& request) {
    *request.original = nullptr;
    *request.hook = {};
}

bool ResolveSignedRelativeAddress(const std::uint8_t* instruction,
                                  std::size_t instructionSize,
                                  std::int32_t displacement,
                                  const std::uint8_t** destination) {
    if (!instruction || !destination) return false;
    const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(instruction);
    if (instructionSize > std::numeric_limits<std::uintptr_t>::max() - address)
        return false;
    const std::uintptr_t next = address + instructionSize;
    if (displacement < 0) {
        const std::uintptr_t magnitude = static_cast<std::uintptr_t>(
            -static_cast<std::int64_t>(displacement));
        if (magnitude > next) return false;
        *destination = reinterpret_cast<const std::uint8_t*>(next - magnitude);
        return true;
    }
    const std::uintptr_t positive = static_cast<std::uintptr_t>(displacement);
    if (positive > std::numeric_limits<std::uintptr_t>::max() - next)
        return false;
    *destination = reinterpret_cast<const std::uint8_t*>(next + positive);
    return true;
}

} // namespace

ScopedRuntimeHookCall::ScopedRuntimeHookCall() noexcept {
    g_activeRuntimeHookCalls.fetch_add(1, std::memory_order_acq_rel);
}

ScopedRuntimeHookCall::~ScopedRuntimeHookCall() {
    g_activeRuntimeHookCalls.fetch_sub(1, std::memory_order_acq_rel);
}

int GetRuntimeHooksTeardownState() noexcept {
    return g_runtimeHooksTornDown.load(std::memory_order_acquire);
}

void SetRuntimeHooksTeardownState(int state) noexcept {
    g_runtimeHooksTornDown.store(state, std::memory_order_release);
}

bool IsRuntimeHooksActive() noexcept {
    return g_runtimeHooksTornDown.load(std::memory_order_acquire) ==
        kRuntimeHooksActive;
}

std::uint32_t GetActiveRuntimeHookCallCount() noexcept {
    return g_activeRuntimeHookCalls.load(std::memory_order_acquire);
}

bool WaitForRuntimeHookCallsToDrain(DWORD timeoutMilliseconds) {
    const ULONGLONG start = GetTickCount64();
    unsigned stableZeroSamples = 0;
    for (;;) {
        if (g_activeRuntimeHookCalls.load(std::memory_order_acquire) == 0) {
            if (++stableZeroSamples >= 3) return true;
        } else {
            stableZeroSamples = 0;
        }
        if (GetTickCount64() - start >= timeoutMilliseconds) return false;
        Sleep(1);
    }
}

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
        cursor = regionEnd;
    }
    return true;
}

bool IsCommittedExecutableDetourTarget(const void* address) {
    if (!address) return false;
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(address, &info, sizeof(info)) != sizeof(info) ||
        info.State != MEM_COMMIT ||
        (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) {
        return false;
    }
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

bool DecodeFunctionEntryDetour(const std::uint8_t* entry,
                               FunctionEntryDetour* detour) {
    if (detour) *detour = {};
    if (!entry || !detour || !IsReadableImageMemory(entry, 2)) return false;

    const std::uint8_t* destination = nullptr;
    std::size_t overwrittenBytes = 0;
    const char* encoding = nullptr;
    if (entry[0] == 0xe9) {
        std::int32_t displacement = 0;
        if (!IsReadableImageMemory(entry, 5)) return false;
        std::memcpy(&displacement, entry + 1, sizeof(displacement));
        if (!ResolveSignedRelativeAddress(entry, 5, displacement, &destination))
            return false;
        overwrittenBytes = 5;
        encoding = "rel32_jump";
    } else if (entry[0] == 0xeb) {
        if (!IsReadableImageMemory(entry, 2) ||
            !ResolveSignedRelativeAddress(
                entry, 2, static_cast<std::int8_t>(entry[1]), &destination)) {
            return false;
        }
        overwrittenBytes = 2;
        encoding = "rel8_jump";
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
    } else if (entry[0] == 0x48 && entry[1] == 0xb8) {
        if (!IsReadableImageMemory(entry, 12) ||
            entry[10] != 0xff || entry[11] != 0xe0) {
            return false;
        }
        std::memcpy(&destination, entry + 2, sizeof(destination));
        overwrittenBytes = 12;
        encoding = "mov_rax_jump_rax";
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
    if (!destination || destination == entry ||
        !IsCommittedExecutableDetourTarget(destination)) {
        return false;
    }
    detour->overwrittenBytes = overwrittenBytes;
    detour->destination = destination;
    detour->encoding = encoding;
    return true;
}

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

bool IsFunctionHookInstalled(const FunctionHook* hook) {
    std::lock_guard<std::mutex> lock(g_functionHooksMutex);
    return hook && hook->installed;
}

FunctionHookTargetState GetFunctionHookTargetState(const FunctionHook* hook,
                                                   const void* target) {
    std::lock_guard<std::mutex> lock(g_functionHooksMutex);
    if (!hook || !hook->installed) return FunctionHookTargetState::NotInstalled;
    return hook->target == target ? FunctionHookTargetState::Matching
                                  : FunctionHookTargetState::Different;
}

bool InstallFunctionHooks(const std::vector<FunctionHookRequest>& requests) {
    std::lock_guard<std::mutex> lock(g_functionHooksMutex);
    if (requests.empty()) {
        LogFunctionHookFailure("empty_request_list", -1, nullptr,
                               MH_ERROR_NOT_CREATED);
        return false;
    }
    if (g_runtimeHooksTornDown.load(std::memory_order_acquire) !=
        kRuntimeHooksActive) {
        LogFunctionHookFailure("runtime_hooks_torn_down", -1, nullptr,
                               MH_ERROR_DISABLED);
        return false;
    }
    for (std::size_t requestIndex = 0; requestIndex < requests.size();
         ++requestIndex) {
        const FunctionHookRequest& request = requests[requestIndex];
        if (!request.hook || !request.target || !request.replacement ||
            !request.original || request.hook->installed) {
            LogFunctionHookFailure("invalid_request",
                                   static_cast<int>(requestIndex), &request,
                                   MH_ERROR_NOT_CREATED);
            return false;
        }
    }

    const MH_STATUS initializeResult = MH_Initialize();
    if (initializeResult != MH_OK &&
        initializeResult != MH_ERROR_ALREADY_INITIALIZED) {
        LogFunctionHookFailure("initialize", -1, nullptr, initializeResult);
        return false;
    }

    MH_STATUS result = MH_OK;
    std::size_t failedRequestIndex = requests.size();
    for (std::size_t requestIndex = 0; requestIndex < requests.size();
         ++requestIndex) {
        const FunctionHookRequest& request = requests[requestIndex];
        FunctionEntryDetour existingDetour{};
        const bool chainsExistingEntry = DecodeFunctionEntryDetour(
            reinterpret_cast<const std::uint8_t*>(request.target),
            &existingDetour);
        result = MH_CreateHook(request.target, request.replacement,
                               request.original);
        if (result != MH_OK) {
            failedRequestIndex = requestIndex;
            break;
        }
        if (chainsExistingEntry) {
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

    if (result != MH_OK) {
        MH_CREATE_HOOK_DIAGNOSTIC createFailureDiagnostic{};
        MH_GetLastCreateHookDiagnostic(&createFailureDiagnostic);
        std::size_t retainedHookCount = 0;
        for (std::size_t index = 0; index < failedRequestIndex; ++index) {
            const FunctionHookRequest& request = requests[index];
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

    for (std::size_t requestIndex = 0; requestIndex < requests.size();
         ++requestIndex) {
        result = MH_QueueEnableHook(requests[requestIndex].target);
        if (result != MH_OK) {
            failedRequestIndex = requestIndex;
            break;
        }
    }
    if (result == MH_OK) result = MH_ApplyQueued();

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

    for (const FunctionHookRequest& request : requests)
        RetainFunctionHookRequest(request);
    return true;
}

bool RemoveFunctionHooks(const std::vector<FunctionHook*>& hooks) {
    std::lock_guard<std::mutex> lock(g_functionHooksMutex);
    std::vector<FunctionHook*> active;
    active.reserve(hooks.size());
    for (FunctionHook* hook : hooks) {
        if (hook && hook->installed && hook->target && hook->original &&
            hook->replacement) {
            active.push_back(hook);
        }
    }
    if (active.empty()) return true;

    MH_STATUS result = MH_OK;
    for (FunctionHook* hook : active) {
        result = MH_QueueDisableHook(hook->target);
        if (result != MH_OK) break;
    }
    if (result == MH_OK) result = MH_ApplyQueued();
    if (result != MH_OK) {
        LogFunctionHookFailure("disable", -1, nullptr, result);
        return false;
    }
    for (FunctionHook* hook : active) {
        const MH_STATUS removeResult = MH_RemoveHook(hook->target);
        if (removeResult != MH_OK) {
            const FunctionHookRequest request{
                hook, hook->target, hook->replacement, hook->original};
            LogFunctionHookFailure("remove", -1, &request, removeResult);
            return false;
        }
        // 原函数 trampoline 由 MinHook 在 RemoveHook 后回收；调用方的强类型
        // 原函数槽保留到活动 Hook 回调排空，避免卸载交界读取空指针。
        *hook = {};
    }
    return true;
}

} // namespace cmm::hook
