// cmm 日志与崩溃诊断模块：异步队列写日志、旧日志保留、启动环境快照与崩溃报告
// cmm logging and crash-diagnostics module: async queued file logging, old-log retention, startup environment snapshot and crash reports
#include "cmm_log.h"
#include "cmm_crash_capture.h"
#include "crimson_mod_menu_version.h"
#include "mod_discovery/cmm_mod_persistence.h"

#include <windows.h>
#include <dxgi1_4.h>
#include "cmm_dxgi_module.h"
#include <psapi.h>
#include <winternl.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>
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
// 刷盘请求序号与已完成序号，供 FlushLog 等待写线程落盘
// Flush request and completion sequence numbers so FlushLog can wait for the writer thread
std::atomic<std::uint64_t> g_log_flush_requested{0};
std::atomic<std::uint64_t> g_log_flush_completed{0};
// 已成功入队的日志行总数；FlushLog 以调用时刻的该值为目标序号等待落盘。
// Total number of successfully queued log lines; FlushLog waits for durability up to the value captured at call time.
std::atomic<std::uint64_t> g_log_line_seq{0};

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

// 旧版独立模块清单日志的文件名前缀；清单已并入会话日志，此常量只用于清理遗留文件
// File name prefix of the former standalone module inventory log; the inventory joined the session log, so this constant only cleans leftovers
constexpr wchar_t kLegacyModuleInventoryPrefix[] = L"CrimsonModMenu-modules-";

