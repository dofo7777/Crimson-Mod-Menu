#include "cmm_log_export.h"
#include "cmm_log.h"
#include "cmm_mod_log.h"

#include <miniz.h>
#include <algorithm>
#include <cwchar>
#include <string>

namespace cmm {
namespace {

namespace fs = std::filesystem;

struct File {
    HANDLE handle = INVALID_HANDLE_VALUE;
    ~File() { Close(); }
    explicit operator bool() const { return handle != INVALID_HANDLE_VALUE; }
    bool Close() {
        if (!*this) return true;
        const bool closed = CloseHandle(handle) != FALSE;
        handle = INVALID_HANDLE_VALUE;
        return closed;
    }
};

struct TempArchive {
    fs::path path;
    File file;
    mz_zip_archive zip{};
    bool owned = false;
    ~TempArchive() {
        mz_zip_writer_end(&zip);
        file.Close();
        if (owned) DeleteFileW(path.c_str());
    }
};

bool Seek(HANDLE file, mz_uint64 offset) {
    LARGE_INTEGER position{};
    position.QuadPart = static_cast<LONGLONG>(offset);
    return SetFilePointerEx(file, position, nullptr, FILE_BEGIN) != FALSE;
}

size_t WriteZip(void* context, mz_uint64 offset, const void* data, size_t size) {
    const HANDLE file = static_cast<TempArchive*>(context)->file.handle;
    DWORD written = 0;
    if (size > MAXDWORD || !Seek(file, offset) ||
        !WriteFile(file, data, static_cast<DWORD>(size), &written, nullptr))
        return 0;
    return written;
}

struct LogReader {
    HANDLE file;
    mz_uint64 length;
    bool failed = false;
};

size_t ReadLog(void* context, mz_uint64 offset, void* data, size_t size) {
    auto& reader = *static_cast<LogReader*>(context);
    // Snapshot the file length at open. A logger may keep appending during the export.
    if (offset >= reader.length) return 0;
    const auto wanted = static_cast<DWORD>(std::min<mz_uint64>({size, reader.length - offset, MAXDWORD}));
    DWORD read = 0;
    if (!Seek(reader.file, offset) || !ReadFile(reader.file, data, wanted, &read, nullptr) || read != wanted) {
        reader.failed = true;
        return 0;
    }
    return read;
}

bool IsSupportFile(const fs::path& path) {
    const auto extension = path.extension();
    for (const auto* supported : {L".ini", L".log", L".logs", L".dmp"}) {
        if (_wcsicmp(extension.c_str(), supported) == 0) return true;
    }
    return false;
}

enum class AddResult { Added, Vanished, Failed };

AddResult AddSupportFile(mz_zip_archive& zip, const fs::path& path, const std::u8string& name) {
    File source{CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr)};
    BY_HANDLE_FILE_INFORMATION info{};
    if (!source) {
        const DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? AddResult::Vanished : AddResult::Failed;
    }
    if (!GetFileInformationByHandle(source.handle, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
        return AddResult::Failed;

    LogReader reader{source.handle, (static_cast<mz_uint64>(info.nFileSizeHigh) << 32) | info.nFileSizeLow};
    constexpr mz_uint flags = MZ_BEST_SPEED | MZ_ZIP_FLAG_WRITE_HEADER_SET_SIZE;
    const bool added = mz_zip_writer_add_read_buf_callback(&zip, reinterpret_cast<const char*>(name.c_str()),
        ReadLog, &reader, reader.length, nullptr, nullptr, 0, flags, nullptr, 0, nullptr, 0) && !reader.failed;
    return added ? AddResult::Added : AddResult::Failed;
}

} // namespace

LogExportResult WriteLogArchive(const fs::path& root, const fs::path& destination) {
    try {
        const DWORD rootAttributes = GetFileAttributesW(root.c_str());
        if (rootAttributes == INVALID_FILE_ATTRIBUTES) {
            const auto error = GetLastError();
            return error == ERROR_PATH_NOT_FOUND || error == ERROR_FILE_NOT_FOUND
                ? LogExportResult::Empty : LogExportResult::Failed;
        }
        if (!(rootAttributes & FILE_ATTRIBUTE_DIRECTORY) || (rootAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            return LogExportResult::Failed;

        TempArchive temp{destination};
        temp.path += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
        for (auto it = fs::recursive_directory_iterator(root); it != fs::recursive_directory_iterator(); ++it) {
            const auto& path = it->path();
            const DWORD attributes = GetFileAttributesW(path.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES) {
                const DWORD err = GetLastError();
                // 并发轮转可能刚删除旧日志，跳过已消失的文件而非中止整个归档。
                // Concurrent rotation may have just pruned an old log; skip vanished files instead of failing the archive.
                if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) continue;
                return LogExportResult::Failed;
            }
            if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                it.disable_recursion_pending();
                continue;
            }
            if ((attributes & FILE_ATTRIBUTE_DIRECTORY) || !IsSupportFile(path))
                continue;

            if (!temp.owned) {
                temp.file.handle = CreateFileW(temp.path.c_str(), GENERIC_WRITE, 0,
                    nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (!temp.file) return LogExportResult::Failed;
                temp.owned = true;
                temp.zip.m_pWrite = WriteZip;
                temp.zip.m_pIO_opaque = &temp;
                if (!mz_zip_writer_init_v2(&temp.zip, 0, MZ_ZIP_FLAG_WRITE_ZIP64)) return LogExportResult::Failed;
            }

            if (AddSupportFile(temp.zip, path, path.lexically_relative(root).generic_u8string()) == AddResult::Failed)
                return LogExportResult::Failed;
        }
        if (!temp.owned || !mz_zip_reader_get_num_files(&temp.zip)) return LogExportResult::Empty;
        if (!mz_zip_writer_finalize_archive(&temp.zip) || !FlushFileBuffers(temp.file.handle) ||
            !temp.file.Close() || !MoveFileW(temp.path.c_str(), destination.c_str()))
            return LogExportResult::Failed;
        temp.owned = false;
        return LogExportResult::Saved;
    } catch (...) {
        return LogExportResult::Failed;
    }
}

LogExportResult ExportSupportLogs(HMODULE module) {
    // 导出前先同步刷盘宿主日志与全部模组托管日志，确保最新记录进入压缩包。
    // Flush host logs and all managed mod logs before archiving so the newest entries are included.
    FlushLog();
    ModLogStore::Instance().FlushAll();
    // 导出时唤醒模块写线程，避免档案漏掉最近的加载记录
    // Wake the module writer during export so the archive includes the latest load records
    ModuleInventoryTick();

    SYSTEMTIME utc{};
    GetSystemTime(&utc);
    wchar_t name[64]{};
    std::swprintf(name, std::size(name), L"cmm-logs-export-%04u%02u%02u-%02u%02u%02uZ.zip",
        utc.wYear, utc.wMonth, utc.wDay, utc.wHour, utc.wMinute, utc.wSecond);

    std::wstring buffer(32768, L'\0');
    const DWORD pathLength = GetModuleFileNameW(module, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (pathLength == 0 || pathLength >= buffer.size()) return LogExportResult::Failed;
    auto root = fs::path(buffer.substr(0, pathLength));
    root.replace_extension();

    const DWORD profileLength = GetEnvironmentVariableW(L"USERPROFILE", buffer.data(), static_cast<DWORD>(buffer.size()));
    if (profileLength == 0 || profileLength >= buffer.size()) return LogExportResult::Failed;
    const auto desktop = fs::path(buffer.substr(0, profileLength)) / L"Desktop";
    if (!desktop.is_absolute()) return LogExportResult::Failed;
    return WriteLogArchive(root, desktop / name);
}

}
