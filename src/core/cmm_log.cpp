// cmm 日志与崩溃诊断模块：异步队列写日志、旧日志保留、启动环境快照与崩溃报告
// cmm logging and crash-diagnostics module: async queued file logging, old-log retention, startup environment snapshot and crash reports
#include "cmm_log.h"
#include "crimson_mod_menu_version.h"

#include <windows.h>
#include <dxgi1_4.h>
#include <psapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace cmm {
namespace {

// 日志队列上限 512 行；超出的部分会被丢弃并计数
// Log queue cap of 512 lines; anything beyond it is dropped and counted
constexpr std::size_t kMaxQueuedLogLines = 512;

// 保护日志队列与日志路径的互斥锁
// Mutex protecting the log queue and the log paths
std::mutex g_log_mutex;
// 日志基础路径（不含时间戳后缀与 .log 扩展名）
// Log base path (without the timestamp suffix or the .log extension)
std::wstring g_log_base_path;
// 当前会话日志文件的完整路径
// Full path of the current session's log file
std::wstring g_log_path;
// 当前日志文件句柄（仅由写线程持有）
// Handle of the current log file (owned by the writer thread only)
HANDLE g_log_file = INVALID_HANDLE_VALUE;
// 待写入磁盘的日志行队列
// Queue of log lines waiting to be written to disk
std::vector<std::string> g_log_queue;
// 因队列忙或满而被丢弃的日志行计数
// Count of log lines dropped because the queue was busy or full
std::atomic<std::uint64_t> g_dropped_log_lines{0};
// 用于唤醒日志写线程的事件
// Event used to wake the log writer thread
HANDLE g_log_wake_event = nullptr;
// 日志写线程句柄
// Handle of the log writer thread
HANDLE g_log_thread = nullptr;
// 通知写线程停止的标志
// Flag telling the writer thread to stop
std::atomic<bool> g_log_thread_stop{false};
// 日志是否启用（初始化成功后才置位）
// Whether logging is enabled (set only after init succeeds)
std::atomic<bool> g_logging_enabled{false};

// 保护 GPU 适配器指针的互斥锁
// Mutex protecting the GPU adapter pointer
std::mutex g_gpu_adapter_mutex;
// 启动时选出的最佳独显适配器，用于采样 VRAM 用量
// Best discrete GPU adapter picked at startup, used for VRAM sampling
IDXGIAdapter3* g_gpu_adapter = nullptr;

// 是否已安装未处理异常过滤器
// Whether the unhandled-exception filter has been installed
bool g_filter_installed = false;
// 之前的未处理异常过滤器，卸载时需要恢复
// Previous unhandled-exception filter, restored when uninstalling
LPTOP_LEVEL_EXCEPTION_FILTER g_prev_filter = nullptr;
// 向量化异常处理（VEH）的注册句柄
// Registration handle of the vectored exception handler (VEH)
PVOID g_veh_handle = nullptr;

template <typename Fn>
// 从模块中解析导出函数指针；用 memcpy 拷贝以避免函数指针转换告警
// Resolve an exported function pointer from a module; memcpy avoids function-pointer cast warnings
Fn ResolveFn(HMODULE mod, const char* name) {
    Fn out = nullptr;
    // 模块或函数名为空时安全地得到空指针
    // Yields a null pointer safely when the module or the name is empty
    const FARPROC proc = (mod && name) ? GetProcAddress(mod, name) : nullptr;
    static_assert(sizeof(out) == sizeof(proc));
    std::memcpy(&out, &proc, sizeof(out));
    return out;
}

// 宽字符串转 UTF-8
// Convert a wide string to UTF-8
std::string WideToUtf8(std::wstring_view value) {
    if (value.empty()) return {};
    const int len = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<std::size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), out.data(), len, nullptr, nullptr);
    return out;
}

