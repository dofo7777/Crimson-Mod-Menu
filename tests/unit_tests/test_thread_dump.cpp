#include "core/cmm_thread_dump.h"

#include <dbghelp.h>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>
#include <atomic>
#include "core/cmm_diagnostics.h"
#include "core/cmm_log.h"
#include <vector>

#define DUMP_CHECK(x) do { if (!(x)) { std::fprintf(stderr, "Thread dump check failed at %d: %s\n", __LINE__, #x); return 1; } } while (false)

namespace {
bool VerifyDump(const std::filesystem::path& path, DWORD peerId, const CONTEXT* fault) {
    std::ifstream file(path, std::ios::binary);
    std::vector<char> bytes{std::istreambuf_iterator<char>(file), {}};
    if (bytes.size() < sizeof(MINIDUMP_HEADER)) return false;
    MINIDUMP_DIRECTORY* directory = nullptr;
    void* data = nullptr;
    ULONG size = 0;
    if (!MiniDumpReadDumpStream(bytes.data(), ThreadListStream, &directory, &data, &size)) return false;
    const auto* list = static_cast<MINIDUMP_THREAD_LIST*>(data);
    bool peer = false, caller = false;
    for (ULONG i = 0; i < list->NumberOfThreads; ++i) {
        const auto& thread = list->Threads[i];
        const auto& stack = thread.Stack.Memory;
        if (!stack.DataSize || static_cast<size_t>(stack.Rva) + stack.DataSize > bytes.size() ||
            thread.ThreadContext.DataSize < sizeof(CONTEXT)) continue;
        if (thread.ThreadId == peerId) peer = true;
        if (thread.ThreadId == GetCurrentThreadId()) caller = true;
    }
    if (!peer || !caller) return false;
    const bool hasFault = MiniDumpReadDumpStream(bytes.data(), ExceptionStream, &directory, &data, &size) != FALSE;
    if (!fault) return !hasFault;
    if (!hasFault) return false;
    const auto* exception = static_cast<MINIDUMP_EXCEPTION_STREAM*>(data);
    return exception->ThreadId == GetCurrentThreadId() &&
           exception->ExceptionRecord.ExceptionAddress == fault->Rip &&
           exception->ExceptionRecord.ExceptionCode == EXCEPTION_ACCESS_VIOLATION;
}
}

namespace {
std::atomic<HWND> probeWindow;
std::atomic<bool> pumpMessages{true};
std::atomic<unsigned> pingCount{0};

LRESULT CALLBACK WindowProbeProc(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_NULL) ++pingCount;
    return DefWindowProcW(hwnd, message, w, l);
}

template<class Predicate>
bool Until(Predicate predicate, unsigned timeoutMs = 10000) {
    const auto deadline = GetTickCount64() + timeoutMs;
    do {
        if (predicate()) return true;
        Sleep(25);
    } while (GetTickCount64() < deadline);
    return false;
}

