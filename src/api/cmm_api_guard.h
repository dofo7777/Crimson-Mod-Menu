// C ABI 异常屏障：导出入口不得让 C++ 异常传到可能使用其他编译器/CRT 的客户端。
// C ABI exception barrier: exported entry points must not let C++ exceptions reach clients that may use another compiler/CRT.
#pragma once
#include "core/cmm_log.h"
#include <atomic>
#include <exception>
#include <utility>

namespace cmm::api {

// 在 catch 块内调用：记录异常（只记前几次，避免刷屏），自身绝不抛出。
// Call inside a catch block: log the exception (only the first few, to avoid spam); never throws itself.
inline void ReportEntryException(const char* entry) noexcept {
    static std::atomic<unsigned> reported{0};
    if (reported.fetch_add(1, std::memory_order_relaxed) >= 16) return;
    try {
        try { throw; }
        catch (const std::exception& e) { LogError("API %s failed: exception '%s'", entry, e.what()); }
        catch (...) { LogError("API %s failed: unknown exception", entry); }
    } catch (...) {}
}

// 执行入口实现；抛出异常时返回文档约定的失败值。
// Run an entry point body; return the documented failure value if it throws.
template <class Result, class Body>
Result Guarded(const char* entry, Result failure, Body&& body) noexcept {
    try { return static_cast<Result>(std::forward<Body>(body)()); }
    catch (...) { ReportEntryException(entry); return failure; }
}

// 无返回值入口的同等屏障。
// The same barrier for entry points without a return value.
template <class Body>
void GuardedVoid(const char* entry, Body&& body) noexcept {
    try { std::forward<Body>(body)(); }
    catch (...) { ReportEntryException(entry); }
}

}