// 生成 UTC 时间戳字符串（ISO 8601、毫秒精度、以 Z 结尾）
// Build a UTC timestamp string (ISO 8601, millisecond precision, Z suffix)
std::string UtcTimestamp() {
    SYSTEMTIME st{};
    GetSystemTime(&st);
    std::array<char, 40> buf{};
    std::snprintf(buf.data(), buf.size(), "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    return buf.data();
}

// 清洗日志标记：控制字符替换为空格，分号替换为逗号，并限制最大长度
// Sanitize a log token: control characters become spaces, ';' becomes ',', and the length is capped
std::string SanitizeLogToken(std::string_view value) {
    // 单个日志标记的最大长度 160 字符
    // Max length of a single log token: 160 characters
    constexpr std::size_t kMaxLen = 160;
    std::string out;
    out.reserve((std::min)(value.size(), kMaxLen));
    for (unsigned char ch : value) {
        if (out.size() >= kMaxLen) break;
        if (ch < 0x20u || ch == 0x7fu) out.push_back(' ');
        else if (ch == ';') out.push_back(',');
        else out.push_back(static_cast<char>(ch));
    }
    return out;
}

// 仅在写线程内打开日志文件（追加模式，允许共享读/写/删除）
// Open the log file on the writer thread only (append mode, shared read/write/delete)
bool OpenLogFileOnWriter() {
    if (g_log_file != INVALID_HANDLE_VALUE) return true;
    if (g_log_path.empty()) return false;
    g_log_file = CreateFileW(
        g_log_path.c_str(), FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    return g_log_file != INVALID_HANDLE_VALUE;
}

// 仅在写线程内关闭日志文件句柄
// Close the log file handle on the writer thread only
void CloseLogFileOnWriter() {
    if (g_log_file == INVALID_HANDLE_VALUE) return;
    CloseHandle(g_log_file);
    g_log_file = INVALID_HANDLE_VALUE;
}

// 把累计丢弃的行数以 WARN 行的形式追加到待写批次
// Append the accumulated dropped-line count as a WARN line to the pending batch
void AppendDroppedLine(std::vector<std::string>* lines) {
    if (!lines || lines->empty()) return;
    const std::uint64_t dropped = g_dropped_log_lines.exchange(0, std::memory_order_acq_rel);
    if (dropped == 0) return;
    std::array<char, 160> buf{};
    std::snprintf(buf.data(), buf.size(),
                  "[%s] [WARN] dropped_lines=%llu; reason=queue_busy_or_full\r\n",
                  UtcTimestamp().c_str(), static_cast<unsigned long long>(dropped));
    lines->emplace_back(buf.data());
}

// 把一批日志行写入文件；循环处理 WriteFile 的部分写入
// Write a batch of log lines to the file, looping to handle partial writes
void WriteLogLinesOnWriter(const std::vector<std::string>& lines) {
    if (lines.empty() || !OpenLogFileOnWriter()) return;
    for (const auto& line : lines) {
        std::size_t offset = 0;
        while (offset < line.size()) {
            const DWORD req = static_cast<DWORD>(std::min<std::size_t>(
                line.size() - offset, std::numeric_limits<DWORD>::max()));
            DWORD written = 0;
            // 写入失败或写入 0 字节时放弃该行，避免死循环
            // Give up on the line when the write fails or writes 0 bytes, to avoid spinning forever
            if (!WriteFile(g_log_file, line.data() + offset, req, &written, nullptr) || written == 0) break;
            offset += written;
        }
    }
}

// 日志写线程主循环：等待唤醒事件，批量取出队列并落盘
// Writer-thread main loop: wait for the wake event, drain the queue in batches and flush to disk
DWORD WINAPI LogWriterThread(void*) {
    try {
        std::vector<std::string> local;
        local.reserve(kMaxQueuedLogLines);
        while (!g_log_thread_stop.load(std::memory_order_acquire)) {
            // 最长 250ms 轮询一次，保证停止信号最多延迟 250ms 被响应
            // Poll at most every 250 ms so the stop flag is noticed within 250 ms
            if (g_log_wake_event) WaitForSingleObject(g_log_wake_event, 250);
            else Sleep(250);
            local.clear();
            {
                std::lock_guard<std::mutex> lock(g_log_mutex);
                // 未启用且队列为空时跳过本轮，避免空转
                // Skip this round when logging is disabled and the queue is empty, to avoid busy-spinning
                if (!g_logging_enabled.load(std::memory_order_relaxed) &&
                    !g_log_thread_stop.load(std::memory_order_acquire) &&
                    g_log_queue.empty()) {
                    continue;
                }
                local.swap(g_log_queue);
            }
            AppendDroppedLine(&local);
            WriteLogLinesOnWriter(local);
        }
        local.clear();
        {
            std::lock_guard<std::mutex> lock(g_log_mutex);
            local.swap(g_log_queue);
        }
        // 退出前再冲刷一次残留队列，然后关闭文件
        // Flush any remaining queued lines once more before closing the file
        AppendDroppedLine(&local);
        WriteLogLinesOnWriter(local);
        CloseLogFileOnWriter();
        return 0;
    } catch (...) {
        CloseLogFileOnWriter();
        return 1;
    }
}

// 在持锁前提下确保写线程与唤醒事件已创建（幂等）
// Ensure the writer thread and wake event exist while holding the lock (idempotent)
bool EnsureLogWriterLocked() {
    if (g_log_thread) return true;
    g_log_thread_stop.store(false, std::memory_order_release);
    if (!g_log_wake_event) {
        g_log_wake_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }
    if (!g_log_wake_event) return false;
    g_log_thread = CreateThread(nullptr, 0, LogWriterThread, nullptr, 0, nullptr);
    return g_log_thread != nullptr;
}

// 停止写线程：置停止标志、唤醒线程并等待其退出
// Stop the writer thread: set the stop flag, wake it and wait for it to exit
void StopLogWriter() {
    g_log_thread_stop.store(true, std::memory_order_release);
    if (g_log_wake_event) SetEvent(g_log_wake_event);
    if (g_log_thread) {
        DWORD wait = WaitForSingleObject(g_log_thread, 5000);
        if (wait == WAIT_TIMEOUT) {
            // 等待超时后取消该线程上的同步 IO，强制它脱离等待状态
            // On wait timeout, cancel synchronous IO on the thread to force it out of the wait
            CancelSynchronousIo(g_log_thread);
            if (g_log_wake_event) SetEvent(g_log_wake_event);
            wait = WaitForSingleObject(g_log_thread, 5000);
        }
        // 只有成功等到线程退出才关闭其句柄，避免泄漏
        // Close the thread handle only after a successful wait, to avoid leaking it
        if (wait == WAIT_OBJECT_0) {
            CloseHandle(g_log_thread);
            g_log_thread = nullptr;
        }
    }
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log_wake_event) {
        CloseHandle(g_log_wake_event);
        g_log_wake_event = nullptr;
    }
}

// 清理旧日志：文件名带时间戳可按字典序排序，故保留最新的 4 份
// Prune old logs: timestamped file names sort lexicographically, so keep the newest 4
void PruneOldLogFiles(const std::wstring& basePath, const std::wstring& currentPath) {
    WIN32_FIND_DATAW data{};
    const std::wstring pattern = basePath + L"-*.log";
    HANDLE search = FindFirstFileW(pattern.c_str(), &data);
    if (search == INVALID_HANDLE_VALUE) return;
    const std::size_t sep = basePath.find_last_of(L"\\/");
    const std::wstring dir = (sep == std::wstring::npos) ? std::wstring{} : basePath.substr(0, sep + 1);
    std::vector<std::wstring> logs;
    do {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            logs.push_back(dir + data.cFileName);
        }
    } while (FindNextFileW(search, &data));
    FindClose(search);

    // 倒序排列，让最新的日志排在最前面
    // Sort in descending order so the newest logs come first
    std::sort(logs.begin(), logs.end(), std::greater<std::wstring>());
    std::size_t kept = 0;
    for (const auto& p : logs) {
        // 跳过当前会话正在写入的日志文件
        // Never delete the log file that the current session is writing
        if (p == currentPath) continue;
        // 最多保留 4 份旧日志
        // Keep at most 4 old log files
        if (kept < 4) {
            ++kept;
            continue;
        }
        DeleteFileW(p.c_str());
    }
}

