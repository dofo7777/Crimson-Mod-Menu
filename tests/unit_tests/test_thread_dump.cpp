#include "core/cmm_thread_dump.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>
#include <mutex>
#include <atomic>
#include "core/cmm_diagnostics.h"
#include "core/cmm_log.h"
#include <vector>

#define DUMP_CHECK(x) do { if (!(x)) { std::fprintf(stderr, "Thread dump check failed at %d: %s\n", __LINE__, #x); return 1; } } while (false)

namespace {
bool VerifyCrashReportLog(const std::filesystem::path& path, DWORD peerId, const CONTEXT* fault) {
    std::ifstream file(path);
    if (!file.good()) return false;
    const std::string log{std::istreambuf_iterator<char>(file), {}};
    if (log.find("crash_report=1 ") == std::string::npos) return false;
    if (log.find("threads_begin count=") == std::string::npos) return false;
    if (log.find("modules_begin count=") == std::string::npos) return false;
    if (log.find("thread tid=" + std::to_string(peerId) + " ") == std::string::npos) return false;
    if (log.find("thread tid=" + std::to_string(GetCurrentThreadId()) + " ") == std::string::npos) return false;
    if (log.find("frame[0]=0x") == std::string::npos) return false;
    if (!fault) {
        return log.find("exception_code=") == std::string::npos;
    }
    return log.find("exception_code=0xc0000005") != std::string::npos &&
           log.find("registers rip=0x") != std::string::npos &&
           log.find("stack_begin tid=" + std::to_string(GetCurrentThreadId()) + " ") != std::string::npos;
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
        HANDLE handle = CreateMutexW(nullptr, FALSE, nullptr);
        void lock() { WaitForSingleObject(handle, INFINITE); }
        void unlock() { ReleaseMutex(handle); }
        ~OwnedMutex() { if (handle) CloseHandle(handle); }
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
                // 持续等待同一把互斥锁，供看门狗采样。
                // Keep one continuous mutex wait for the watchdog to sample.
                std::lock_guard wait(blocker);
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
    // 在 ui 之后声明，确保提前返回时先解除窗口阻塞再等待线程。
    // Declared after ui so an early return unblocks the window before joining.
    std::unique_lock stalled(blocker);
    pumpMessages = false;
    Sleep(1000);
    diag.SetEnabled(false);
    Sleep(5200);
    DUMP_CHECK(files(L".log").empty() && files(L".dmp").empty());
    diag.SetEnabled(true);
    for (size_t incident = 1; incident <= 2; ++incident) {
        if (!stalled.owns_lock()) stalled.lock();
        pumpMessages = false;
        DUMP_CHECK(Until([&] { return files(L".log").size() == incident; }, 15000));
        Sleep(2200);
        DUMP_CHECK(files(L".log").size() == incident && files(L".dmp").empty());
        const auto beforeResume = pingCount.load();
        pumpMessages = true;
        stalled.unlock();
        // 看门狗在首次成功响应和下次请求之间追加恢复记录。
        // The watchdog appends the recovery record between the first successful ping and the next one.
        // 过早打开日志会阻碍看门狗独占打开文件。
        // Opening the log earlier can block its exclusive open.
        DUMP_CHECK(Until([&] { return pingCount.load() >= beforeResume + 2; }));
        const auto reports = files(L".log");
        DUMP_CHECK(reports.size() == incident);
        for (const auto& path : reports) {
            std::ifstream input(path);
            DUMP_CHECK(input.good());
            const std::string log{std::istreambuf_iterator<char>(input), {}};
            const auto owner = "thread pid=" + std::to_string(GetCurrentProcessId()) +
                               " tid=" + std::to_string(GetCurrentThreadId()) + " ";
            const auto elapsed = log.find("elapsed_ms=");
            DUMP_CHECK(elapsed != std::string::npos && std::stoull(log.substr(elapsed + 11)) >= 5000);
            DUMP_CHECK(log.find("window_responding observed_duration_ms=") != std::string::npos);
            DUMP_CHECK(log.find("type=mutex") != std::string::npos);
            DUMP_CHECK(log.find(owner) != std::string::npos);
            // 线程归属必须解析到本测试程序，卡顿结束后的 CPU 账目必须存在。
            // The thread ownership must resolve to this test executable, and the CPU ledger must exist after the stall.
            DUMP_CHECK(log.find("threads_begin count=") != std::string::npos);
            DUMP_CHECK(log.find("thread tid=") != std::string::npos);
            DUMP_CHECK(log.find(" rip=") != std::string::npos);
            DUMP_CHECK(log.find("frame[0]=0x") != std::string::npos);
            DUMP_CHECK(log.find("modules_begin count=") != std::string::npos);
            DUMP_CHECK(log.find("owner=" + executable + "+0x") != std::string::npos);
            DUMP_CHECK(log.find("cpu_during_stall elapsed_ms=") != std::string::npos);
        }
    }
    diag.SetEnabled(false);
    for (const auto& path : files(L".log")) std::filesystem::remove(path);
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
        for (const auto* suffix : {L".log", L"-unhandled.log", L"-first-chance.log", L"-callback-timeout.log",
                                   L"-window-hang-20260201-104500-000Z.log"}) {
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
    DUMP_CHECK(!IsThreadStartModule(L"OtherPlugin.asi"));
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
                DeleteFileW((prefix + kind + L".log").c_str());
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
    for (const auto* kind : {L"first-chance", L"unhandled", L"callback-timeout"}) {
        if (kind == std::wstring_view(L"callback-timeout")) cmm::thread_dump::OnCallbackTimeout(peerId);
        else cmm::thread_dump::OnException(&ep, kind == std::wstring_view(L"unhandled"));
        const auto path = prefix + kind + L".log";
        const auto deadline = GetTickCount64() + 10000;
        while (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES && GetTickCount64() < deadline) Sleep(10);
        DUMP_CHECK(Until([&] {
            return VerifyCrashReportLog(path, peerId, kind == std::wstring_view(L"callback-timeout") ? nullptr : &context);
        }));
        DUMP_CHECK(GetFileAttributesW((prefix + kind + L".dmp").c_str()) == INVALID_FILE_ATTRIBUTES);
    }
    DUMP_CHECK(VerifyWindowWatchdog(prefix) == 0);
    DUMP_CHECK(cmm::thread_dump::Stop());
    // 模拟栈指针与帧指针均指向未映射地址，验证虚拟展开不会引发进程崩溃。
    // Simulate unmapped stack and frame pointers to verify virtual unwinding does not crash the process.
    {
        wchar_t invalidBase[MAX_PATH]{};
        DUMP_CHECK(GetTempFileNameW(temp, L"cmm", 0, invalidBase));
        const std::wstring invalidPath = std::wstring(invalidBase) + L"-crash-" +
                                         std::to_wstring(GetCurrentProcessId()) + L"-first-chance.log";
        struct InvalidCleanup {
            const wchar_t* base;
            const std::wstring& path;
            ~InvalidCleanup() {
                cmm::thread_dump::Stop();
                DeleteFileW(path.c_str());
                DeleteFileW(base);
            }
        } invalidCleanup{invalidBase, invalidPath};
        DUMP_CHECK(cmm::thread_dump::Start(invalidBase));
        CONTEXT invalidContext = context;
        invalidContext.Rsp = 0x104F0770;
        invalidContext.Rbp = 0x104F0770;
        EXCEPTION_POINTERS invalidEp{&record, &invalidContext};
        cmm::thread_dump::OnException(&invalidEp, false);
        DUMP_CHECK(Until([&] {
            return VerifyCrashReportLog(invalidPath, peerId, &invalidContext);
        }));
    }
    std::puts("[PASS] TestThreadDump");
    return 0;
}