// 删除目录中旧版独立模块清单日志，目录需以反斜杠结尾
// Delete the former standalone module inventory logs in a directory that ends with a backslash
void RemoveLegacyModuleInventories(const std::wstring& directory) {
    if (directory.empty()) return;
    WIN32_FIND_DATAW entry{};
    const HANDLE found = FindFirstFileW(
        (directory + kLegacyModuleInventoryPrefix + L"*.log").c_str(), &entry);
    if (found == INVALID_HANDLE_VALUE) return;
    do {
        if ((entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
        DeleteFileW((directory + entry.cFileName).c_str());
    } while (FindNextFileW(found, &entry));
    FindClose(found);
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
    // 启动时捕获唤醒事件句柄：事件只会在本线程确认退出后才被关闭，因此句柄在整个生命周期内有效。
    // Capture the wake event handle at startup: the event is closed only after this thread is confirmed exited, so the handle stays valid for its whole lifetime.
    HANDLE wake = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        wake = g_log_wake_event;
    }
    try {
        std::vector<std::string> local;
        local.reserve(kMaxQueuedLogLines);
        while (!g_log_thread_stop.load(std::memory_order_acquire)) {
            // 最长 250ms 轮询一次，保证停止信号最多延迟 250ms 被响应
            // Poll at most every 250 ms so the stop flag is noticed within 250 ms
            if (wake) WaitForSingleObject(wake, 250);
            else Sleep(250);
            local.clear();
            bool closeWhileDisabled = false;
            std::uint64_t batchSeq = 0;
            {
                std::lock_guard<std::mutex> lock(g_log_mutex);
                // 未启用且队列为空时跳过本轮，避免空转；未启用时同时关闭已打开句柄
                // Skip this round when logging is disabled and empty; also close any open handle while disabled
                if (!g_logging_enabled.load(std::memory_order_relaxed) &&
                    !g_log_thread_stop.load(std::memory_order_acquire) &&
                    g_log_queue.empty()) {
                    closeWhileDisabled = true;
                } else {
                    local.swap(g_log_queue);
                    // 本批次覆盖的行序号：交换时刻已入队的所有行都在本批或更早的批次中。
                    // Line sequence covered by this batch: every line queued at swap time is in this batch or an earlier one.
                    batchSeq = g_log_line_seq.load(std::memory_order_relaxed);
                }
            }
            if (closeWhileDisabled) {
                CloseLogFileOnWriter();
                continue;
            }
            // 交换后再次检查启用状态：已经换到本地的批次不得在禁用返回后继续写文件。
            // Re-check the enabled flag after the swap: a batch already moved to the local list must not be written to disk after disable returns.
            if (g_logging_enabled.load(std::memory_order_acquire)) {
                AppendDroppedLine(&local);
                WriteLogLinesOnWriter(local);
            } else {
                local.clear();
            }
            // 只有覆盖请求序号的批次真正写完并 flush 后才发布完成序号，避免 Flush 请求在 swap 之后到达时完成序号提前追平。
            // Publish the completion sequence only after a batch covering the requested sequence has been fully written and flushed, so a flush request arriving after this swap cannot be marked complete early.
            const std::uint64_t requested = g_log_flush_requested.load(std::memory_order_acquire);
            if (requested > g_log_flush_completed.load(std::memory_order_relaxed) && batchSeq >= requested) {
                if (g_log_file != INVALID_HANDLE_VALUE) FlushFileBuffers(g_log_file);
                g_log_flush_completed.store(batchSeq, std::memory_order_release);
            }
        }
        local.clear();
        {
            std::lock_guard<std::mutex> lock(g_log_mutex);
            local.swap(g_log_queue);
        }
        // 退出前再冲刷一次残留队列，发布最终完成序号，然后关闭文件。
        // Flush any remaining queued lines once more before exiting, publish the final completion sequence, then close the file.
        AppendDroppedLine(&local);
        WriteLogLinesOnWriter(local);
        const std::uint64_t finalSeq = g_log_line_seq.load(std::memory_order_acquire);
        if (finalSeq > g_log_flush_completed.load(std::memory_order_relaxed)) {
            if (g_log_file != INVALID_HANDLE_VALUE) FlushFileBuffers(g_log_file);
            g_log_flush_completed.store(finalSeq, std::memory_order_release);
        }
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
    HANDLE thread = nullptr;
    {
        // 唤醒与句柄读取都在生命周期锁内进行，避免对已关闭的句柄调用 SetEvent。
        // Wake and handle reads happen under the lifecycle lock so SetEvent never targets a closed handle.
        std::lock_guard<std::mutex> lock(g_log_mutex);
        if (g_log_wake_event) SetEvent(g_log_wake_event);
        thread = g_log_thread;
    }
    bool exited = (thread == nullptr);
    if (thread) {
        DWORD wait = WaitForSingleObject(thread, 5000);
        if (wait == WAIT_TIMEOUT) {
            // 等待超时后取消该线程上的同步 IO，强制它脱离等待状态
            // On wait timeout, cancel synchronous IO on the thread to force it out of the wait
            CancelSynchronousIo(thread);
            {
                std::lock_guard<std::mutex> lock(g_log_mutex);
                if (g_log_wake_event) SetEvent(g_log_wake_event);
            }
            wait = WaitForSingleObject(thread, 5000);
        }
        exited = (wait == WAIT_OBJECT_0);
    }
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (!exited) {
        // 写线程仍在运行：保留唤醒事件与线程句柄，避免关闭仍在使用的句柄；允许稍后重试。
        // The writer is still running: keep the wake event and thread handle so handles in use are never closed; a later call may retry.
        return;
    }
    // 只有确认写线程已经退出才关闭其句柄与唤醒事件。
    // Close the thread handle and the wake event only after the writer thread is confirmed exited.
    if (thread && g_log_thread == thread) {
        CloseHandle(thread);
        g_log_thread = nullptr;
    }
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
            const auto path = dir + data.cFileName;
            // 崩溃报告与模块清单有各自的保留规则，不参与会话日志计数
            // Crash reports and module inventories keep their own retention and do not count as session logs
            const bool separate = path.starts_with(basePath + L"-crash-") ||
                path == basePath + L"-crash.log" ||
                path.starts_with(basePath + L"-modules-");
            if (!separate) logs.push_back(path);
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
    // 每成功入队一行就推进行序号，供 FlushLog 按序号等待落盘。
    // Advance the line sequence for every successfully queued line so FlushLog can wait by sequence.
    g_log_line_seq.fetch_add(1, std::memory_order_relaxed);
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
    if (SUCCEEDED(dxgi::CreateDiagnosticFactory(&factory)) && factory) {
        SIZE_T bestMem = 0;
        IDXGIAdapter3* bestAdapter = nullptr;
        for (UINT idx = 0;; ++idx) {
            IDXGIAdapter1* adp = nullptr;
            if (factory->EnumAdapters1(idx, &adp) != S_OK) break;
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
    DWORD pathLength = 0;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(addr), &mod) &&
        mod && (pathLength = GetModuleFileNameW(mod, mod_path, MAX_PATH)) > 0 && pathLength < MAX_PATH) {
        // 要求长度小于容量并显式写入终止符，避免截断且无终止符的路径让后续 *p 循环越界读取。
        // Require the length to be below the capacity and write the terminator explicitly so a truncated, unterminated path cannot make the later *p loop read out of bounds.
        mod_path[pathLength] = L'\0';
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

// 未处理异常过滤器：写完报告后链式调用先前的过滤器
// Unhandled-exception filter: write the report, then chain to the previous filter
LONG WINAPI UnhandledCrashFilter(EXCEPTION_POINTERS* ep) {
    thread_dump::OnException(ep, true);
    WriteCrashReport("Crash", "UNHANDLED", ep);
    return g_prev_filter ? g_prev_filter(ep) : EXCEPTION_CONTINUE_SEARCH;
}

// ---------------------------------------------------------------------------
// 模块清单：启动库存与后续加载记录都写进当前会话日志，不再生成独立文件
// Module inventory: the startup snapshot and later load records join the session log instead of a separate file
// ---------------------------------------------------------------------------

// 事件队列上限、单批事件数、路径容量与已知路径上限
// Event queue cap, events per batch, path capacity and known-path cap
constexpr std::size_t kMaximumModuleEvents = 4096;
constexpr std::size_t kModuleEventsPerBatch = 64;
constexpr std::size_t kMaximumModulePathLength = 4096;
constexpr std::size_t kMaximumKnownModulePaths = 16384;

// 私有 ntdll 加载通知结构必须与 Windows 布局一致
// The private ntdll loader notification structures must match the Windows layout
struct ModuleNotificationData {
    std::uint32_t flags;
    const UNICODE_STRING* full_name;
    const UNICODE_STRING* base_name;
    void* base;
    std::uint32_t size;
};

using RegisterModuleNotificationFn = LONG(NTAPI*)(
    std::uint32_t, void(NTAPI*)(std::uint32_t, const ModuleNotificationData*, void*),
    void*, void**);
using UnregisterModuleNotificationFn = LONG(NTAPI*)(void*);

// 单个已加载映像的名称、完整路径、基址与映像大小
// One loaded image's name, full path, base address and image size
struct ModuleImageInfo {
    std::wstring name;
    std::wstring path;
    std::uintptr_t base = 0;
    std::uint32_t image_size = 0;
};

// 加载通知事件只在固定容量内保存路径，避免回调内产生无界内存占用
// Load notification events keep their path inside a fixed capacity, preventing unbounded memory use in the callback
struct ModuleImageEvent {
    ULONG_PTR base = 0;
    std::uint32_t image_size = 0;
    DWORD loader_flags = 0;
    std::size_t path_length = 0;
    wchar_t path[kMaximumModulePathLength + 1]{};
};

std::mutex g_module_state_mutex;
std::condition_variable g_module_wake_condition;
std::mutex g_module_known_mutex;
std::mutex g_module_notification_mutex;
// 多个队列的锁顺序固定为状态、加载通知、已知路径
// The fixed queue lock order is state, loader notification, then known paths
std::atomic<bool> g_module_accepting{false};
std::atomic<bool> g_module_active{false};
std::atomic<bool> g_module_initialized{false};
std::atomic<bool> g_module_dropped{false};
void* g_module_notification = nullptr;
UnregisterModuleNotificationFn g_module_unregister = nullptr;
// 路径索引只用于区分首次加载与卸载后的重新加载
// The path index distinguishes first loads from reloads after unloading
std::unordered_set<std::wstring> g_module_known_paths;
std::deque<ModuleImageEvent> g_module_events;
// 入队与已写事件序号，供 FlushModuleInventory 等待队列排空。
// Queued and written event sequences so FlushModuleInventory can wait for the queue to drain.
std::atomic<std::uint64_t> g_module_events_queued{0};
std::atomic<std::uint64_t> g_module_events_written{0};
HANDLE g_module_thread = nullptr;

std::wstring ModuleWideLower(std::wstring_view text) {
    std::wstring result(text);
    if (!result.empty()) {
        CharLowerBuffW(result.data(), static_cast<DWORD>(result.size()));
    }
    return result;
}

// 日志字段转义：控制字符与分号替换为逗号，路径分隔符保持原样
// Escape a log field: control characters and semicolons become commas while path separators stay as they are
std::string ModuleText(std::wstring_view text) {
    std::wstring cleaned(text);
    for (wchar_t& character : cleaned) {
        if (character < 0x20 || character == 0x7f || character == L';') {
            character = L',';
        }
    }
    return WideToUtf8(cleaned);
}

std::string ModuleHex(std::uintptr_t value) {
    std::array<char, 32> buffer{};
    std::snprintf(buffer.data(), buffer.size(), "0x%llX",
                  static_cast<unsigned long long>(value));
    return buffer.data();
}

std::wstring ModuleFilePath(HMODULE module) {
    std::array<wchar_t, 32768> text{};
    const DWORD length = GetModuleFileNameW(module, text.data(),
        static_cast<DWORD>(text.size()));
    if (length == 0 || length >= text.size()) return {};
    return std::wstring(text.data(), length);
}

std::wstring ModuleNameOf(std::wstring_view path) {
    const std::size_t separator = path.find_last_of(L"\\/");
    return std::wstring(path.substr(
        separator == std::wstring_view::npos ? 0 : separator + 1));
}

bool HasTrackedModuleExtension(std::wstring_view path) {
    const std::wstring name = ModuleWideLower(ModuleNameOf(path));
    return name.ends_with(L".dll") || name.ends_with(L".asi") ||
           name.ends_with(L".exe");
}

std::wstring_view ModuleKindOf(std::wstring_view path) {
    const std::wstring name = ModuleWideLower(ModuleNameOf(path));
    if (name.ends_with(L".dll")) return L"DLL";
    if (name.ends_with(L".asi")) return L"ASI";
    if (name.ends_with(L".exe")) return L"EXE";
    return L"IMAGE";
}

bool ReadModulePath(const UNICODE_STRING* value, std::wstring* output) {
    if (!value || !value->Buffer || value->Length == 0 ||
        value->Length % sizeof(wchar_t) != 0) {
        return false;
    }
    output->assign(value->Buffer, value->Length / sizeof(wchar_t));
    return true;
}

bool ReadModuleName(const UNICODE_STRING* value, wchar_t* output,
                    std::size_t capacity, std::size_t* length) {
    if (!value || !value->Buffer || !output || !length ||
        value->Length == 0 || value->Length % sizeof(wchar_t) != 0) {
        return false;
    }
    const std::size_t count = value->Length / sizeof(wchar_t);
    if (count >= capacity) return false;
    std::memcpy(output, value->Buffer, value->Length);
    *length = count;
    return true;
}

// 已知路径用于识别卸载后重新加载；首次记录不等待其他线程释放模块路径表
// Known paths identify a later reload; first records do not wait for another thread to release the path table
// 重复加载是 Windows 加载器的正常行为（引用计数增加也会触发通知），静默跳过不算丢弃
// Duplicate loads are normal Windows loader behavior (refcount bumps also fire notifications); skip silently, not a drop
bool ClaimModulePath(std::wstring_view path) {
    const std::wstring key = ModuleWideLower(path);
    std::unique_lock<std::mutex> lock(g_module_known_mutex, std::try_to_lock);
    if (!lock.owns_lock()) return true;
    if (g_module_known_paths.contains(key)) {
        return false;
    }
    if (g_module_known_paths.size() >= kMaximumKnownModulePaths) {
        // 路径表满时仍放行事件（仅无法记录去重），不丢弃加载记录
        // When the path table is full, still allow the event through (only dedup tracking is lost); do not drop the load record
        return true;
    }
    g_module_known_paths.insert(std::move(key));
    return true;
}

void ForgetModulePath(std::wstring_view path) {
    const std::wstring key = ModuleWideLower(path);
    std::unique_lock<std::mutex> lock(g_module_known_mutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        // 锁竞争导致已知路径未删除：显式记录丢弃；后续重新加载可能被错误去重，彻底修复需要可重试的退出队列（架构级改动）。
        // Lock contention leaves the known path undeleted: record the drop explicitly; a later reload may be mis-deduplicated, and a full fix needs a retryable exit queue (architectural change).
        g_module_dropped.store(true, std::memory_order_release);
        return;
    }
    g_module_known_paths.erase(key);
}

// 加载器通知只复制有界名称与路径并向写线程入队，分配失败不得越过回调边界
// The loader notification copies only bounded names and paths before queuing, and allocation failures never cross the callback boundary
void QueueModuleEvent(const ModuleNotificationData& data) noexcept {
    // 通知状态未启用时不再访问共享队列
    // Do not touch the shared queue when notification state is disabled
    if (!g_module_active.load(std::memory_order_acquire)) return;
    std::unique_lock<std::mutex> notification_lock(
        g_module_notification_mutex, std::try_to_lock);
    if (!notification_lock.owns_lock()) {
        // 锁竞争导致加载事件丢失：显式记录丢弃原因，而不是静默返回。
        // Lock contention loses the load event: record the drop reason explicitly instead of returning silently.
        g_module_dropped.store(true, std::memory_order_release);
        return;
    }
    if (!g_module_active.load(std::memory_order_acquire)) return;
    try {
        ModuleImageEvent event{};
        ReadModuleName(data.full_name, event.path,
            kMaximumModulePathLength, &event.path_length);
        if (event.path_length == 0) {
            // 完整路径缺失时只记录有界模块名
            // Record only the bounded module name when the full path is absent
            std::wstring name;
            if (!ReadModulePath(data.base_name, &name)) return;
            if (name.size() >= kMaximumModulePathLength) return;
            std::memcpy(event.path, name.data(),
                name.size() * sizeof(wchar_t));
            event.path_length = name.size();
        }
        const std::wstring_view path(event.path, event.path_length);
        if (!data.base || !HasTrackedModuleExtension(path)) return;
        if (path.empty() || !ClaimModulePath(path)) return;
        event.base = reinterpret_cast<ULONG_PTR>(data.base);
        event.image_size = data.size;
        event.loader_flags = data.flags;
        {
            std::lock_guard<std::mutex> lock(g_module_state_mutex);
            if (!g_module_accepting.load(std::memory_order_acquire)) return;
            if (g_module_events.size() >= kMaximumModuleEvents) {
                g_module_dropped.store(true, std::memory_order_release);
                ForgetModulePath(path);
                return;
            }
            try {
                g_module_events.push_back(event);
                g_module_events_queued.fetch_add(1, std::memory_order_release);
            } catch (...) {
                // 记录失败时撤销占位，稍后重新加载仍可被记录
                // Undo the claim on failure so a later reload can still be recorded
                g_module_dropped.store(true, std::memory_order_release);
                ForgetModulePath(path);
                return;
            }
        }
        g_module_wake_condition.notify_all();
    } catch (...) {
        // 分配失败不能从加载器通知越过宿主边界
        // An allocation failure must not cross the host boundary from the loader notification
        g_module_dropped.store(true, std::memory_order_release);
    }
}

void ForgetModuleFromNotification(
    const ModuleNotificationData& data) noexcept {
    std::unique_lock<std::mutex> notification_lock(
        g_module_notification_mutex, std::try_to_lock);
    if (!notification_lock.owns_lock()) {
        // 锁竞争导致卸载通知丢失：显式记录丢弃，已知路径保留可能造成后续重新加载被错误去重。
        // Lock contention loses the unload notification: record the drop explicitly; the retained known path may cause a later reload to be mis-deduplicated.
        g_module_dropped.store(true, std::memory_order_release);
        return;
    }
    try {
        std::wstring path;
        if (ReadModulePath(data.full_name, &path)) {
            ForgetModulePath(path);
        }
    } catch (...) {
        // 路径分配失败时保留已知路径，后续装卸仍由路径表去重
        // Keep the known path when allocation fails; later loads stay de-duplicated by the path table
    }
}

// 写线程把排队的加载记录逐条写进会话日志，路径与基址字段保持与启动快照一致的格式
// The writer appends each queued load record to the session log, keeping the path and base fields in the startup snapshot format
DWORD WINAPI ModuleInventoryWriter(void*) noexcept {
    std::vector<ModuleImageEvent> batch;
    batch.reserve(kModuleEventsPerBatch);
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(g_module_state_mutex);
            g_module_wake_condition.wait(lock, [] {
                return !g_module_events.empty() ||
                    !g_module_accepting.load(std::memory_order_acquire);
            });
            if (g_module_events.empty() &&
                !g_module_accepting.load(std::memory_order_acquire)) break;
            while (!g_module_events.empty() &&
                   batch.size() < kModuleEventsPerBatch) {
                batch.push_back(g_module_events.front());
                g_module_events.pop_front();
            }
        }
        for (const ModuleImageEvent& event : batch) {
            const std::wstring_view path(event.path, event.path_length);
            const std::string line =
                "LoadedModule: name=" + ModuleText(ModuleNameOf(path)) +
                "; path=" + ModuleText(path) +
                "; kind=" + ModuleText(ModuleKindOf(path)) +
                "; base=" + ModuleHex(event.base) +
                "; image_size=" + ModuleHex(event.image_size) +
                "; loader_flags=" + ModuleHex(event.loader_flags);
            LogInfo("%s", line.c_str());
        }
        // 本批记录已全部提交到宿主日志队列，推进已写序号供导出等待排空。
        // Every record in this batch has been submitted to the host log queue; advance the written sequence so exports can wait for a drain.
        g_module_events_written.fetch_add(static_cast<std::uint64_t>(batch.size()), std::memory_order_release);
        if (g_module_dropped.exchange(false, std::memory_order_acq_rel)) {
            LogWarn("ModuleInventory: dropped=1; "
                    "reason=queue_full_or_lock_contention_or_allocation_failure");
        }
        batch.clear();
    }
    return 0;
}

void NTAPI ModuleLoaderNotification(std::uint32_t reason,
                                    const ModuleNotificationData* data,
                                    void*) noexcept {
    if (!g_module_active.load(std::memory_order_acquire) || !data) return;
    if (reason == 1) {
        QueueModuleEvent(*data);
    } else if (reason == 2) {
        ForgetModuleFromNotification(*data);
    }
}

bool StartModuleNotifications() {
    g_module_active.store(false, std::memory_order_release);
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto subscribe = reinterpret_cast<RegisterModuleNotificationFn>(
        GetProcAddress(ntdll, "LdrRegisterDllNotification"));
    g_module_unregister = reinterpret_cast<UnregisterModuleNotificationFn>(
        GetProcAddress(ntdll, "LdrUnregisterDllNotification"));
    if (!subscribe || !g_module_unregister) return false;
    const LONG status = subscribe(0, &ModuleLoaderNotification, nullptr,
        &g_module_notification);
    if (status < 0 || !g_module_notification) {
        g_module_notification = nullptr;
        return false;
    }
    // 通知安装完成后才启用入队，避免回调在注册返回前访问未就绪的写线程
    // Enable queuing after installation, preventing callbacks from reaching a writer that is not ready before registration returns
    g_module_active.store(true, std::memory_order_release);
    return true;
}

void StopModuleNotifications() {
    g_module_active.store(false, std::memory_order_release);
    // 与加载通知入口共用同一锁，阻止注销期间新的回调进入
    // Use the same lock as the loader notification entry so no new callback enters during unregistration
    std::unique_lock<std::mutex> notification_lock(
        g_module_notification_mutex, std::defer_lock);
    while (!notification_lock.try_lock()) {
        Sleep(0);
    }
    if (g_module_notification && g_module_unregister) {
        g_module_unregister(g_module_notification);
    }
    g_module_notification = nullptr;
}

std::vector<ModuleImageInfo> EnumerateModuleImages() {
    std::vector<ModuleImageInfo> modules;
    std::vector<HMODULE> handles(256);
    for (;;) {
        DWORD needed = 0;
        if (!EnumProcessModulesEx(GetCurrentProcess(), handles.data(),
                static_cast<DWORD>(handles.size() * sizeof(HMODULE)),
                &needed, LIST_MODULES_ALL)) {
            return modules;
        }
        const std::size_t count = needed / sizeof(HMODULE);
        if (count <= handles.size()) {
            handles.resize(count);
            break;
        }
        handles.resize(count + 32);
    }
    modules.reserve(handles.size());
    for (HMODULE handle : handles) {
        ModuleImageInfo info;
        info.path = ModuleFilePath(handle);
        if (info.path.empty() || !HasTrackedModuleExtension(info.path)) continue;
        info.name = ModuleNameOf(info.path);
        MODULEINFO module{};
        if (GetModuleInformation(GetCurrentProcess(), handle, &module,
                sizeof(module))) {
            info.base = reinterpret_cast<std::uintptr_t>(module.lpBaseOfDll);
            info.image_size = module.SizeOfImage;
        }
        modules.push_back(std::move(info));
    }
    std::sort(modules.begin(), modules.end(),
        [](const auto& left, const auto& right) {
            const int order = _wcsicmp(left.name.c_str(), right.name.c_str());
            if (order != 0) return order < 0;
            return _wcsicmp(left.path.c_str(), right.path.c_str()) < 0;
        });
    return modules;
}

std::wstring ReadGameImageVersion(const std::wstring& path) {
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    if (size == 0) return L"unknown";
    std::vector<std::uint8_t> bytes(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, bytes.data())) {
        return L"unknown";
    }
    VS_FIXEDFILEINFO* info = nullptr;
    UINT info_size = 0;
    if (!VerQueryValueW(bytes.data(), L"\\",
            reinterpret_cast<void**>(&info), &info_size) ||
        !info || info_size < sizeof(*info)) {
        return L"unknown";
    }
    std::array<wchar_t, 64> text{};
    std::swprintf(text.data(), text.size(), L"%u.%u.%u.%u",
        HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
        HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS));
    return text.data();
}

