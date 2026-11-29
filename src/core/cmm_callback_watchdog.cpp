#include "cmm_callback_watchdog.h"
#include "cmm_log.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace cmm {

struct CallbackWatchState {
    const std::string* modId = nullptr;
    bool disabled = false;
    ModCallbackDiagnostics stats;
};

namespace {
std::mutex g_watchMutex;
std::atomic<std::uint32_t> g_timeoutMs{kDefaultCallbackTimeoutMs};
std::atomic<std::uint64_t> g_generation{0};
// 停用状态保持到宿主卸载；重新注册或关闭超时选项都不能重启已超时的模组，只有用户在调用返回后显式恢复。
// Quarantine lasts until host unload; registration and disabling timeouts cannot restart a timed-out mod, only an explicit user re-enable after the call returned.
std::unordered_map<std::string, CallbackWatchState> g_states;
CallbackWatchScope* g_active = nullptr;
PTP_TIMER g_timer = nullptr;
// 当前线程最内层的模组回调，SEH 过滤器据此归属异常。
// The innermost mod callback on this thread; SEH filters attribute exceptions through it.
thread_local CallbackWatchScope* t_current = nullptr;

LONGLONG CounterNow() {
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return value.QuadPart;
}

std::uint64_t CounterMicroseconds(LONGLONG ticks) {
    static const LONGLONG frequency = [] {
        LARGE_INTEGER value{};
        QueryPerformanceFrequency(&value);
        return value.QuadPart > 0 ? value.QuadPart : 1;
    }();
    if (ticks <= 0) return 0;
    return static_cast<std::uint64_t>(ticks / frequency * 1000000 + ticks % frequency * 1000000 / frequency);
}

std::uint64_t SystemTimeNow() {
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    return (static_cast<std::uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
}

// 先按指针再按内容匹配，不同翻译单元的同名字面量归为同一类；超出上限时只计入总数。
// Match by pointer, then by content so identical literals from different translation units share a kind; overflow only counts toward totals.
CallbackKindStats* FindKind(ModCallbackDiagnostics& stats, const char* name) {
    if (!name) return nullptr;
    for (std::uint32_t i = 0; i < stats.kind_count; ++i)
        if (stats.kinds[i].name == name) return &stats.kinds[i];
    for (std::uint32_t i = 0; i < stats.kind_count; ++i)
        if (std::strcmp(stats.kinds[i].name, name) == 0) return &stats.kinds[i];
    if (stats.kind_count >= stats.kinds.size()) return nullptr;
    auto& kind = stats.kinds[stats.kind_count++];
    kind.name = name;
    return &kind;
}

struct TimeoutReport {
    const std::string* modId = nullptr;
    const char* name = nullptr;
    std::uintptr_t address = 0;
    DWORD threadId = 0;
    ULONGLONG elapsed = 0;
    std::uint32_t limit = 0;
};

void ReportTimeout(const TimeoutReport& report) {
    if (!report.modId) return;
    LogError("Mod callback timeout: mod=%s callback=%s address=%p thread=%lu elapsed=%llu ms limit=%u ms; "
             "future callbacks disabled until re-enabled on the Diagnostics page (after this call returns) or until restart; "
             "active callback is not interrupted and may still block its thread",
             report.modId->c_str(), report.name, reinterpret_cast<void*>(report.address),
             report.threadId, report.elapsed, report.limit);
}
}

struct CallbackWatchAccess {
    // 记录只在短临界区内访问；模组执行、日志和注册表锁均在临界区之外。
    // Access records only in short critical sections; mod execution, logging and registry locks stay outside them.
    static TimeoutReport Expire(CallbackWatchScope& scope, ULONGLONG now) {
        if (scope.m_state->disabled || now - scope.m_started < scope.m_limit) return {};
        scope.m_state->disabled = true;
        auto& stats = scope.m_state->stats;
        ++stats.timeouts;
        if (auto* kind = FindKind(stats, scope.m_name)) ++kind->timeouts;
        stats.last_error = {scope.m_name, true, 0, now - scope.m_started, SystemTimeNow()};
        g_generation.fetch_add(1, std::memory_order_relaxed);
        return {scope.m_state->modId, scope.m_name, scope.m_address,
                scope.m_threadId, now - scope.m_started, scope.m_limit};
    }