// 借助命名互斥锁，保证多进程环境下日志清理只执行一次
// Use a named mutex so log pruning runs only once even with multiple processes
void PrepareLogRetention(const std::wstring& basePath, const std::wstring& currentPath) {
    HANDLE mtx = CreateMutexW(nullptr, FALSE, L"Local\\CrimsonModMenuLogRetention");
    const DWORD waitRes = mtx ? WaitForSingleObject(mtx, 5000) : WAIT_FAILED;
    const bool owned = (waitRes == WAIT_OBJECT_0 || waitRes == WAIT_ABANDONED);
    if (owned) PruneOldLogFiles(basePath, currentPath);
    if (owned) ReleaseMutex(mtx);
    if (mtx) CloseHandle(mtx);
}

// 日志格式化与入队：先镜像输出到 stdout，再在启用时压入队列
// Format and enqueue a log line: mirror it to stdout first, then push it to the queue when logging is enabled
void EmitLogV(const char* category, const char* fmt, va_list args) {
    if (!fmt || !category) return;

    // 2048 字节缓冲，防止 vsnprintf 格式化溢出
    // 2048-byte buffer guarding against vsnprintf overflow
    std::array<char, 2048> msgBuf{};
    std::vsnprintf(msgBuf.data(), msgBuf.size(), fmt, args);
    const std::string ts = UtcTimestamp();
    std::string line = "[" + ts + "] [" + category + "] " + msgBuf.data() + "\r\n";

    // 先回显到 stdout，便于附加调试器时直接看到日志
    // Echo to stdout first so the log is visible when a debugger is attached
    std::fprintf(stdout, "[%s] [%s] %s\n", ts.c_str(), category, msgBuf.data());
    std::fflush(stdout);

    if (!g_logging_enabled.load(std::memory_order_acquire)) return;
    // 非阻塞 try_lock：抢不到锁就计为丢弃，避免阻塞游戏线程
    // Non-blocking try_lock: count a dropped line instead of blocking the game thread
    std::unique_lock<std::mutex> lock(g_log_mutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        g_dropped_log_lines.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (!g_logging_enabled.load(std::memory_order_relaxed) || g_log_path.empty() || !g_log_thread) {
        return;
    }
    // 队列已满（512 行）：丢弃该行并唤醒写线程尽快腾空队列
    // Queue full (512 lines): drop the line and wake the writer so it drains the queue
    if (g_log_queue.size() >= kMaxQueuedLogLines) {
        g_dropped_log_lines.fetch_add(1, std::memory_order_relaxed);
        if (g_log_wake_event) SetEvent(g_log_wake_event);
        return;
    }
    g_log_queue.push_back(std::move(line));
    if (g_log_wake_event) SetEvent(g_log_wake_event);
}

// 线程安全地替换全局 GPU 适配器指针，并释放旧的引用
// Replace the global GPU adapter pointer thread-safely and release the old reference
void ReplaceGpuAdapter(IDXGIAdapter3* replacement) {
    IDXGIAdapter3* prev = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_gpu_adapter_mutex);
        prev = g_gpu_adapter;
        g_gpu_adapter = replacement;
    }
    if (prev) prev->Release();
}