// 启动库存写入会话日志，随后启动写线程并安装加载通知
// Write the startup snapshot into the session log, then start the writer and install load notifications
void WriteModuleSnapshot() {
    // 同一会话只捕获一次启动库存，重复调用不会重复写入
    // Capture the startup inventory once per session; repeated calls do not append duplicates
    if (g_module_initialized.exchange(true, std::memory_order_acq_rel)) return;
    const std::wstring game_path = ModuleFilePath(nullptr);
    if (game_path.empty()) {
        g_module_initialized.store(false, std::memory_order_release);
        return;
    }
    // 先停用入队，保证启动快照与后续加载记录不交错
    // Stop accepting events first so the startup snapshot and later records never interleave
    g_module_accepting.store(false, std::memory_order_release);
    const auto modules = EnumerateModuleImages();
    const std::wstring install =
        std::filesystem::path(game_path).parent_path().wstring();
    LogInfo("ModuleInventory: game_executable=%s; install_path=%s; "
            "game_version=%s; PID=%lu; module_count=%zu; "
            "extensions=DLL,ASI,EXE",
            ModuleText(game_path).c_str(), ModuleText(install).c_str(),
            ModuleText(ReadGameImageVersion(game_path)).c_str(),
            GetCurrentProcessId(), modules.size());
    for (std::size_t index = 0; index < modules.size(); ++index) {
        const auto& module = modules[index];
        const std::string line =
            "LoadedModule: index=" + std::to_string(index) +
            "; name=" + ModuleText(module.name) +
            "; path=" + ModuleText(module.path) +
            "; kind=" + ModuleText(ModuleKindOf(module.path)) +
            "; base=" + ModuleHex(module.base) +
            "; image_size=" + ModuleHex(module.image_size);
        LogInfo("%s", line.c_str());
    }
    {
        std::lock_guard<std::mutex> lock(g_module_state_mutex);
        g_module_events.clear();
    }
    g_module_dropped.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(g_module_known_mutex);
        g_module_known_paths.clear();
        for (const auto& module : modules) {
            g_module_known_paths.insert(ModuleWideLower(module.path));
        }
    }
    g_module_thread = CreateThread(nullptr, 0, ModuleInventoryWriter,
        nullptr, 0, nullptr);
    if (!g_module_thread) {
        g_module_initialized.store(false, std::memory_order_release);
        return;
    }
    // 快照完成后才启用写线程，避免队列为空时线程提前退出
    // Enable the writer only after the snapshot so an empty queue cannot stop it early
    g_module_accepting.store(true, std::memory_order_release);
    g_module_wake_condition.notify_all();
    const bool notifications_ready = StartModuleNotifications();
    LogInfo("ModuleInventory: host=CrimsonModMenu.asi; version=%s; "
            "load_notifications=%s",
            CRIMSON_MOD_MENU_VERSION_STRING,
            notifications_ready ? "enabled" : "unavailable");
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
    const std::size_t dot = base.find_last_of(L'.');
    if (dot != std::wstring::npos) base.resize(dot);
    const std::size_t sep = base.find_last_of(L"\\/");
    const std::wstring module_dir = (sep == std::wstring::npos) ? std::wstring{} : base.substr(0, sep + 1);
    const std::wstring stem = (sep == std::wstring::npos) ? base : base.substr(sep + 1);
    // 日志只写宿主托管目录，与配置、崩溃报告同处一地；托管目录不可用时直接关闭日志，不回退到游戏目录
    // Logs go only to the host managed folder that also holds the configuration and crash reports; when it is unavailable logging stays off instead of falling back to the game folder
    std::wstring folder;
    if (!HostManagedFolderPath(&folder) || folder.empty()) return;
    base = folder + L"\\" + kHostModWide;
    // 旧日志文件名形如 <模块名干>-YYYYMMDD-HHMMSSZ.log 与 <模块名干>-crash.log
    // Legacy log names take the form <stem>-YYYYMMDD-HHMMSSZ.log and <stem>-crash.log
    WIN32_FIND_DATAW entry{};
    const HANDLE found = FindFirstFileW((module_dir + stem + L"-*.log").c_str(), &entry);
    if (found != INVALID_HANDLE_VALUE) {
        do {
            if ((entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
            // 旧版独立模块清单日志已并入会话日志，模块目录中的遗留文件直接删除
            // The former standalone module inventory log joined the session log, so its leftovers in the module folder are deleted
            if (_wcsnicmp(entry.cFileName, kLegacyModuleInventoryPrefix,
                    (sizeof(kLegacyModuleInventoryPrefix) / sizeof(wchar_t)) - 1) == 0) {
                DeleteFileW((module_dir + entry.cFileName).c_str());
                continue;
            }
            const std::string source = WideToUtf8(module_dir + entry.cFileName);
            const std::string target = WideToUtf8(std::wstring(entry.cFileName));
            HostManagedImportLegacy(source.c_str(), target.c_str(), false);
        } while (FindNextFileW(found, &entry));
        FindClose(found);
    }
    RemoveLegacyModuleInventories(folder + L"\\");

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

// 唤醒日志写线程并等待当前已入队日志刷盘（最多等待 500ms）
// Wake the log writer thread and wait for the currently queued log lines to flush (up to 500 ms)
void FlushLog() {
    std::uint64_t target = 0;
    {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        if (!g_log_thread || !g_log_wake_event) return;
        // 目标序号取调用时刻已入队的行数；请求序号只增不减，并发 Flush 取最大目标。
        // The target sequence is the number of lines queued at call time; the requested sequence only grows, so concurrent flushes take the maximum target.
        target = g_log_line_seq.load(std::memory_order_relaxed);
        std::uint64_t requested = g_log_flush_requested.load(std::memory_order_relaxed);
        while (requested < target &&
               !g_log_flush_requested.compare_exchange_weak(requested, target, std::memory_order_acq_rel)) {
        }
        // 在生命周期锁内唤醒写线程，避免对已关闭或已被复用的句柄调用 SetEvent。
        // Wake the writer while holding the lifecycle lock so SetEvent never targets a closed or reused handle.
        SetEvent(g_log_wake_event);
    }
    const ULONGLONG deadline = GetTickCount64() + 500;
    while (g_log_flush_completed.load(std::memory_order_acquire) < target && GetTickCount64() < deadline) {
        Sleep(1);
    }
}

// 返回当前日志文件路径（加锁拷贝）
// Return the current log file path (locked copy)
std::wstring GetLogFilePath() {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    return g_log_path;
}

// 捕获进程模块库存并写入会话日志，同时开始记录后续加载
// Capture the process module inventory into the session log and start recording later loads
void CaptureModuleInventory() {
    WriteModuleSnapshot();
}

// 加载器通知入口：只复制有界路径并排队，不调用宿主异步日志接口
// Loader notification entry: copy the bounded path and queue it without calling the host asynchronous logger
void OnModuleLoadNotification(std::uint32_t reason,
                              const void* notification_data) noexcept {
    ModuleLoaderNotification(reason,
        static_cast<const ModuleNotificationData*>(notification_data), nullptr);
}

// 补发写线程唤醒信号，供日志导出前刷新待写记录
// Resend the writer wake signal so pending records flush before a log export
void ModuleInventoryTick() {
    g_module_wake_condition.notify_all();
}

// 唤醒模块库存写线程并等待队列排空（最多 500ms），供日志导出在最终刷盘前调用。
// Wake the module inventory writer and wait for the queue to drain (up to 500 ms); called before the final flush in a log export.
void FlushModuleInventory() {
    if (!g_module_initialized.load(std::memory_order_acquire)) return;
    const std::uint64_t target = g_module_events_queued.load(std::memory_order_acquire);
    g_module_wake_condition.notify_all();
    const ULONGLONG deadline = GetTickCount64() + 500;
    while (g_module_events_written.load(std::memory_order_acquire) < target &&
           GetTickCount64() < deadline) {
        Sleep(1);
    }
}

// 注销加载通知并等待写线程退出；超时时保留全部状态并返回 false，允许稍后重试。
// Unregister load notifications and wait for the writer to exit; on timeout keep all state and return false so a later call can retry.
bool ShutdownModuleInventory() {
    g_module_accepting.store(false, std::memory_order_release);
    if (!g_module_initialized.load(std::memory_order_acquire)) return true;
    StopModuleNotifications();
    g_module_wake_condition.notify_all();
    HANDLE thread = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_module_state_mutex);
        thread = g_module_thread;
    }
    if (thread && WaitForSingleObject(thread, 5000) != WAIT_OBJECT_0) {
        // 等待超时：不关闭线程句柄也不清理状态，保留模块引用并向调用方报告失败，调用方应阻止继续卸载并允许稍后重试。
        // Wait timed out: keep the thread handle and all state, retain the module reference and report failure so the caller stops unloading and may retry later.
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(g_module_state_mutex);
        if (thread && g_module_thread == thread) {
            CloseHandle(g_module_thread);
            g_module_thread = nullptr;
        }
        g_module_events.clear();
    }
    // 加载线程可能仍持有路径表或入队状态；短等待后再释放共享状态
    // Loader threads may still hold the path table or the queue state, so wait briefly before releasing shared state
    {
        std::lock_guard<std::mutex> lock(g_module_notification_mutex);
    }
    {
        std::lock_guard<std::mutex> lock(g_module_known_mutex);
        g_module_known_paths.clear();
    }
    g_module_active.store(false, std::memory_order_release);
    g_module_initialized.store(false, std::memory_order_release);
    g_module_dropped.store(false, std::memory_order_release);
    return true;
}

