// 宿主托管的模组日志实现：按宿主数据根目录与模组目录分层落盘，支持自定义保留数量与异步写盘
// Host-managed mod log implementation: writes under the host data root and each mod folder with configurable retention and async I/O
#include "cmm_mod_log.h"
#include "cmm_log.h"
#include "../mod_discovery/cmm_control_values.h"
#include "../mod_discovery/cmm_registry.h"

#include <windows.h>

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <future>
#include <functional>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace cmm {
namespace {

// 单条消息最大字节数，避免恶意或异常日志占满队列内存
// Maximum bytes per log message to prevent unbounded queue memory growth
constexpr std::size_t kMaxModLogMessageBytes = 8192;
// 分类/自定义类型标签最大字节数
// Maximum bytes per category or custom log type tag
constexpr std::size_t kMaxModLogCategoryBytes = 64;
// 异步队列上限，超出时丢弃新条目并统计丢弃计数，确保不阻塞游戏线程
// Async queue cap; overflow drops new lines and tracks drop counts so game threads never block
constexpr std::size_t kMaxQueuedModLogLines = 2048;

// 合法日志标志位掩码
// Mask of valid managed log flags
constexpr std::uint32_t kValidModLogFlags =
    CRIMSON_MOD_LOG_MIRROR_HOST | CRIMSON_MOD_LOG_FLUSH_IMMEDIATELY;

// 将日志等级转换为与宿主一致的文本标签
// Convert a log level into the host-matching text label
const char* LevelTag(CrimsonLogLevel level) {
    switch (level) {
        case CRIMSON_LOG_TRACE: return "TRACE";
        case CRIMSON_LOG_DEBUG: return "DEBUG";
        case CRIMSON_LOG_INFO:  return "INFO";
        case CRIMSON_LOG_WARN:  return "WARN";
        case CRIMSON_LOG_ERROR: return "ERROR";
        default:                return "INFO";
    }
}

// 格式化当前 UTC 时间戳，与 cmm_log.cpp 的 [YYYY-MM-DDTHH:MM:SS.mmmZ] 完全一致
// Format the current UTC timestamp identically to cmm_log.cpp ([YYYY-MM-DDTHH:MM:SS.mmmZ])
std::string FormatUtcTimestamp() {
    SYSTEMTIME st{};
    GetSystemTime(&st);
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    return buf;
}

// 生成与宿主一致的会话时间戳文件名后缀：YYYYMMDD-HHMMSS-mmm
// Build the host-matching session timestamp suffix: YYYYMMDD-HHMMSS-mmm
std::wstring FormatSessionStamp() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[32]{};
    std::swprintf(buf, sizeof(buf) / sizeof(buf[0]), L"%04u%02u%02u-%02u%02u%02u-%03u",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    return buf;
}

// ASCII/UTF-8 转宽字符（仅用于路径与模组 ID）
// Convert UTF-8 to wide string (used for paths and mod IDs)
std::wstring Utf8ToWide(const std::string& text) {
    if (text.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
    return out;
}

// 宽字符路径转 UTF-8
// Convert a wide path string to UTF-8
std::string WideToUtf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr, nullptr);
    return out;
}

// 递归创建目录（仅处理项目内/宿主目录下的相对层级）
// Recursively create directories along the target path
bool EnsureDirectoryExists(const std::wstring& dir) {
    if (dir.empty()) return false;
    DWORD attr = GetFileAttributesW(dir.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) return true;
    const std::size_t slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos && slash > 0) {
        const std::wstring parent = dir.substr(0, slash);
        if (parent.size() > 2 || (parent.size() == 2 && parent[1] != L':')) {
            EnsureDirectoryExists(parent);
        }
    }
    if (CreateDirectoryW(dir.c_str(), nullptr)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS;
}