// 获取 GPU 适配器引用（内部会 AddRef），调用方用完必须 Release
// Acquire a reference to the GPU adapter (AddRef inside); the caller must Release it when done
IDXGIAdapter3* AcquireGpuAdapter() {
    std::lock_guard<std::mutex> lock(g_gpu_adapter_mutex);
    if (g_gpu_adapter) g_gpu_adapter->AddRef();
    return g_gpu_adapter;
}

// 读取文件的版本资源信息（例如游戏 EXE 的文件版本）
// Read a file's version resource (e.g. the game EXE's file version)
std::string ReadFileVersion(const std::wstring& path) {
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    if (size == 0) return "unknown";
    std::vector<std::uint8_t> bytes(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, bytes.data())) return "unknown";
    VS_FIXEDFILEINFO* info = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(bytes.data(), L"\\", reinterpret_cast<void**>(&info), &len) || !info || len < sizeof(*info)) {
        return "unknown";
    }
    std::array<char, 64> buf{};
    std::snprintf(buf.data(), buf.size(), "%u.%u.%u.%u",
                  HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
                  HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS));
    return buf.data();
}

// 把 FILETIME 转换为 UTC 时间戳字符串
// Convert a FILETIME to a UTC timestamp string
std::string FormatFileTimeUtc(const FILETIME& ft) {
    SYSTEMTIME st{};
    if (!FileTimeToSystemTime(&ft, &st)) return "unknown";
    std::array<char, 40> buf{};
    std::snprintf(buf.data(), buf.size(), "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    return buf.data();
}

// 优先从注册表读取 CPU 名称；失败时回退为 架构+逻辑核数 的描述
// Prefer reading the CPU name from the registry; fall back to an architecture + logical-core-count description
std::string ReadCpuDescription() {
    std::array<wchar_t, 256> name{};
    DWORD bytes = static_cast<DWORD>(name.size() * sizeof(wchar_t));
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                     L"ProcessorNameString", RRF_RT_REG_SZ, nullptr, name.data(), &bytes) == ERROR_SUCCESS) {
        return WideToUtf8(name.data());
    }
    SYSTEM_INFO si{};
    GetNativeSystemInfo(&si);
    std::array<char, 64> buf{};
    std::snprintf(buf.data(), buf.size(), "arch=%u logical=%lu", si.wProcessorArchitecture, si.dwNumberOfProcessors);
    return buf.data();
}

