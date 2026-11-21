#include "cmm_log.h"

#include <windows.h>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>

namespace cmm {
namespace {

std::mutex g_log_mutex;
FILE* g_log_file = nullptr;
bool g_filter_installed = false;
LPTOP_LEVEL_EXCEPTION_FILTER g_prev_filter = nullptr;
PVOID g_veh_handle = nullptr;

void FormatModuleAddr(std::uintptr_t addr, char* out, std::size_t out_sz) {
    HMODULE mod = nullptr;
    wchar_t mod_path[MAX_PATH]{};
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(addr), &mod) &&
        mod && GetModuleFileNameW(mod, mod_path, MAX_PATH) > 0) {
        std::filesystem::path p(mod_path);
        const std::string name = p.filename().string();
        const auto rva = addr - reinterpret_cast<std::uintptr_t>(mod);
        std::snprintf(out, out_sz, "%s+0x%llX (0x%llX)", name.c_str(),
                      static_cast<unsigned long long>(rva), static_cast<unsigned long long>(addr));
    } else {
        std::snprintf(out, out_sz, "0x%llX", static_cast<unsigned long long>(addr));
    }
}

void WriteCrashReport(const char* kind, const EXCEPTION_POINTERS* ep) {
    if (!ep || !ep->ExceptionRecord || !ep->ContextRecord) return;
    const auto* er = ep->ExceptionRecord;
    const auto* ctx = ep->ContextRecord;

    char report[4096]{};
    int off = 0;
    auto append = [&](const char* fmt, ...) {
        if (off >= static_cast<int>(sizeof(report)) - 1) return;
        va_list ap;
        va_start(ap, fmt);
        int n = std::vsnprintf(report + off, sizeof(report) - static_cast<std::size_t>(off), fmt, ap);
        va_end(ap);
        if (n > 0) off += (std::min)(n, static_cast<int>(sizeof(report)) - 1 - off);
    };

    char addr_buf[256]{};
    FormatModuleAddr(reinterpret_cast<std::uintptr_t>(er->ExceptionAddress), addr_buf, sizeof(addr_buf));

    SYSTEMTIME st{};
    GetSystemTime(&st);
    append("[%04u-%02u-%02uT%02u:%02u:%02u.%03uZ] [Crash] [%s] code=0x%08X addr=%s\n",
           st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
           kind, er->ExceptionCode, addr_buf);

    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2) {
        append("  AV type=%llu target=0x%llX\n",
               static_cast<unsigned long long>(er->ExceptionInformation[0]),
               static_cast<unsigned long long>(er->ExceptionInformation[1]));
    }

    append("  RIP=0x%llX RSP=0x%llX RBP=0x%llX\n",
           static_cast<unsigned long long>(ctx->Rip),
           static_cast<unsigned long long>(ctx->Rsp),
           static_cast<unsigned long long>(ctx->Rbp));
    append("  RAX=0x%llX RCX=0x%llX RDX=0x%llX RBX=0x%llX\n",
           static_cast<unsigned long long>(ctx->Rax),
           static_cast<unsigned long long>(ctx->Rcx),
           static_cast<unsigned long long>(ctx->Rdx),
           static_cast<unsigned long long>(ctx->Rbx));

    std::lock_guard<std::mutex> lock(g_log_mutex);
    FILE* f = fopen("CrimsonModMenu-crash.log", "a");
    if (f) {
        std::fputs(report, f);
        std::fclose(f);
    }
    if (g_log_file) {
        std::fputs(report, g_log_file);
        std::fflush(g_log_file);
    }
}