// 迁移旧布局：<module>.logs\<模组>\* 搬进 <module>\<模组>\，目标已存在则跳过，失败保留旧文件
// Migrate the legacy layout: move <module>.logs\<mod>\* into <module>\<mod>\ and skip existing targets, keeping legacy files when a move fails
void MigrateLegacyLogDirectory(const std::wstring& rootDir) {
    const std::wstring legacyRoot = rootDir + L".logs";
    WIN32_FIND_DATAW entry{};
    const HANDLE mods = FindFirstFileW((legacyRoot + L"\\*").c_str(), &entry);
    if (mods == INVALID_HANDLE_VALUE) return;
    do {
        if ((entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
        if (wcscmp(entry.cFileName, L".") == 0 || wcscmp(entry.cFileName, L"..") == 0) continue;
        const std::wstring name(entry.cFileName);
        const std::string id = WideToUtf8(name);
        if (!SafeModId(id)) continue;
        const std::wstring targetDir = rootDir + L"\\" + name;
        EnsureDirectoryExists(targetDir);
        WIN32_FIND_DATAW file{};
        const std::wstring files = legacyRoot + L"\\" + entry.cFileName + L"\\*";
        const HANDLE found = FindFirstFileW(files.c_str(), &file);
        if (found == INVALID_HANDLE_VALUE) continue;
        do {
            if ((file.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
            const std::wstring from = legacyRoot + L"\\" + entry.cFileName + L"\\" + file.cFileName;
            const std::wstring to = targetDir + L"\\" + file.cFileName;
            // 目标已存在时不覆盖玩家已有日志
            // Do not overwrite an existing player log when the target is already present
            if (GetFileAttributesW(to.c_str()) != INVALID_FILE_ATTRIBUTES) continue;
            MoveFileW(from.c_str(), to.c_str());
        } while (FindNextFileW(found, &file));
        FindClose(found);
    } while (FindNextFileW(mods, &entry));
    FindClose(mods);
}

// 计算默认托管日志根目录：<host_module_without_ext>，每个模组在其下拥有独立子目录
// Compute the default managed log root directory: <host_module_without_ext>, where each mod owns its own sub folder
std::wstring DefaultManagedLogRoot() {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&DefaultManagedLogRoot), &self);
    std::wstring modulePath(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(self, modulePath.data(), static_cast<DWORD>(modulePath.size()));
        if (len == 0) return L"CrimsonModMenu";
        if (len < modulePath.size() - 1) {
            modulePath.resize(len);
            break;
        }
        modulePath.resize(modulePath.size() * 2);
    }
    const std::size_t slash = modulePath.find_last_of(L"\\/");
    const std::size_t dot = modulePath.find_last_of(L'.');
    if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash)) {
        modulePath.resize(dot);
    }
    // 首次使用时把旧 CrimsonModMenu.logs 里的日志搬进新的模组目录
    // Move legacy CrimsonModMenu.logs content into the new per-mod folders on first use
    static const bool migrated = (MigrateLegacyLogDirectory(modulePath), true);
    (void)migrated;
    return modulePath;
}

// 清理指定模组目录下超出保留上限的旧日志文件（按文件名降序保留最新 keepExisting 份）
// Prune old log files in the mod directory beyond the retention limit (descending by name, keeping keepExisting newest)
void PruneModLogFiles(const std::wstring& modDir, const std::wstring& modPrefix,
                      const std::wstring& keepPath, std::uint32_t maxFiles) {
    if (maxFiles == 0) return;
    const std::wstring pattern = modDir + L"\\" + modPrefix + L"-*.log";
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileW(pattern.c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE) return;
    std::vector<std::wstring> files;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
        const std::wstring_view name(fd.cFileName);
        if (name.starts_with(modPrefix + L"-crash-") || name == modPrefix + L"-crash.log") continue;
        files.push_back(modDir + L"\\" + fd.cFileName);
    } while (FindNextFileW(find, &fd));
    FindClose(find);

    // 按完整路径降序排列（时间戳后缀保证字典序即时间序）
    // Sort descending by path (timestamp suffix guarantees lexicographical order equals chronological order)
    std::sort(files.begin(), files.end(), std::greater<std::wstring>());

    // 保留当前文件与最新的 (maxFiles - 1) 份旧文件
    // Keep the active file plus the newest (maxFiles - 1) older files
    std::uint32_t kept = keepPath.empty() ? 0u : 1u;
    for (const auto& path : files) {
        if (!keepPath.empty() && _wcsicmp(path.c_str(), keepPath.c_str()) == 0) continue;
        if (kept < maxFiles) {
            ++kept;
        } else {
            DeleteFileW(path.c_str());
        }
    }
}