int VerifyWindowWatchdog(const std::wstring& prefix) {
    auto& diag = cmm::Diagnostics::Instance();
    struct Restore {
        bool performance = cmm::Diagnostics::Instance().Enabled(), logging = cmm::IsHostLoggingEnabled();
        ~Restore() {
            cmm::Diagnostics::Instance().SetEnabled(performance);
            cmm::SetLoggingEnabled(logging);
        }
    } restore;
    diag.SetEnabled(false);
    cmm::SetLoggingEnabled(true);
    pumpMessages = true;
    pingCount = 0;
    struct OwnedMutex {
        HANDLE handle = CreateMutexW(nullptr, TRUE, nullptr);
        ~OwnedMutex() { if (handle) { ReleaseMutex(handle); CloseHandle(handle); } }
    } blocker;
    DUMP_CHECK(blocker.handle != nullptr);
    std::jthread ui([&blocker](std::stop_token stop) {
        WNDCLASSW cls{};
        cls.lpfnWndProc = WindowProbeProc;
        cls.lpszClassName = L"CrimsonMenuWatchdogTest";
        cls.hInstance = GetModuleHandleW(nullptr);
        if (!RegisterClassW(&cls)) return;
        const HWND hwnd = CreateWindowW(cls.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
                                        nullptr, cls.hInstance, nullptr);
        probeWindow = hwnd;
        while (!stop.stop_requested()) {
            MSG msg{};
            if (pumpMessages) {
                if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
                Sleep(5);
            } else {
                WaitForSingleObject(blocker.handle, 400);
            }
        }
        probeWindow = nullptr;
        DestroyWindow(hwnd);
        UnregisterClassW(cls.lpszClassName, cls.hInstance);
    });
    DUMP_CHECK(Until([] { return probeWindow.load() != nullptr; }));
    const auto prefixPath = std::filesystem::path(prefix + L"window-hang-");
    wchar_t executablePath[MAX_PATH]{};
    DUMP_CHECK(GetModuleFileNameW(nullptr, executablePath, MAX_PATH) != 0);
    const std::string executable = std::filesystem::path(executablePath).filename().string();
    auto files = [&](const wchar_t* extension) {
        std::vector<std::filesystem::path> result;
        for (const auto& entry : std::filesystem::directory_iterator(prefixPath.parent_path())) {
            if (entry.path().filename().wstring().starts_with(prefixPath.filename().wstring()) &&
                entry.path().extension() == extension) result.push_back(entry.path());
        }
        return result;
    };
    Sleep(600);
    DUMP_CHECK(pingCount == 0);
    cmm::SetLoggingEnabled(false);
    diag.SetEnabled(true);
    Sleep(600);
    DUMP_CHECK(pingCount == 0);
    cmm::SetLoggingEnabled(true);
    DUMP_CHECK(Until([] { return pingCount.load() > 0; }));
    pumpMessages = false;
    Sleep(1000);
    diag.SetEnabled(false);
    Sleep(5200);
    DUMP_CHECK(files(L".log").empty() && files(L".dmp").empty());
    diag.SetEnabled(true);
    for (size_t incident = 1; incident <= 2; ++incident) {
        pumpMessages = false;
        DUMP_CHECK(Until([&] { return files(L".dmp").size() == incident; }, 15000));
        Sleep(2200);
        DUMP_CHECK(files(L".log").size() == incident && files(L".dmp").size() == incident);
        pumpMessages = true;
        DUMP_CHECK(Until([&] {
            for (const auto& path : files(L".log")) {
                std::ifstream input(path);
                const std::string log{std::istreambuf_iterator<char>(input), {}};
                const auto owner = "thread pid=" + std::to_string(GetCurrentProcessId()) +
                                   " tid=" + std::to_string(GetCurrentThreadId()) + " ";
                const auto elapsed = log.find("elapsed_ms=");
                if (elapsed == std::string::npos || std::stoull(log.substr(elapsed + 11)) < 5000) return false;
                if (log.find("window_responding observed_duration_ms=") == std::string::npos ||
                    log.find("type=mutex") == std::string::npos || log.find(owner) == std::string::npos ||
                    log.find("minidump_win32_error=0") == std::string::npos) return false;
                // 线程归属必须解析到本测试程序，卡顿结束后的 CPU 账目必须存在。
                // The thread ownership must resolve to this test executable, and the CPU ledger must exist after the stall.
                if (log.find("threads_begin count=") == std::string::npos ||
                    log.find("thread tid=") == std::string::npos ||
                    log.find("owner=" + executable + "+0x") == std::string::npos ||
                    log.find("cpu_during_stall elapsed_ms=") == std::string::npos) return false;
            }
            return true;
        }));
    }
    const DWORD uiTid = GetThreadId(ui.native_handle());
    for (const auto& path : files(L".dmp")) DUMP_CHECK(VerifyDump(path, uiTid, nullptr));
    diag.SetEnabled(false);
    for (const auto* ext : {L".log", L".dmp"}) {
        for (const auto& path : files(ext)) std::filesystem::remove(path);
    }
    return 0;
}
}

namespace {
int VerifyReportRetention(const std::wstring& base) {
    struct Cleanup {
        std::vector<std::filesystem::path> files;
        ~Cleanup() {
            cmm::thread_dump::Stop();
            cmm::thread_dump::SetRetentionLimit(5);
            for (const auto& path : files) DeleteFileW(path.c_str());
        }
    } cleanup;
    std::vector<std::vector<std::filesystem::path>> sessions;
    for (int i = 1; i <= 6; ++i) {
        const auto prefix = base + L"-crash-" + std::to_wstring(i);
        auto& files = sessions.emplace_back();
        for (const auto* suffix : {L".log", L"-unhandled.dmp", L"-first-chance.dmp", L"-callback-timeout.dmp",
                                   L"-window-hang-20260201-104500-000Z.log", L"-window-hang-20260201-104500-000Z.dmp"}) {
            const std::filesystem::path path(prefix + suffix);
            cleanup.files.push_back(path);
            DUMP_CHECK(std::ofstream(path).put('x'));
            std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now() - std::chrono::hours(7-i));
            files.push_back(path);
        }
    }
    const std::filesystem::path ini(base + L"-crash-1-unhandled.ini");
    cleanup.files.push_back(ini);
    DUMP_CHECK(std::ofstream(ini, std::ios::binary) << "[Player]\nCustom=42\n");
    const std::filesystem::path temporary(base + L"-crash-1-unhandled.dmp.tmp");
    cleanup.files.push_back(temporary);
    DUMP_CHECK(std::ofstream(temporary).put('x'));
    auto retained = [&](size_t limit) {
        for (size_t i = 0; i < sessions.size(); ++i)
            for (const auto& path : sessions[i])
                if (std::filesystem::exists(path) != (i + limit >= sessions.size())) return false;
        std::ifstream input(ini, std::ios::binary);
        const std::string contents{std::istreambuf_iterator<char>(input), {}};
        return std::filesystem::exists(temporary) && contents == "[Player]\nCustom=42\n";
    };
    cmm::thread_dump::SetRetentionLimit(5);
    DUMP_CHECK(cmm::thread_dump::Start(base.c_str()));
    DUMP_CHECK(Until([&] { return retained(5); }));
    cmm::thread_dump::SetRetentionLimit(2);
    DUMP_CHECK(Until([&] { return retained(2); }));
    return 0;
}
}