// 记录启动环境快照：游戏路径/版本、Windows 与区域设置、显示器、GPU
// Log a startup environment snapshot: game path/version, Windows and locales, monitors, GPUs
void LogStartupEnvironment() {
    std::array<wchar_t, 32768> exePath{};
    const DWORD exeLen = GetModuleFileNameW(nullptr, exePath.data(), static_cast<DWORD>(exePath.size()));
    // 记录游戏 EXE 的安装目录、文件名、大小、版本与最后修改时间
    // Log the game EXE's install dir, file name, size, version and last-write time
    if (exeLen > 0 && exeLen < exePath.size()) {
        WIN32_FILE_ATTRIBUTE_DATA attr{};
        GetFileAttributesExW(exePath.data(), GetFileExInfoStandard, &attr);
        const ULARGE_INTEGER sz{ attr.nFileSizeLow, attr.nFileSizeHigh };
        const std::wstring exe(exePath.data(), exeLen);
        const std::wstring dir = exe.substr(0, exe.find_last_of(L"\\/"));
        LogInfo("Game: install_path=%s; EXE=%s; version=%s; EXE_size=%llu; EXE_modified=%s",
                WideToUtf8(dir).c_str(), WideToUtf8(exe).c_str(),
                ReadFileVersion(exe).c_str(), sz.QuadPart,
                FormatFileTimeUtc(attr.ftLastWriteTime).c_str());
    }

    // 通过 ntdll 的 RtlGetVersion 获取真实 Windows 版本号，不受应用程序清单影响
    // Use ntdll's RtlGetVersion to get the real Windows version, unaffected by the app manifest
    using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
    RTL_OSVERSIONINFOW ver{};
    ver.dwOSVersionInfoSize = sizeof(ver);
    if (const auto rtl = ResolveFn<RtlGetVersionFn>(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")) {
        rtl(&ver);
    }
    // 记录系统/用户区域以及 CPU、内存总量与可用量
    // Log the system/user locale plus CPU and total/available RAM
    std::array<wchar_t, LOCALE_NAME_MAX_LENGTH> userLoc{};
    std::array<wchar_t, LOCALE_NAME_MAX_LENGTH> sysLoc{};
    GetUserDefaultLocaleName(userLoc.data(), static_cast<int>(userLoc.size()));
    GetSystemDefaultLocaleName(sysLoc.data(), static_cast<int>(sysLoc.size()));
    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    GlobalMemoryStatusEx(&mem);
    LogInfo("System: Windows=%lu.%lu build=%lu; system_locale=%s; user_locale=%s; CPU=%s; RAM_total=%llu MiB; RAM_available=%llu MiB",
            ver.dwMajorVersion, ver.dwMinorVersion, ver.dwBuildNumber,
            WideToUtf8(sysLoc.data()).c_str(), WideToUtf8(userLoc.data()).c_str(),
            ReadCpuDescription().c_str(),
            static_cast<unsigned long long>(mem.ullTotalPhys / 1048576ull),
            static_cast<unsigned long long>(mem.ullAvailPhys / 1048576ull));

    // 枚举所有显示器：设备名、分辨率、刷新率、是否主屏
    // Enumerate all monitors: device name, resolution, refresh rate, primary flag
    unsigned monCount = 0;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR mon, HDC, LPRECT, LPARAM param) -> BOOL {
        auto* idx = reinterpret_cast<unsigned*>(param);
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi)) {
            DEVMODEW dm{};
            dm.dmSize = sizeof(dm);
            EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm);
            LogInfo("Monitor: index=%u; device=%s; bounds=(%ld,%ld)-(%ld,%ld); mode=%lux%lu@%luHz; primary=%s",
                    *idx, WideToUtf8(mi.szDevice).c_str(),
                    mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right, mi.rcMonitor.bottom,
                    dm.dmPelsWidth, dm.dmPelsHeight, dm.dmDisplayFrequency,
                    (mi.dwFlags & MONITORINFOF_PRIMARY) ? "yes" : "no");
        }
        ++(*idx);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&monCount));

    // 枚举 DXGI 适配器，挑选独显中 VRAM 最大的一个保存下来供采样使用
    // Enumerate DXGI adapters and keep the discrete one with the most VRAM for later sampling
    IDXGIFactory1* factory = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) && factory) {
        SIZE_T bestMem = 0;
        IDXGIAdapter3* bestAdapter = nullptr;
        for (UINT idx = 0;; ++idx) {
            IDXGIAdapter1* adp = nullptr;
            if (factory->EnumAdapters1(idx, &adp) == DXGI_ERROR_NOT_FOUND) break;
            if (!adp) continue;
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adp->GetDesc1(&desc))) {
                // 软件适配器（如 WARP）不参与最佳适配器候选
                // Software adapters (e.g. WARP) are excluded from best-adapter selection
                const bool sw = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
                const std::uint64_t vram = desc.DedicatedVideoMemory / 1048576ull;
                LogInfo("GPU: index=%u; model=%s; VRAM=%llu MiB; software=%s",
                        idx, WideToUtf8(desc.Description).c_str(),
                        static_cast<unsigned long long>(vram), sw ? "yes" : "no");
                if (!sw && desc.DedicatedVideoMemory >= bestMem) {
                    IDXGIAdapter3* cand = nullptr;
                    if (SUCCEEDED(adp->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&cand))) && cand) {
                        if (bestAdapter) bestAdapter->Release();
                        bestAdapter = cand;
                        bestMem = desc.DedicatedVideoMemory;
                    }
                }
            }
            adp->Release();
        }
        factory->Release();
        ReplaceGpuAdapter(bestAdapter);
    }
}