// 规范化自定义分类标签：移除换行与方括号，避免破坏日志行结构
// Sanitize custom category tag: strip newlines and brackets so log line structure stays intact
std::string SanitizeCategory(const char* category) {
    if (!category || !category[0]) return {};
    std::string out;
    out.reserve(32);
    for (const char* p = category; *p && out.size() < kMaxModLogCategoryBytes; ++p) {
        const unsigned char c = static_cast<unsigned char>(*p);
        if (c < 0x20 || c == '[' || c == ']') continue;
        out.push_back(static_cast<char>(c));
    }
    return out;
}

// 规范化消息文本：将内部换行替换为转义或空格，保证单条日志占一行
// Sanitize message text: normalize embedded line breaks so each log entry occupies one line
std::string SanitizeMessage(const char* message) {
    if (!message) return {};
    const std::size_t rawLen = strnlen(message, kMaxModLogMessageBytes);
    std::string out;
    out.reserve(rawLen);
    for (std::size_t i = 0; i < rawLen; ++i) {
        const char c = message[i];
        if (c == '\r') continue;
        if (c == '\n') {
            out += "\\n";
        } else {
            out.push_back(c);
        }
    }
    return out;
}

// 配置字段由入队锁保护；文件句柄与路径只由工作线程访问。
// The queue lock protects configuration; only the writer thread accesses file handles and paths.
struct ModLogChannel {
    std::string mod_id;
    std::wstring root_dir;
    std::uint32_t max_files = ModLogStore::kDefaultMaxFiles;
    CrimsonLogLevel min_level = CRIMSON_LOG_TRACE;
    std::uint32_t flags = 0;
    std::uint64_t dropped_lines = 0;
    std::wstring file_path;
    HANDLE file_handle = INVALID_HANDLE_VALUE;
    // 仅日志线程访问，成功写入后提升，供查看器跳过无变化的文件。
    // Writer-only generation advances after successful writes so viewers can skip unchanged files.
    std::uint64_t revision = 0;
    // 粘性 IO 错误标志：首个打开/写入/flush 错误置位，整行写成功后清除，供 Flush 上报。
    // Sticky IO error flag: set on the first open/write/flush error, cleared after a fully written line, and reported by Flush.
    bool io_failed = false;
};

#ifdef CMM_UNIT_TESTS
std::atomic<HANDLE> g_writeEntered{};
std::atomic<HANDLE> g_writeResume{};
#endif

bool OpenChannel(ModLogChannel& ch, std::uint32_t maxFiles) {
    if (ch.file_handle != INVALID_HANDLE_VALUE) return true;
    const std::wstring root = ch.root_dir.empty() ? DefaultManagedLogRoot() : ch.root_dir;
    const std::wstring name = Utf8ToWide(ch.mod_id);
    const std::wstring dir = root + L"\\" + name;
    if (!EnsureDirectoryExists(dir)) return false;
    const std::wstring stamp = FormatSessionStamp();
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        std::wstring path = dir + L"\\" + name + L"-" + stamp;
        if (attempt) path += L"-" + std::to_wstring(attempt);
        path += L".log";
        ch.file_handle = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                     nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (ch.file_handle != INVALID_HANDLE_VALUE) {
            ch.file_path = std::move(path);
            PruneModLogFiles(dir, name, ch.file_path, maxFiles);
            return true;
        }
        if (GetLastError() != ERROR_FILE_EXISTS) break;
    }
    return false;
}

void CloseChannel(ModLogChannel& ch) {
    if (ch.file_handle == INVALID_HANDLE_VALUE) return;
    FlushFileBuffers(ch.file_handle);
    CloseHandle(ch.file_handle);
    ch.file_handle = INVALID_HANDLE_VALUE;
}

// 所有磁盘操作都在同一个工作线程按队列顺序执行，任务持有频道所有权。
// Every disk operation runs in queue order on one writer, and each job owns its channel.
struct ModLogStoreState {
    std::mutex mutex;
    std::mutex lifecycle_mutex;
    std::condition_variable cv;
    std::wstring custom_root_dir;
    std::unordered_map<std::string, std::shared_ptr<ModLogChannel>> channels;
    std::deque<std::function<void()>> queue;
    std::thread worker;
    bool stopping = false;

    std::shared_ptr<ModLogChannel> ChannelLocked(const char* id) {
        auto& channel = channels[id];
        if (!channel) {
            channel = std::make_shared<ModLogChannel>();
            channel->mod_id = id;
            channel->root_dir = custom_root_dir;
        }
        return channel;
    }