    static std::uint64_t RunningMs(const CallbackWatchState& state, ULONGLONG now) {
        std::uint64_t longest = 0;
        for (auto* scope = g_active; scope; scope = scope->m_next)
            if (scope->m_state == &state) longest = std::max<std::uint64_t>(longest, now - scope->m_started);
        return longest;
    }

    // 在 Finish 的临界区内提交一次调用的耗时与异常计数。
    // Commit one call's duration and exception count inside Finish's critical section.
    static void Record(CallbackWatchScope& scope, std::uint64_t micros) {
        auto& stats = scope.m_state->stats;
        auto* kind = FindKind(stats, scope.m_name);
        ++stats.calls;
        stats.total_us += micros;
        if (!stats.slowest_name || micros > stats.slowest_us) {
            stats.slowest_us = micros;
            stats.slowest_name = scope.m_name;
        }
        if (kind) {
            ++kind->calls;
            kind->total_us += micros;
            kind->slowest_us = std::max(kind->slowest_us, micros);
        }
        if (scope.m_exceptions) {
            stats.exceptions += scope.m_exceptions;
            if (kind) kind->exceptions += scope.m_exceptions;
            stats.last_error = {scope.m_name, false, scope.m_exceptionCode, 0, SystemTimeNow()};
            g_generation.fetch_add(1, std::memory_order_relaxed);
        }
        if (stats.running) --stats.running;
        // 停用模组的阻塞调用返回后，诊断页需要显示恢复按钮。
        // When a disabled mod's blocked call returns, the diagnostics page needs to offer re-enabling.
        if (scope.m_state->disabled) g_generation.fetch_add(1, std::memory_order_relaxed);
    }