// 把地址格式化为“模块名+RVA (绝对地址)”，用于崩溃报告定位代码位置
// Format an address as "module+RVA (absolute)" to locate the code in crash reports
void FormatModuleAddr(std::uintptr_t addr, char* out, std::size_t out_sz) {
    HMODULE mod = nullptr;
    wchar_t mod_path[MAX_PATH]{};
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(addr), &mod) &&
        mod && GetModuleFileNameW(mod, mod_path, MAX_PATH) > 0) {
        // 异常处理器内不能抛异常：手工取文件名并用 WideCharToMultiByte 转 UTF-8（不用 filesystem::string()）
        // Nothing may throw inside the exception handler: take the file name by hand and convert it with WideCharToMultiByte (no filesystem::string())
        const wchar_t* base = mod_path;
        for (const wchar_t* p = mod_path; *p; ++p) {
            if (*p == L'\\' || *p == L'/') base = p + 1;
        }
        char name[MAX_PATH * 3]{};
        if (WideCharToMultiByte(CP_UTF8, 0, base, -1, name, static_cast<int>(sizeof(name)), nullptr, nullptr) <= 0) {
            name[0] = '?';
            name[1] = '\0';
        }
        const auto rva = addr - reinterpret_cast<std::uintptr_t>(mod);
        std::snprintf(out, out_sz, "%s+0x%llX (0x%llX)", name,
                      static_cast<unsigned long long>(rva), static_cast<unsigned long long>(addr));
    } else {
        std::snprintf(out, out_sz, "0x%llX", static_cast<unsigned long long>(addr));
    }
}

// 把一段文本追加写入 <日志基础名>-crash.log
// Append a block of text to <log-base-name>-crash.log
void AppendCrashFile(const char* text, DWORD len) {
    const std::wstring crashPath = g_log_base_path.empty()
        ? L"CrimsonModMenu-crash.log"
        : (g_log_base_path + L"-crash.log");
    HANDLE f = CreateFileW(crashPath.c_str(), FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(f, text, len, &written, nullptr);
        CloseHandle(f);
    }
}

// 栈溢出时栈几乎耗尽：只用很小的缓冲手工拼一行，不调用 vsnprintf 或时间格式化
// On a stack overflow the stack is nearly exhausted: build one line by hand in a tiny buffer, without vsnprintf or timestamp formatting
void WriteStackOverflowNote(const char* tag, const char* kind, const EXCEPTION_POINTERS* ep) {
    char line[128];
    std::size_t n = 0;
    auto put = [&](const char* s) { while (*s && n < sizeof(line) - 3) line[n++] = *s++; };
    put("[");
    put(tag);
    put("] [");
    put(kind);
    put("] code=0xC00000FD (stack overflow) addr=0x");
    const auto addr = (ep && ep->ExceptionRecord)
        ? reinterpret_cast<std::uintptr_t>(ep->ExceptionRecord->ExceptionAddress) : 0;
    for (int shift = 60; shift >= 0; shift -= 4) {
        if (n < sizeof(line) - 3) line[n++] = "0123456789ABCDEF"[(addr >> shift) & 0xF];
    }
    line[n++] = '\r';
    line[n++] = '\n';
    AppendCrashFile(line, static_cast<DWORD>(n));
}

// 把崩溃详情追加写入 <日志基础名>-crash.log；tag 区分真正崩溃（Crash）与首次机会异常（FirstChance）
// Append crash details to <log-base-name>-crash.log; tag separates real crashes (Crash) from first-chance exceptions (FirstChance)
void WriteCrashReport(const char* tag, const char* kind, const EXCEPTION_POINTERS* ep) {
    if (!ep || !ep->ExceptionRecord || !ep->ContextRecord) return;
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_STACK_OVERFLOW) {
        WriteStackOverflowNote(tag, kind, ep);
        return;
    }
    const auto* er = ep->ExceptionRecord;
    const auto* ctx = ep->ContextRecord;

    // 2048 字节的崩溃报告缓冲
    // 2048-byte buffer for the crash report
    char report[2048]{};
    int off = 0;
    auto append = [&](const char* fmt, ...) {
        if (off >= static_cast<int>(sizeof(report)) - 1) return;
        va_list ap;
        va_start(ap, fmt);
        int n = std::vsnprintf(report + off, sizeof(report) - static_cast<std::size_t>(off), fmt, ap);
        va_end(ap);
        if (n > 0) off += (std::min)(n, static_cast<int>(sizeof(report)) - 1 - off);
    };

    // 崩溃地址格式化缓冲
    // Buffer for the formatted crash address
    char addrBuf[256]{};
    FormatModuleAddr(reinterpret_cast<std::uintptr_t>(er->ExceptionAddress), addrBuf, sizeof(addrBuf));
    append("[%s] [%s] [%s] code=0x%08X addr=%s\r\n",
           UtcTimestamp().c_str(), tag, kind, er->ExceptionCode, addrBuf);
    // 访问违例时附加操作类型（0=读 / 1=写 / 8=执行）与目标地址
    // For access violations, append the access type (0=read / 1=write / 8=exec) and the target address
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2) {
        append("  AV type=%llu target=0x%llX\r\n",
               static_cast<unsigned long long>(er->ExceptionInformation[0]),
               static_cast<unsigned long long>(er->ExceptionInformation[1]));
    }
    // 关键寄存器 RIP/RSP/RBP，便于事后分析栈帧
    // Key registers RIP/RSP/RBP for post-mortem stack-frame analysis
    append("  RIP=0x%llX RSP=0x%llX RBP=0x%llX\r\n",
           static_cast<unsigned long long>(ctx->Rip),
           static_cast<unsigned long long>(ctx->Rsp),
           static_cast<unsigned long long>(ctx->Rbp));

    AppendCrashFile(report, static_cast<DWORD>(std::strlen(report)));
}