    void EnqueueLocked(std::function<void()> job) {
        if (!worker.joinable()) worker = std::thread([this] { WorkerLoop(); });
        queue.push_back(std::move(job));
        cv.notify_one();
    }

    void WorkerLoop() {
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock lock(mutex);
                cv.wait(lock, [&] { return stopping || !queue.empty(); });
                if (queue.empty()) break;
                job = std::move(queue.front());
                queue.pop_front();
            }
            try { job(); } catch (...) {}
        }
    }

    void Stop() {
        std::lock_guard lifecycle(lifecycle_mutex);
        {
            std::lock_guard lock(mutex);
            if (!channels.empty()) {
                auto closing = std::move(channels);
                channels.clear();
                EnqueueLocked([closing = std::move(closing)] {
                    for (const auto& [id, channel] : closing) CloseChannel(*channel);
                });
            }
            stopping = true;
            cv.notify_all();
        }
        if (worker.joinable()) worker.join();
    }
    ~ModLogStoreState() { Stop(); }
};

ModLogStoreState& State() {
    static ModLogStoreState state;
    return state;
}

// 同步控制任务也通过队列执行，等待期间不会持有生产者锁。
// Synchronous control jobs also use the queue, releasing the producer lock before waiting.
template<class Result, class Fn>
std::future<Result> QueueResultLocked(ModLogStoreState& state, Fn fn) {
    auto task = std::make_shared<std::packaged_task<Result()>>(std::move(fn));
    auto result = task->get_future();
    state.EnqueueLocked([task] { (*task)(); });
    return result;
}

// 结束匿名命名空间。
// End the anonymous namespace.
}

ModLogStore& ModLogStore::Instance() {
    static ModLogStore instance;
    return instance;
}
ModLogStore::~ModLogStore() = default;

void ModLogStore::SetDirectory(const std::wstring& root_dir) {
    auto& state = State();
    std::lock_guard lifecycle(state.lifecycle_mutex);
    std::future<void> done;
    {
        std::lock_guard lock(state.mutex);
        auto closing = std::move(state.channels);
        state.channels.clear();
        state.custom_root_dir = root_dir;
        state.stopping = false;
        done = QueueResultLocked<void>(state, [closing = std::move(closing)] {
            for (const auto& [id, channel] : closing) CloseChannel(*channel);
        });
    }
    done.get();
}

bool ModLogStore::Configure(const char* mod_id, const CrimsonModLogConfig* config) {
    if (!mod_id || !SafeModId(mod_id)) return false;
    std::uint32_t maxFiles = kDefaultMaxFiles, flags = 0;
    CrimsonLogLevel minLevel = CRIMSON_LOG_TRACE;
    if (config) {
        if (config->struct_size != sizeof(*config) || (config->flags & ~kValidModLogFlags) ||
            config->max_files > kMaxAllowedFiles || config->min_level < CRIMSON_LOG_TRACE ||
            config->min_level > CRIMSON_LOG_ERROR) return false;
        maxFiles = config->max_files ? config->max_files : kDefaultMaxFiles;
        flags = config->flags;
        minLevel = config->min_level;
    }
    auto& state = State();
    std::lock_guard lock(state.mutex);
    if (state.stopping) return false;
    auto channel = state.ChannelLocked(mod_id);
    channel->max_files = maxFiles;
    channel->min_level = minLevel;
    channel->flags = flags;
    state.EnqueueLocked([channel, maxFiles] {
        if (channel->file_handle == INVALID_HANDLE_VALUE) return;
        const auto separator = channel->file_path.find_last_of(L"\\/");
        PruneModLogFiles(channel->file_path.substr(0, separator), Utf8ToWide(channel->mod_id),
                         channel->file_path, maxFiles);
    });
    return true;
}