    static void CALLBACK Poll(PTP_CALLBACK_INSTANCE, void*, PTP_TIMER) {
        for (;;) {
            TimeoutReport report;
            {
                std::lock_guard lock(g_watchMutex);
                const auto now = GetTickCount64();
                for (auto* scope = g_active; scope; scope = scope->m_next) {
                    report = Expire(*scope, now);
                    if (report.modId) break;
                }
            }
            if (!report.modId) return;
            ReportTimeout(report);
        }
    }
};

bool StartCallbackWatchdog() {
    std::lock_guard lock(g_watchMutex);
    if (g_timer) return true;
    g_timer = CreateThreadpoolTimer(&CallbackWatchAccess::Poll, nullptr, nullptr);
    if (!g_timer) return false;
    // 每 50 毫秒检查一次，包括始终不返回的调用；正常返回时还会立即检查耗时。
    // Check every 50 milliseconds, including calls that never return; normal returns also check elapsed time immediately.
    LARGE_INTEGER relative{};
    relative.QuadPart = -500000;
    FILETIME due{relative.LowPart, static_cast<DWORD>(relative.HighPart)};
    SetThreadpoolTimer(g_timer, &due, 50, 0);
    return true;
}

void StopCallbackWatchdog() {
    PTP_TIMER timer;
    {
        std::lock_guard lock(g_watchMutex);
        timer = std::exchange(g_timer, nullptr);
    }
    if (!timer) return;
    SetThreadpoolTimer(timer, nullptr, 0, 0);
    WaitForThreadpoolTimerCallbacks(timer, TRUE);
    CloseThreadpoolTimer(timer);
}

void SetCallbackTimeoutMs(std::uint32_t timeoutMs) {
    if (timeoutMs && (timeoutMs < kMinCallbackTimeoutMs || timeoutMs > kMaxCallbackTimeoutMs)) {
        timeoutMs = kDefaultCallbackTimeoutMs;
    }
    g_timeoutMs.store(timeoutMs, std::memory_order_relaxed);
}

std::uint32_t GetCallbackTimeoutMs() {
    return g_timeoutMs.load(std::memory_order_relaxed);
}

bool AreModCallbacksDisabled(const std::string& modId) {
    std::lock_guard lock(g_watchMutex);
    const auto found = g_states.find(modId);
    return found != g_states.end() && found->second.disabled;
}

bool GetModCallbackDiagnostics(const std::string& modId, ModCallbackDiagnostics& out) {
    out = {};
    std::lock_guard lock(g_watchMutex);
    const auto found = g_states.find(modId);
    if (found == g_states.end()) return false;
    out = found->second.stats;
    out.disabled = found->second.disabled;
    out.running_ms = CallbackWatchAccess::RunningMs(found->second, GetTickCount64());
    return true;
}

CallbackReEnableResult ReEnableModCallbacks(const std::string& modId) {
    {
        std::lock_guard lock(g_watchMutex);
        const auto found = g_states.find(modId);
        if (found == g_states.end() || !found->second.disabled) return CallbackReEnableResult::NotDisabled;
        if (found->second.stats.running) return CallbackReEnableResult::StillRunning;
        found->second.disabled = false;
        g_generation.fetch_add(1, std::memory_order_relaxed);
    }
    LogWarn("Mod callbacks re-enabled by the user: mod=%s", modId.c_str());
    return CallbackReEnableResult::Enabled;
}

std::uint64_t GetCallbackDiagnosticsGeneration() {
    return g_generation.load(std::memory_order_relaxed);
}

int NoteModCallbackException(unsigned long code) noexcept {
    // 过滤器只写当前线程自己的记录，不加锁也不分配内存。
    // The filter writes only this thread's own record, without locking or allocating.
    if (auto* scope = t_current) {
        ++scope->m_exceptions;
        scope->m_exceptionCode = static_cast<std::uint32_t>(code);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

CallbackWatchScope::CallbackWatchScope(const std::string& modId, const char* callbackName, std::uintptr_t address)
    : m_name(callbackName), m_address(address), m_threadId(GetCurrentThreadId()), m_limit(GetCallbackTimeoutMs()) {
    std::lock_guard lock(g_watchMutex);
    auto [entry, inserted] = g_states.try_emplace(modId);
    m_state = &entry->second;
    if (inserted) m_state->modId = &entry->first;
    m_allowed = !m_state->disabled;
    if (!m_allowed) return;
    // 计数与线程记录始终启用；超时监视仍只在配置了上限时链接。
    // Counting and the thread record are always on; timeout monitoring still links only when a limit is configured.
    m_entered = true;
    ++m_state->stats.running;
    m_outer = t_current;
    t_current = this;
    m_counterStart = CounterNow();
    if (!m_limit) return;
    m_started = GetTickCount64();
    m_next = g_active;
    if (m_next) m_next->m_previous = this;
    g_active = this;
    m_linked = true;
}

CallbackWatchScope::~CallbackWatchScope() {
    if (m_entered) Finish();
}

bool CallbackWatchScope::Finish() {
    TimeoutReport report;
    const auto micros = m_entered ? CounterMicroseconds(CounterNow() - m_counterStart) : 0;
    {
        std::lock_guard lock(g_watchMutex);
        if (!m_entered) return m_allowed = m_allowed && !m_state->disabled;
        m_entered = false;
        if (t_current == this) t_current = m_outer;
        if (m_linked) {
            report = CallbackWatchAccess::Expire(*this, GetTickCount64());
            if (m_previous) m_previous->m_next = m_next;
            else g_active = m_next;
            if (m_next) m_next->m_previous = m_previous;
            m_linked = false;
        }
        m_allowed = !m_state->disabled;
        CallbackWatchAccess::Record(*this, micros);
    }
    ReportTimeout(report);
    return m_allowed;
}

}
