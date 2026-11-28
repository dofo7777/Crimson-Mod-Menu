#include "cmm_callback_watchdog.h"
#include "cmm_log.h"

#include <atomic>
#include <mutex>
#include <unordered_map>

namespace cmm {

struct CallbackWatchState {
    const std::string* modId = nullptr;
    bool disabled = false;
};

namespace {
std::mutex g_watchMutex;
std::atomic<std::uint32_t> g_timeoutMs{kDefaultCallbackTimeoutMs};
// 停用状态保持到宿主卸载，重新注册或关闭超时选项都不能重启已超时的模组。
// Quarantine lasts until host unload; registration and disabling timeouts cannot restart a timed-out mod.
std::unordered_map<std::string, CallbackWatchState> g_states;
CallbackWatchScope* g_active = nullptr;
PTP_TIMER g_timer = nullptr;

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
             "future callbacks disabled until restart; active callback is not interrupted and may still block its thread",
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
        return {scope.m_state->modId, scope.m_name, scope.m_address,
                scope.m_threadId, now - scope.m_started, scope.m_limit};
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

CallbackWatchScope::CallbackWatchScope(const std::string& modId, const char* callbackName, std::uintptr_t address)
    : m_name(callbackName), m_address(address), m_threadId(GetCurrentThreadId()), m_limit(GetCallbackTimeoutMs()) {
    std::lock_guard lock(g_watchMutex);
    auto [entry, inserted] = g_states.try_emplace(modId);
    m_state = &entry->second;
    if (inserted) m_state->modId = &entry->first;
    m_allowed = !m_state->disabled;
    if (!m_allowed || !m_limit) return;
    m_started = GetTickCount64();
    m_next = g_active;
    if (m_next) m_next->m_previous = this;
    g_active = this;
    m_linked = true;
}

CallbackWatchScope::~CallbackWatchScope() {
    if (m_linked) Finish();
}

bool CallbackWatchScope::Finish() {
    TimeoutReport report;
    {
        std::lock_guard lock(g_watchMutex);
        if (!m_linked) return m_allowed = m_allowed && !m_state->disabled;
        report = CallbackWatchAccess::Expire(*this, GetTickCount64());
        m_allowed = !m_state->disabled;
        if (m_previous) m_previous->m_next = m_next;
        else g_active = m_next;
        if (m_next) m_next->m_previous = m_previous;
        m_linked = false;
    }
    ReportTimeout(report);
    return m_allowed;
}

}