bool ModLogStore::Log(const char* mod_id, CrimsonLogLevel level, const char* category_utf8, const char* message_utf8) {
    if (!mod_id || !SafeModId(mod_id) || !message_utf8 || level < CRIMSON_LOG_TRACE || level > CRIMSON_LOG_ERROR) return false;
    const std::string category = SanitizeCategory(category_utf8);
    const std::string message = SanitizeMessage(message_utf8);
    std::string line = "[" + FormatUtcTimestamp() + "] [" + LevelTag(level) + "] ";
    if (!category.empty()) line += "[" + category + "] ";
    line += message + "\r\n";
    auto& state = State();
    std::lock_guard lock(state.mutex);
    if (state.stopping) return false;
    auto channel = state.ChannelLocked(mod_id);
    if (level < channel->min_level) return true;
    if (state.queue.size() >= kMaxQueuedModLogLines) { ++channel->dropped_lines; return false; }
    // 若此前因队列满丢弃过日志行，在下一次成功入队时补记一条丢弃计数警告。
    // If earlier lines were dropped due to a full queue, prepend a dropped-line warning on the next accepted write.
    if (channel->dropped_lines > 0) {
        const std::uint64_t dropped = std::exchange(channel->dropped_lines, 0);
        std::array<char, 160> warn{};
        std::snprintf(warn.data(), warn.size(),
                      "[%s] [WARN] dropped_lines=%llu; reason=queue_busy_or_full\r\n",
                      FormatUtcTimestamp().c_str(), static_cast<unsigned long long>(dropped));
        line.insert(0, warn.data());
    }
    const auto flags = channel->flags;
    const auto maxFiles = channel->max_files;
    state.EnqueueLocked([channel, line = std::move(line), flags, maxFiles, level, category, message] {
#ifdef CMM_UNIT_TESTS
        if (const auto entered = g_writeEntered.load()) {
            SetEvent(entered);
            if (const auto resume = g_writeResume.load()) WaitForSingleObject(resume, 5000);
        }
#endif
        // 循环处理部分写入，并记录首个打开/写入/flush 错误供 Flush 上报；只有整行写完才推进 revision。
        // Loop over partial writes and record the first open/write/flush error for Flush to report; the revision advances only after the whole line is written.
        if (OpenChannel(*channel, maxFiles)) {
            std::size_t offset = 0;
            while (offset < line.size()) {
                DWORD written = 0;
                const DWORD request = static_cast<DWORD>(std::min<std::size_t>(line.size() - offset, MAXDWORD));
                if (!WriteFile(channel->file_handle, line.data() + offset, request, &written, nullptr) || written == 0) {
                    channel->io_failed = true;
                    break;
                }
                offset += written;
            }
            if (offset == line.size()) {
                // 整行写成功：清除之前的粘性错误并推进 revision。
                // Full line written: clear any earlier sticky error and advance the revision.
                channel->io_failed = false;
                ++channel->revision;
            }
            if ((flags & CRIMSON_MOD_LOG_FLUSH_IMMEDIATELY) && !FlushFileBuffers(channel->file_handle)) {
                channel->io_failed = true;
            }
        } else {
            channel->io_failed = true;
        }
        // 宿主镜像日志同样在后台写，调用线程不会等待另一条磁盘路径。
        // Mirrored host logs also run in the background so callers never wait for another disk path.
        if (flags & CRIMSON_MOD_LOG_MIRROR_HOST) {
            const char* cat = category.c_str();
            if (level >= CRIMSON_LOG_ERROR) LogError("[mod:%s%s%s] %s", channel->mod_id.c_str(), *cat ? ":" : "", cat, message.c_str());
            else if (level >= CRIMSON_LOG_WARN) LogWarn("[mod:%s%s%s] %s", channel->mod_id.c_str(), *cat ? ":" : "", cat, message.c_str());
            else LogInfo("[mod:%s%s%s] %s", channel->mod_id.c_str(), *cat ? ":" : "", cat, message.c_str());
        }
    });
    return true;
}

bool ModLogStore::Flush(const char* mod_id) {
    if (!mod_id || !SafeModId(mod_id)) return false;
    auto& state = State();
    std::future<bool> done;
    {
        std::lock_guard lock(state.mutex);
        const auto it = state.channels.find(mod_id);
        if (state.stopping || it == state.channels.end()) return false;
        done = QueueResultLocked<bool>(state, [channel = it->second] {
            // 有粘性 IO 错误或句柄无效时返回失败，而不是无条件返回成功。
            // Report failure on a sticky IO error or an invalid handle instead of unconditionally succeeding.
            if (channel->io_failed) return false;
            return channel->file_handle != INVALID_HANDLE_VALUE &&
                   FlushFileBuffers(channel->file_handle) != FALSE;
        });
    }
    return done.get();
}

