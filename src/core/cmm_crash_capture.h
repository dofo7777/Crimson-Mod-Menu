#pragma once

// 仅观察致命类首次机会异常，不吞掉异常也不替换游戏自身崩溃处理程序。
// 预打开、有界、无堆分配的崩溃捕获日志（移植自 CrimsonRaster crash_capture.hpp）。
// Observe fatal-looking first-chance exceptions without swallowing them or
// replacing the game's crash handler. Pre-opened, bounded, allocation-free log
// (ported from CrimsonRaster crash_capture.hpp).

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include "cmm_thread_dump.h"

namespace cmm::crash_capture {

inline HANDLE output = INVALID_HANDLE_VALUE;
inline PVOID handler = nullptr;
inline volatile LONG writing = 0;
inline volatile LONG exceptions = 0;

// 向预打开的崩溃句柄写入一行格式化文本，不使用堆分配。
// Write one formatted line to the pre-opened crash handle without heap allocation.
inline void line(const char* format, ...) {
    if (output == INVALID_HANDLE_VALUE) return;
    char text[2048];
    va_list args;
    va_start(args, format);
    int count = _vsnprintf_s(text, sizeof(text), _TRUNCATE, format, args);
    va_end(args);
    if (count < 0) count = static_cast<int>(std::strlen(text));
    DWORD written = 0;
    WriteFile(output, text, static_cast<DWORD>(count), &written, nullptr);
}

// 解析地址所属模块与模块内偏移并写入日志。
// Resolve the owning module and in-module offset for an address and log it.
inline void location(const char* label, ULONG64 address) {
    HMODULE owner_module = nullptr;
    char name[1024]{};
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(address), &owner_module)) {
        // 预留一个字节给终止符并检查截断，避免路径被截断且无终止符时后续 %s 越界读取。
        // Reserve one byte for the terminator and check for truncation so a truncated, unterminated path cannot make the later %s read out of bounds.
        const DWORD nameLength = GetModuleFileNameA(owner_module, name, static_cast<DWORD>(sizeof(name)) - 1);
        if (nameLength == 0 || nameLength >= sizeof(name) - 1) {
            name[0] = '\0';
        } else {
            name[nameLength] = '\0';
        }
    }
    line("%s address=0x%llx module=%s offset=0x%llx\r\n", label, address, name,
         owner_module ? address - reinterpret_cast<ULONG64>(owner_module) : 0);
}

// 使用 SEH 保护的栈帧回溯（支持 x64 展开表与无展开表叶子帧）。
// SEH-guarded stack frame unwind supporting both x64 unwind tables and leaf frames.
inline bool unwind(CONTEXT& context) {
    __try {
        DWORD64 image = 0;
        const auto entry = RtlLookupFunctionEntry(context.Rip, &image, nullptr);
        if (entry) {
            void* data = nullptr;
            DWORD64 frame = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, context.Rip, entry, &context, &data, &frame, nullptr);
        } else {
            ULONG64 next = 0;
            SIZE_T read = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(context.Rsp), &next, sizeof(next), &read) ||
                read != sizeof(next)) {
                return false;
            }
            context.Rip = next;
            context.Rsp += sizeof(next);
        }
        return context.Rip != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// VEH 回调：记录严重异常的寄存器、最多 96 帧回溯与 48 个原始栈槽。