void SetLoggingEnabled(bool enabled) {
    g_logging_enabled.store(enabled, std::memory_order_release);
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (!enabled) {
        g_log_queue.clear();
        g_dropped_log_lines.store(0, std::memory_order_relaxed);
    }
    // 在生命周期锁内唤醒写线程，避免无锁读取句柄后对已关闭的句柄调用 SetEvent。
    // Wake the writer under the lifecycle lock so an unlocked handle read cannot lead to SetEvent on a closed handle.
    if (g_log_wake_event) SetEvent(g_log_wake_event);
}

bool IsHostLoggingEnabled() noexcept {
    return g_logging_enabled.load(std::memory_order_acquire);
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

// 安装崩溃处理：先安装 CrimsonRaster 风格的预打开 VEH 捕获器，再替换未处理异常过滤器（两者都幂等）
// Install crash handlers: install the CrimsonRaster-style pre-opened VEH capture first, then replace the unhandled-exception filter (both idempotent)
void InstallCrashHandler(HWND (*gameWindow)()) {
    std::wstring basePath;
    {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        basePath = g_log_base_path;
    }
    crash_capture::install(basePath.empty() ? nullptr : basePath.c_str());
    if (!thread_dump::Start(basePath.c_str(), gameWindow)) LogWarn("Thread stack minidumps unavailable");
    if (!g_filter_installed) {
        g_filter_installed = true;
        g_prev_filter = SetUnhandledExceptionFilter(UnhandledCrashFilter);
    }
}

// 卸载崩溃处理：卸载 VEH 捕获器并恢复先前的未处理异常过滤器
// Uninstall crash handlers: uninstall the VEH capture and restore the previous unhandled-exception filter
bool UninstallCrashHandler() {
    crash_capture::uninstall();
    if (g_filter_installed) {
        g_filter_installed = false;
        SetUnhandledExceptionFilter(g_prev_filter);
        g_prev_filter = nullptr;
    }
    return thread_dump::Stop();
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