void ModLogStore::FlushAll() {
    auto& state = State();
    std::future<bool> done;
    {
        std::lock_guard lock(state.mutex);
        if (state.stopping || state.channels.empty()) return;
        std::vector<std::shared_ptr<ModLogChannel>> active;
        active.reserve(state.channels.size());
        for (const auto& [id, channel] : state.channels) active.push_back(channel);
        done = QueueResultLocked<bool>(state, [active = std::move(active)] {
            for (const auto& channel : active) {
                if (channel && channel->file_handle != INVALID_HANDLE_VALUE) {
                    FlushFileBuffers(channel->file_handle);
                }
            }
            return true;
        });
    }
    (void)done.get();
}

std::uint32_t ModLogStore::CopyLogPath(const char* mod_id, char* out_path_utf8, std::uint32_t capacity) {
    if (out_path_utf8 && capacity) *out_path_utf8 = '\0';
    if (!mod_id || !SafeModId(mod_id)) return 0;
    auto& state = State();
    std::future<std::wstring> done;
    {
        std::lock_guard lock(state.mutex);
        if (state.stopping) return 0;
        auto channel = state.ChannelLocked(mod_id);
        done = QueueResultLocked<std::wstring>(state, [channel, maxFiles = channel->max_files] {
            return OpenChannel(*channel, maxFiles) ? channel->file_path : std::wstring{};
        });
    }
    const auto utf8 = WideToUtf8(done.get());
    if (utf8.empty() || utf8.size() >= UINT32_MAX) return 0;
    const auto needed = static_cast<std::uint32_t>(utf8.size() + 1);
    if (out_path_utf8 && capacity >= needed) std::memcpy(out_path_utf8, utf8.c_str(), needed);
    return needed;
}

int ModLogStore::Read(const char* mod_id, const char* file_name, std::uint32_t maximum,
                      char* output, std::uint32_t capacity, std::uint32_t* bytes,
                      std::uint64_t* revision) {
    if (bytes) *bytes = 0;
    if (output && capacity) *output = '\0';
    if (!mod_id || !SafeModId(mod_id) || !maximum || maximum > 8u * 1024u * 1024u) return 0;
    const std::string name = file_name ? file_name : "";
    const std::string prefix = std::string(mod_id) + "-";
    if (!name.empty() && (name.find_first_of("\\/:") != std::string::npos ||
        !name.starts_with(prefix) || !name.ends_with(".log"))) return 0;
    struct Result { int status = 0; std::string text; std::uint64_t generation = 0; };
    const auto previous = revision ? *revision : UINT64_MAX;
    auto& state = State();
    std::future<Result> done;
    {
        std::lock_guard lock(state.mutex);
        if (state.stopping) return 0;
        const auto found = state.channels.find(mod_id);
        const auto channel = found == state.channels.end() ? nullptr : found->second;
        const auto root = state.custom_root_dir;
        const std::string id(mod_id);
        done = QueueResultLocked<Result>(state, [channel, root, id, name, maximum, previous] {
            Result result;
            if (name.empty()) {
                // 先验证当前频道与文件是否存在：不存在时返回 0，而不是以空内容返回成功。
                // Verify the current channel and file exist first: return 0 when absent instead of succeeding with empty content.
                if (!channel || channel->file_path.empty()) return result;
                result.generation = channel->revision;
                if (previous == result.generation) {
                    // 仅当文件仍存在时才报告“未变化”，避免 revision 为 0 绕过存在性检查返回 2。
                    // Report unchanged only while the file still exists so a zero revision cannot bypass the existence check and return 2.
                    result.status = GetFileAttributesW(channel->file_path.c_str()) != INVALID_FILE_ATTRIBUTES ? 2 : 0;
                    return result;
                }
            }
            const std::wstring path = name.empty() ? channel->file_path :
                (root.empty() ? DefaultManagedLogRoot() : root) + L"\\" + Utf8ToWide(id) + L"\\" + Utf8ToWide(name);
            HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) return result;
            LARGE_INTEGER length{};
            if (GetFileSizeEx(file, &length) && length.QuadPart >= 0) {
                LARGE_INTEGER offset{};
                offset.QuadPart = std::max<LONGLONG>(0, length.QuadPart - maximum);
                if (SetFilePointerEx(file, offset, nullptr, FILE_BEGIN)) {
                    result.text.resize(static_cast<size_t>(length.QuadPart - offset.QuadPart));
                    DWORD read = 0;
                    result.status = result.text.empty() ||
                        (ReadFile(file, result.text.data(), static_cast<DWORD>(result.text.size()), &read, nullptr) && read == result.text.size());
                    // 尾部从完整行开始，避免截断 UTF-8 字符或半条记录；单行超长不含换行时跳过残缺 UTF-8 续字节。
                    // Start a clipped tail on a full line to avoid broken UTF-8 or partial records; if no newline exists, skip leading UTF-8 continuation bytes.
                    if (offset.QuadPart && !result.text.empty()) {
                        const auto newline = result.text.find('\n');
                        if (newline != std::string::npos) {
                            result.text.erase(0, newline + 1);
                        } else {
                            std::size_t skip = 0;
                            while (skip < result.text.size() &&
                                   (static_cast<unsigned char>(result.text[skip]) & 0xC0u) == 0x80u) {
                                ++skip;
                            }
                            if (skip) result.text.erase(0, skip);
                        }
                    }
                }
            }
            CloseHandle(file);
            return result;
        });
    }
    const auto result = done.get();
    if (!result.status) return 0;
    if (bytes) *bytes = static_cast<std::uint32_t>(result.text.size());
    if (result.status == 2) return 2;
    if (!output || capacity <= result.text.size()) return -1;
    std::memcpy(output, result.text.c_str(), result.text.size() + 1);
    if (revision) *revision = result.generation;
    return 1;
}