// VEH callback: record registers, up to 96 unwound frames, and 48 raw stack slots for severe exceptions.
inline LONG CALLBACK observe(EXCEPTION_POINTERS* pointers) {
    if (!pointers || !pointers->ExceptionRecord || !pointers->ContextRecord) return EXCEPTION_CONTINUE_SEARCH;
    const auto code = pointers->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_STACK_OVERFLOW &&
        code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_IN_PAGE_ERROR && code != 0xc0000409) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (InterlockedCompareExchange(&writing, 1, 0)) return EXCEPTION_CONTINUE_SEARCH;
    // 最外层故障边界：观察器内部发生二次异常时也必须释放 writing 标志并继续传递原始异常，避免 writing 永久保持为 1 后续异常被静默跳过。
    // Outermost fault boundary: a secondary exception inside the observer must still release the writing flag and keep passing the original exception along, so writing never stays 1 and silently skips later exceptions.
    __try {
    const auto count = InterlockedIncrement(&exceptions);
    if (count == 1) thread_dump::OnException(pointers, false);
    if (count <= 8) {
        SYSTEMTIME time{};
        GetLocalTime(&time);
        line("\r\nEXCEPTION first-chance-observation=%ld time=%02u:%02u:%02u.%03u pid=%lu tid=%lu code=0x%08lx flags=0x%lx\r\n",
             count, time.wHour, time.wMinute, time.wSecond, time.wMilliseconds,
             GetCurrentProcessId(), GetCurrentThreadId(), code, pointers->ExceptionRecord->ExceptionFlags);
        location("exception", reinterpret_cast<ULONG64>(pointers->ExceptionRecord->ExceptionAddress));
        // 参数个数限制在 EXCEPTION_MAXIMUM_PARAMETERS 以内，避免畸形记录让崩溃处理器自身越界读取。
        // Clamp the parameter count to EXCEPTION_MAXIMUM_PARAMETERS so a malformed record cannot make the crash handler read out of bounds itself.
        DWORD parameterCount = pointers->ExceptionRecord->NumberParameters;
        if (parameterCount > EXCEPTION_MAXIMUM_PARAMETERS) parameterCount = EXCEPTION_MAXIMUM_PARAMETERS;
        for (DWORD i = 0; i < parameterCount; ++i) {
            line("parameter[%lu]=0x%llx\r\n", i, pointers->ExceptionRecord->ExceptionInformation[i]);
        }
        const auto& c = *pointers->ContextRecord;
        line("RIP=%llx RSP=%llx RBP=%llx RAX=%llx RBX=%llx RCX=%llx RDX=%llx RSI=%llx RDI=%llx R8=%llx R9=%llx R10=%llx R11=%llx R12=%llx R13=%llx R14=%llx R15=%llx\r\n",
             c.Rip, c.Rsp, c.Rbp, c.Rax, c.Rbx, c.Rcx, c.Rdx, c.Rsi, c.Rdi, c.R8, c.R9, c.R10, c.R11, c.R12, c.R13, c.R14, c.R15);
        CONTEXT frame = c;
        for (unsigned i = 0; i < 96 && frame.Rip; ++i) {
            char label[40];
            sprintf_s(label, "frame[%u] rsp=%llx", i, frame.Rsp);
            location(label, frame.Rip);
            const auto rip = frame.Rip;
            const auto rsp = frame.Rsp;
            if (!unwind(frame) || (frame.Rip == rip && frame.Rsp == rsp)) break;
        }
        ULONG64 words[48]{};
        SIZE_T bytes = 0;
        ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(c.Rsp), words, sizeof(words), &bytes);
        for (SIZE_T i = 0; i < bytes / sizeof(ULONG64); ++i) {
            char label[32];
            sprintf_s(label, "stack+0x%llx", i * 8);
            location(label, words[i]);
        }
        FlushFileBuffers(output);
    }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // 二次异常只可能发生在观察器内部：吞掉它，原始异常仍按 EXCEPTION_CONTINUE_SEARCH 继续传递。
        // A secondary exception can only occur inside the observer itself: swallow it; the original exception still propagates via EXCEPTION_CONTINUE_SEARCH.
    }
    InterlockedExchange(&writing, 0);
    return EXCEPTION_CONTINUE_SEARCH;
}

// 预打开日志文件、保留 64 KiB 栈溢出保护区并注册高优先级 VEH（幂等）。
// Pre-open the crash log file, reserve 64 KiB stack guarantee, and register the first-position VEH (idempotent).
inline void install(const wchar_t* base_path = nullptr) {
    if (handler) return;
    wchar_t path[2048]{};
    if (base_path && base_path[0]) {
        swprintf_s(path, L"%s-crash-%lu.log", base_path, GetCurrentProcessId());
    } else {
        const auto n = GetModuleFileNameW(nullptr, path, 2048);
        if (!n || n >= 2048) return;
        auto* slash = wcsrchr(path, L'\\');
        if (!slash) return;
        const auto used = static_cast<size_t>(slash + 1 - path);
        swprintf_s(path + used, 2048 - used, L"CrimsonModMenu-crash-%lu.log", GetCurrentProcessId());
    }
    output = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (output == INVALID_HANDLE_VALUE) return;
    ULONG reserve = 64 * 1024;
    SetThreadStackGuarantee(&reserve);
    handler = AddVectoredExceptionHandler(1, observe);
    line("capture installed build=%s %s pid=%lu; exceptions are observed, never handled\r\n",
         __DATE__, __TIME__, GetCurrentProcessId());
}

// 卸载 VEH 并关闭预打开的崩溃日志文件句柄（幂等）。
// Remove the VEH and close the pre-opened crash log handle (idempotent).
inline void uninstall() {
    if (handler) {
        RemoveVectoredExceptionHandler(handler);
        handler = nullptr;
    }
    if (output != INVALID_HANDLE_VALUE) {
        CloseHandle(output);
        output = INVALID_HANDLE_VALUE;
    }
}

} // namespace cmm::crash_capture