namespace {
int VerifyThreadStartModuleNames() {
    using cmm::thread_dump::IsThreadStartModule;
    DUMP_CHECK(IsThreadStartModule(L"ntdll.dll"));
    DUMP_CHECK(IsThreadStartModule(L"KERNEL32.DLL"));
    DUMP_CHECK(IsThreadStartModule(L"KernelBase.dll"));
    DUMP_CHECK(IsThreadStartModule(L"ucrtbase.dll"));
    DUMP_CHECK(IsThreadStartModule(L"msvcp_win.dll"));
    DUMP_CHECK(IsThreadStartModule(L"msvcp140.dll"));
    DUMP_CHECK(IsThreadStartModule(L"msvcp140_atomic_wait.dll"));
    DUMP_CHECK(IsThreadStartModule(L"vcruntime140_1.dll"));
    DUMP_CHECK(!IsThreadStartModule(L"CrimsonRoute.asi"));
    DUMP_CHECK(!IsThreadStartModule(L"nvwgf2umx.dll"));
    DUMP_CHECK(!IsThreadStartModule(L"CrimsonModMenu.asi"));
    DUMP_CHECK(!IsThreadStartModule(L""));
    return 0;
}
}

int TestThreadDump() {
    wchar_t temp[MAX_PATH]{}, base[MAX_PATH]{};
    DUMP_CHECK(GetTempPathW(MAX_PATH, temp) && GetTempFileNameW(temp, L"cmm", 0, base));
    const std::wstring prefix = std::wstring(base) + L"-crash-" + std::to_wstring(GetCurrentProcessId()) + L"-";
    struct Cleanup {
        const wchar_t* base;
        const std::wstring& prefix;
        ~Cleanup() {
            cmm::thread_dump::Stop();
            for (const auto* kind : {L"first-chance", L"unhandled", L"callback-timeout"})
                DeleteFileW((prefix + kind + L".dmp").c_str());
            DeleteFileW(base);
        }
    } cleanup{base, prefix};
    DUMP_CHECK(VerifyThreadStartModuleNames() == 0);
    DUMP_CHECK(VerifyReportRetention(base) == 0);
    DUMP_CHECK(cmm::thread_dump::Start(base, [] { return probeWindow.load(); }));
    std::jthread peer([](std::stop_token token) { while (!token.stop_requested()) Sleep(10); });
    const DWORD peerId = GetThreadId(peer.native_handle());
    CONTEXT context{};
    RtlCaptureContext(&context);
    EXCEPTION_RECORD record{};
    record.ExceptionCode = EXCEPTION_ACCESS_VIOLATION;
    record.ExceptionAddress = reinterpret_cast<void*>(context.Rip);
    EXCEPTION_POINTERS ep{&record, &context};
    cmm::thread_dump::OnException(&ep, false);
    cmm::thread_dump::OnException(&ep, true);
    cmm::thread_dump::OnCallbackTimeout(peerId);
    for (const auto* kind : {L"first-chance", L"unhandled", L"callback-timeout"}) {
        const auto path = prefix + kind + L".dmp";
        const auto deadline = GetTickCount64() + 10000;
        while (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES && GetTickCount64() < deadline) Sleep(10);
        DUMP_CHECK(VerifyDump(path, peerId, kind == std::wstring_view(L"callback-timeout") ? nullptr : &context));
    }
    DUMP_CHECK(VerifyWindowWatchdog(prefix) == 0);
    DUMP_CHECK(cmm::thread_dump::Stop());
    std::puts("[PASS] TestThreadDump");
    return 0;
}