LONG WINAPI VectoredCrashHandler(EXCEPTION_POINTERS* ep) {
    if (!ep || !ep->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;
    const DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION ||
        code == EXCEPTION_PRIV_INSTRUCTION || code == EXCEPTION_STACK_OVERFLOW) {
        HMODULE fault_mod = nullptr;
        wchar_t mod_path[MAX_PATH]{};
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(ep->ExceptionRecord->ExceptionAddress), &fault_mod) &&
            fault_mod && GetModuleFileNameW(fault_mod, mod_path, MAX_PATH) > 0) {
            if (std::filesystem::path(mod_path).filename() == L"cdmodkit.asi") {
                return EXCEPTION_CONTINUE_SEARCH;
            }
        }
        static volatile LONG s_count = 0;
        if (InterlockedIncrement(&s_count) <= 10) {
            WriteCrashReport("VEH", ep);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

LONG WINAPI UnhandledCrashFilter(EXCEPTION_POINTERS* ep) {
    WriteCrashReport("UNHANDLED", ep);
    return g_prev_filter ? g_prev_filter(ep) : EXCEPTION_CONTINUE_SEARCH;
}

void EmitLogV(const char* category, const char* fmt, va_list args) {
    if (!fmt) return;

    SYSTEMTIME st{};
    GetSystemTime(&st);

    char time_buf[64];
    std::snprintf(time_buf, sizeof(time_buf), "[%04u-%02u-%02uT%02u:%02u:%02u.%03uZ]",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);

    char msg_buf[2048];
    std::vsnprintf(msg_buf, sizeof(msg_buf), fmt, args);

    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log_file) {
        std::fprintf(g_log_file, "%s [%s] %s\n", time_buf, category, msg_buf);
        std::fflush(g_log_file);
    }
    std::fprintf(stdout, "%s [%s] %s\n", time_buf, category, msg_buf);
    std::fflush(stdout);
}

} // namespace

std::uintptr_t ExecutableReturnCandidate(std::uintptr_t stack_pointer) noexcept {
    std::uintptr_t candidate = 0;
    SIZE_T bytes = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(stack_pointer),
                           &candidate, sizeof(candidate), &bytes) || bytes != sizeof(candidate)) return 0;

    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(reinterpret_cast<const void*>(candidate), &info, sizeof(info)) ||
        info.State != MEM_COMMIT || info.Type != MEM_IMAGE || (info.Protect & PAGE_GUARD)) return 0;
    switch (info.Protect & 0xff) {
    case PAGE_EXECUTE:
    case PAGE_EXECUTE_READ:
    case PAGE_EXECUTE_READWRITE:
    case PAGE_EXECUTE_WRITECOPY:
        return candidate;
    default:
        return 0;
    }
}

void InitLog(void* module) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log_file) return;

    wchar_t mod_dir[MAX_PATH]{};
    if (module && GetModuleFileNameW(static_cast<HMODULE>(module), mod_dir, MAX_PATH) > 0) {
        std::filesystem::path p(mod_dir);
        p = p.parent_path() / "CrimsonModMenu.log";
        g_log_file = _wfopen(p.c_str(), L"w");
    } else {
        g_log_file = fopen("CrimsonModMenu.log", "w");
    }
}

void ShutdownLog() {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log_file) {
        std::fclose(g_log_file);
        g_log_file = nullptr;
    }
}

void SampleLog() {
}

void InstallCrashHandler() {
    if (!g_veh_handle) {
        g_veh_handle = AddVectoredExceptionHandler(0, VectoredCrashHandler);
    }
    if (!g_filter_installed) {
        g_filter_installed = true;
        g_prev_filter = SetUnhandledExceptionFilter(UnhandledCrashFilter);
    }
}

void UninstallCrashHandler() {
    if (g_veh_handle) {
        RemoveVectoredExceptionHandler(g_veh_handle);
        g_veh_handle = nullptr;
    }
    if (g_filter_installed) {
        g_filter_installed = false;
        SetUnhandledExceptionFilter(g_prev_filter);
        g_prev_filter = nullptr;
    }
}

void LogInfo(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    EmitLogV("INFO", fmt, args);
    va_end(args);
}

void LogWarn(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    EmitLogV("WARN", fmt, args);
    va_end(args);
}

void LogError(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    EmitLogV("ERROR", fmt, args);
    va_end(args);
}

} // namespace cmm