// VEH：对严重异常（访问违例/非法指令/特权指令/栈溢出）写记录。VEH 在任何 __except 之前运行，
// 游戏与 DRM 自己处理掉的异常也会到这里，所以标为 FirstChance 而不是 Crash
// VEH: record severe exceptions (access violation / illegal or privileged instruction / stack overflow). A VEH runs before
// any __except, so exceptions the game or DRM handles themselves arrive here too; they are tagged FirstChance, not Crash
LONG WINAPI VectoredCrashHandler(EXCEPTION_POINTERS* ep) {
    if (!ep || !ep->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;
    const DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION ||
        code == EXCEPTION_PRIV_INSTRUCTION || code == EXCEPTION_STACK_OVERFLOW) {
        static volatile LONG s_count = 0;
        // 最多记录 10 次，防止异常风暴刷爆日志文件
        // Record at most 10 times so an exception storm cannot flood the log file
        if (InterlockedIncrement(&s_count) <= 10) {
            WriteCrashReport("FirstChance", "VEH", ep);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// 未处理异常过滤器：写完报告后链式调用先前的过滤器
// Unhandled-exception filter: write the report, then chain to the previous filter
LONG WINAPI UnhandledCrashFilter(EXCEPTION_POINTERS* ep) {
    WriteCrashReport("Crash", "UNHANDLED", ep);
    return g_prev_filter ? g_prev_filter(ep) : EXCEPTION_CONTINUE_SEARCH;
}

} // 匿名命名空间在此结束
// English: end of anonymous namespace

// 初始化日志：按 DLL 路径生成带 UTC 时间戳的日志文件名，清理旧日志并启动写线程
// Init logging: derive a UTC-timestamped log file name from the DLL path, prune old logs and start the writer thread
void InitLog(void* module) {
    std::array<wchar_t, 32768> modPath{};
    const DWORD len = GetModuleFileNameW(static_cast<HMODULE>(module), modPath.data(), static_cast<DWORD>(modPath.size()));
    if (len == 0 || len >= modPath.size()) return;

    std::wstring base(modPath.data(), len);
    // 去掉扩展名得到基础路径（如 xxx.dll -> xxx）
    // Strip the extension to get the base path (e.g. xxx.dll -> xxx)
    const std::size_t dot = base.find_last_of(L'.');
    if (dot != std::wstring::npos) base.resize(dot);

    SYSTEMTIME st{};
    GetSystemTime(&st);
    // 文件名追加 UTC 时间戳后缀，形如 xxx-20240101-120000Z.log
    // Append a UTC timestamp suffix to the file name, e.g. xxx-20240101-120000Z.log
    std::array<wchar_t, 64> suffix{};
    std::swprintf(suffix.data(), suffix.size(), L"-%04u%02u%02u-%02u%02u%02uZ.log",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    const std::wstring logPath = base + suffix.data();

    // 在多进程互斥保护下清理旧日志，只保留最近几份
    // Prune old logs under a cross-process mutex, keeping only the most recent files
    PrepareLogRetention(base, logPath);

    bool ready = false;
    {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        g_log_base_path = base;
        g_log_path = logPath;
        g_log_queue.clear();
        g_log_queue.reserve(kMaxQueuedLogLines);
        g_dropped_log_lines.store(0, std::memory_order_relaxed);
        ready = EnsureLogWriterLocked();
    }
    // 只有写线程就绪之后才启用日志
    // Enable logging only after the writer thread is ready
    g_logging_enabled.store(ready, std::memory_order_release);
    if (!ready) return;

    // 记录启动行（版本号、PID、日志路径），然后输出完整环境快照
    // Log the startup line (version, PID, log path), then dump the full environment snapshot
    LogInfo("Startup: Crimson Mod Menu loaded; version=%s; PID=%lu; log=%s",
            CRIMSON_MOD_MENU_VERSION_STRING, GetCurrentProcessId(),
            SanitizeLogToken(WideToUtf8(logPath)).c_str());
    LogStartupEnvironment();
}

// 关闭日志：写关闭行、停用日志、停止写线程并释放 GPU 适配器引用
// Shutdown logging: write a shutdown line, disable logging, stop the writer thread and release the GPU adapter reference
void ShutdownLog() {
    LogInfo("Shutdown: Crimson Mod Menu unloading");
    g_logging_enabled.store(false, std::memory_order_release);
    StopLogWriter();
    ReplaceGpuAdapter(nullptr);
}

// 返回当前日志文件路径（加锁拷贝）
// Return the current log file path (locked copy)
std::wstring GetLogFilePath() {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    return g_log_path;
}

// 性能采样：工作集 / 私有提交 / 系统内存 / VRAM 用量与预算（由主线程每 60 秒调用一次）
// Performance sample: working set / private commit / system RAM / VRAM usage and budget (called every 60 s by the main thread)
void SampleLog() {
    if (!g_logging_enabled.load(std::memory_order_acquire)) return;
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));
    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    GlobalMemoryStatusEx(&mem);

    std::uint64_t vramUsage = 0;
    std::uint64_t vramBudget = 0;
    // 通过启动时保存的适配器查询本地显存用量与预算
    // Query local VRAM usage and budget via the adapter stored at startup
    if (IDXGIAdapter3* adp = AcquireGpuAdapter()) {
        DXGI_QUERY_VIDEO_MEMORY_INFO vinfo{};
        if (SUCCEEDED(adp->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &vinfo))) {
            vramUsage = vinfo.CurrentUsage / 1048576ull;
            vramBudget = vinfo.Budget / 1048576ull;
        }
        adp->Release();
    }
    LogInfo("Performance: working_set=%llu MiB; private_commit=%llu MiB; RAM_available=%llu/%llu MiB; VRAM=%llu/%llu MiB",
            static_cast<unsigned long long>(pmc.WorkingSetSize / 1048576ull),
            static_cast<unsigned long long>(pmc.PrivateUsage / 1048576ull),
            static_cast<unsigned long long>(mem.ullAvailPhys / 1048576ull),
            static_cast<unsigned long long>(mem.ullTotalPhys / 1048576ull),
            static_cast<unsigned long long>(vramUsage),
            static_cast<unsigned long long>(vramBudget));
}