int ModLogStore::Visit(const char* mod_id, CrimsonModLogVisitFn visitor, void* context) {
    if (!mod_id || !SafeModId(mod_id) || !visitor) return 0;
    struct Entry { std::string name; std::uint64_t bytes; bool current; };
    auto& state = State();
    std::future<std::vector<Entry>> done;
    {
        std::lock_guard lock(state.mutex);
        if (state.stopping) return 0;
        const auto found = state.channels.find(mod_id);
        const auto channel = found == state.channels.end() ? nullptr : found->second;
        const auto root = state.custom_root_dir;
        const std::string id(mod_id);
        done = QueueResultLocked<std::vector<Entry>>(state, [channel, root, id] {
            std::vector<Entry> entries;
            const auto directory = (root.empty() ? DefaultManagedLogRoot() : root) + L"\\" + Utf8ToWide(id) + L"\\";
            WIN32_FIND_DATAW data{};
            HANDLE search = FindFirstFileW((directory + Utf8ToWide(id) + L"-*.log").c_str(), &data);
            if (search == INVALID_HANDLE_VALUE) return entries;
            do {
                if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                entries.push_back({WideToUtf8(data.cFileName),
                    (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow,
                    channel && channel->file_path == directory + data.cFileName});
            } while (entries.size() < 1000 && FindNextFileW(search, &data));
            FindClose(search);
            std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.name > b.name; });
            return entries;
        });
    }
    // 用户回调在调用线程执行，避免嵌套日志读取等待同一工作线程。
    // Invoke client callbacks on the caller so nested log reads never wait on the same worker.
    for (const auto& entry : done.get())
        if (!visitor(entry.name.c_str(), entry.bytes, entry.current ? 1 : 0, context)) break;
    return 1;
}

void ModLogStore::CloseMod(const std::string& mod_id) {
    auto& state = State();
    std::future<void> done;
    {
        std::lock_guard lock(state.mutex);
        const auto it = state.channels.find(mod_id);
        if (state.stopping || it == state.channels.end()) return;
        done = QueueResultLocked<void>(state, [channel = it->second] { CloseChannel(*channel); });
        state.channels.erase(it);
    }
    done.get();
}

void ModLogStore::Shutdown() { State().Stop(); }

#ifdef CMM_UNIT_TESTS
void ModLogStore::SetWriteBarrierForTesting(void* entered, void* resume) {
    g_writeResume.store(static_cast<HANDLE>(resume));
    g_writeEntered.store(static_cast<HANDLE>(entered));
}
#endif

// 结束 cmm 命名空间。
// End the cmm namespace.
}
