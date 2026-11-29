#pragma once

#include <windows.h>
#include <array>
#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>

namespace cmm {

inline constexpr std::uint32_t kDefaultCallbackTimeoutMs = 2000;
inline constexpr std::uint32_t kMinCallbackTimeoutMs = 100;
inline constexpr std::uint32_t kMaxCallbackTimeoutMs = 60000;

// 启停只由宿主生命周期线程调用；停止监视器不等待模组回调返回。
// Only the host lifecycle thread starts and stops monitoring; stopping never waits for mod callbacks.
bool StartCallbackWatchdog();
void StopCallbackWatchdog();
void SetCallbackTimeoutMs(std::uint32_t timeoutMs);
std::uint32_t GetCallbackTimeoutMs();
bool AreModCallbacksDisabled(const std::string& modId);

// 诊断计数只在已有的短临界区内更新，不为每次调用分配内存；名称均为宿主静态字符串。
// Diagnostic counters update inside the existing short critical sections without per-call allocation; names are host static strings.
inline constexpr std::size_t kMaxCallbackKinds = 40;

struct CallbackKindStats {
    const char* name = nullptr;
    std::uint64_t calls = 0;
    std::uint32_t timeouts = 0;
    std::uint32_t exceptions = 0;
    std::uint64_t slowest_us = 0;
    std::uint64_t total_us = 0;
};

struct CallbackErrorRecord {
    // 空名称表示尚无错误；超时记录耗时，异常记录 SEH 代码。
    // A null name means no error yet; timeouts record elapsed time, exceptions record the SEH code.
    const char* callback = nullptr;
    bool timeout = false;
    std::uint32_t exception_code = 0;
    std::uint64_t elapsed_ms = 0;
    // UTC FILETIME
    std::uint64_t system_time = 0;
};

struct ModCallbackDiagnostics {
    bool disabled = false;
    // 仍在模组代码中执行的调用数及其中最长的已运行时间。
    // Calls still executing inside mod code and the longest elapsed time among them.
    std::uint32_t running = 0;
    std::uint64_t running_ms = 0;
    std::uint64_t calls = 0;
    std::uint32_t timeouts = 0;
    std::uint32_t exceptions = 0;
    std::uint64_t slowest_us = 0;
    std::uint64_t total_us = 0;
    const char* slowest_name = nullptr;
    CallbackErrorRecord last_error;
    std::uint32_t kind_count = 0;
    std::array<CallbackKindStats, kMaxCallbackKinds> kinds{};
};

// 未调用过的模组返回 false 且输出为空记录。
// Mods that were never called return false with an empty record.
bool GetModCallbackDiagnostics(const std::string& modId, ModCallbackDiagnostics& out);

enum class CallbackReEnableResult { Enabled, NotDisabled, StillRunning };
// 只有超时的调用确实返回后才允许恢复；仍在执行时拒绝，避免同一模组被并发重入。
// Re-enable only after the timed-out call has actually returned; refuse while it still runs to avoid re-entering the mod concurrently.
CallbackReEnableResult ReEnableModCallbacks(const std::string& modId);

// 超时、异常、恢复或停用模组的调用返回时递增，供诊断页判断是否需要刷新。
// Incremented on timeouts, exceptions, re-enables and returns of disabled mods' calls so the diagnostics page knows when to refresh.
std::uint64_t GetCallbackDiagnosticsGeneration();

// 供回调边界的 SEH 过滤表达式使用：记录到当前线程的监视记录并返回 EXCEPTION_EXECUTE_HANDLER。
// For SEH filter expressions at callback boundaries: record on the current thread's watch scope and return EXCEPTION_EXECUTE_HANDLER.
int NoteModCallbackException(unsigned long code) noexcept;

struct CallbackWatchState;
struct CallbackWatchAccess;

// 只观测原线程上的调用；超时后禁止后续调用，不终止线程或移动借用的渲染资源。
// Observe calls on their original thread; timeouts block future calls without terminating threads or moving borrowed render resources.
class CallbackWatchScope {
public:
    // 回调名称必须是宿主的静态字符串，监视线程不会读取模组拥有的内存。
    // Callback names must be host static strings so monitoring never reads mod-owned memory.
    CallbackWatchScope(const std::string& modId, const char* callbackName, std::uintptr_t address);
    ~CallbackWatchScope();
    CallbackWatchScope(const CallbackWatchScope&) = delete;
    CallbackWatchScope& operator=(const CallbackWatchScope&) = delete;
    explicit operator bool() const { return m_allowed; }
    bool Finish();

private:
    friend struct CallbackWatchAccess;
    friend int NoteModCallbackException(unsigned long code) noexcept;
    CallbackWatchState* m_state = nullptr;
    CallbackWatchScope* m_previous = nullptr;
    CallbackWatchScope* m_next = nullptr;
    CallbackWatchScope* m_outer = nullptr;
    const char* m_name = nullptr;
    std::uintptr_t m_address = 0;
    ULONGLONG m_started = 0;
    LONGLONG m_counterStart = 0;
    DWORD m_threadId = 0;
    std::uint32_t m_limit = 0;
    std::uint32_t m_exceptions = 0;
    std::uint32_t m_exceptionCode = 0;
    bool m_allowed = false;
    bool m_linked = false;
    bool m_entered = false;
};

// SEH 仍由独立叶函数处理，RAII 在其外层保证异常路径也撤销监视记录。
// A separate leaf function handles SEH; outer RAII removes watch records on exception paths too.
template<class Invoke, class Callback, class... Args>
auto InvokeModCallback(const std::string& modId, const char* name,
                       Invoke invoke, Callback callback, Args&&... args) {
    using Result = std::invoke_result_t<Invoke, Callback, Args...>;
    using Return = std::conditional_t<std::is_void_v<Result>, bool, Result>;
    if (!callback) return Return{};
    CallbackWatchScope scope(modId, name, reinterpret_cast<std::uintptr_t>(callback));
    if (!scope) return Return{};
    if constexpr (std::is_void_v<Result>) {
        invoke(callback, std::forward<Args>(args)...);
        return scope.Finish();
    } else {
        const auto result = invoke(callback, std::forward<Args>(args)...);
        return scope.Finish() ? result : Return{};
    }
}

}