// 记录游戏窗口客户区尺寸、DPI 与缩放百分比
// Log the game window's client size, DPI and scale percentage
void LogGameWindow(HWND window, const char* reason) {
    if (!g_logging_enabled.load(std::memory_order_acquire) || !window || !IsWindow(window)) return;
    RECT client{};
    GetClientRect(window, &client);
    // 缺省按 96 DPI（即 100% 缩放）估算
    // Assume 96 DPI (100% scaling) by default
    UINT dpi = 96;
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    // 运行时优先通过 GetDpiForWindow 查询窗口的真实 DPI
    // At runtime, prefer GetDpiForWindow for the window's real DPI
    if (const auto fn = ResolveFn<GetDpiForWindowFn>(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow")) {
        dpi = fn(window);
    }
    LogInfo("GameWindow: reason=%s; client_size=%ldx%ld; window_DPI=%u; scale=%u%%",
            reason ? reason : "update",
            client.right - client.left, client.bottom - client.top,
            dpi, static_cast<unsigned>((dpi * 100u + 48u) / 96u));
}

// 安装崩溃处理：先注册 VEH，再替换未处理异常过滤器（两者都幂等）
// Install crash handlers: register the VEH first, then replace the unhandled-exception filter (both idempotent)
void InstallCrashHandler() {
    if (!g_veh_handle) {
        g_veh_handle = AddVectoredExceptionHandler(0, VectoredCrashHandler);
    }
    if (!g_filter_installed) {
        g_filter_installed = true;
        g_prev_filter = SetUnhandledExceptionFilter(UnhandledCrashFilter);
    }
}

// 卸载崩溃处理：移除 VEH 并恢复先前的未处理异常过滤器
// Uninstall crash handlers: remove the VEH and restore the previous unhandled-exception filter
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

// 可变参数日志接口：INFO 级别
// Variadic log API at INFO level
void LogInfo(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    EmitLogV("INFO", fmt, args);
    va_end(args);
}

// 可变参数日志接口：WARN 级别
// Variadic log API at WARN level
void LogWarn(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    EmitLogV("WARN", fmt, args);
    va_end(args);
}

// 可变参数日志接口：ERROR 级别
// Variadic log API at ERROR level
void LogError(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    EmitLogV("ERROR", fmt, args);
    va_end(args);
}

} // 命名空间 cmm 在此结束
// English: end of namespace cmm
