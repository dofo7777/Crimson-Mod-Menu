#include "cmm_system_fonts.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>

namespace cmm {
namespace {
std::mutex g_catalogMutex;
BackgroundTask<SystemFontCatalog> g_catalog;

struct FontFile {
    std::filesystem::path path;
    unsigned faceIndex;
    bool regular;
};
using FontIndex = std::map<std::wstring, FontFile, std::less<>>;

std::vector<std::uint8_t> ReadFont(const std::filesystem::path& path) {
    constexpr std::uintmax_t maxBytes = 128ull * 1024 * 1024;
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error || !size || size > maxBytes) return {};
    std::ifstream file(path, std::ios::binary);
    if (!file) return {};
    std::vector<std::uint8_t> bytes(static_cast<size_t>(size));
    if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) return {};
    return bytes;
}

void AddDirectory(FontIndex& index, const std::filesystem::path& directory) {
    std::error_code error;
    std::vector<std::filesystem::path> files;
    for (std::filesystem::directory_iterator it(directory, std::filesystem::directory_options::skip_permission_denied, error), end;
         it != end && !error && files.size() < 8192; it.increment(error)) {
        const auto path = it->path();
        const auto ext = path.extension().wstring();
        if (_wcsicmp(ext.c_str(), L".ttf") == 0 || _wcsicmp(ext.c_str(), L".otf") == 0 ||
            _wcsicmp(ext.c_str(), L".ttc") == 0 || _wcsicmp(ext.c_str(), L".otc") == 0) files.push_back(path);
    }
    std::sort(files.begin(), files.end());
    for (const auto& file : files) {
        for (auto& face : rendering::NativeFont::Describe(ReadFont(file))) {
            auto [position, inserted] = index.try_emplace(std::move(face.family), FontFile{file, face.faceIndex, face.regular});
            if (!inserted && face.regular && !position->second.regular)
                position->second = {file, face.faceIndex, face.regular};
        }
    }
}

// 字体目录状态：替代原来的函数静态。显式互斥量让渲染路径可以用 try_lock 而不阻塞在后台扫描上；
// 函数静态初始化会让第一个调用的渲染线程一直等到后台扫描结束。
// Catalog state: replaces the former function-local static. An explicit mutex lets the render path try_lock
// instead of blocking on a background scan; a function-local static would make the first render-thread caller
// wait until the background scan finishes.
std::mutex g_fontIndexMutex;
FontIndex g_fontIndex;
bool g_fontIndexReady = false;

// 执行目录扫描并发布不可变结果；调用方必须持有 g_fontIndexMutex。
// Runs the directory scan and publishes the immutable result; the caller must hold g_fontIndexMutex.
void ScanInstalledFonts() {
    if (g_fontIndexReady) return;
    FontIndex index;
    wchar_t windows[MAX_PATH]{};
    const auto size = GetWindowsDirectoryW(windows, MAX_PATH);
    if (size && size < MAX_PATH) AddDirectory(index, std::filesystem::path(windows) / L"Fonts");
    PWSTR local = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &local))) {
        std::filesystem::path path(local);
        CoTaskMemFree(local);
        AddDirectory(index, path / L"Microsoft" / L"Windows" / L"Fonts");
    }
    g_fontIndex = std::move(index);
    g_fontIndexReady = true;
}

SystemFontCatalog EnumerateFonts() {
    std::lock_guard<std::mutex> lock(g_fontIndexMutex);
    ScanInstalledFonts();
    SystemFontCatalog families;
    families.reserve(g_fontIndex.size());
    for (const auto& entry : g_fontIndex) families.push_back(entry.first);
    return families;
}
}

void InitializeSystemFonts() {
    std::unique_lock lock(g_catalogMutex, std::try_to_lock);
    if (!lock.owns_lock() || g_catalog) return;
    g_catalog = SubmitBackgroundTask<SystemFontCatalog>(BackgroundLane::FontCatalog, BackgroundApartment::Mta, EnumerateFonts);
}

BackgroundTask<SystemFontCatalog> GetSystemFontCatalog() {
    std::unique_lock lock(g_catalogMutex, std::try_to_lock);
    return lock.owns_lock() ? g_catalog : BackgroundTask<SystemFontCatalog>{};
}

std::unique_ptr<rendering::NativeFont> OpenInstalledFont(std::wstring_view family) {
    // 保持阻塞式惰性扫描语义：后台任务与测试调用方照旧可以在首次使用时同步完成扫描。
    // Keeps the blocking lazy-scan semantics: background jobs and tests can still complete the scan
    // synchronously on first use.
    std::lock_guard<std::mutex> lock(g_fontIndexMutex);
    ScanInstalledFonts();
    const auto found = family.empty() ? g_fontIndex.begin() : g_fontIndex.find(family);
    if (found == g_fontIndex.end()) return {};
    return rendering::NativeFont::Open(ReadFont(found->second.path), found->second.faceIndex);
}

bool SystemFontCatalogReady() {
    std::lock_guard<std::mutex> lock(g_fontIndexMutex);
    return g_fontIndexReady;
}

std::unique_ptr<rendering::NativeFont> TryOpenInstalledFont(std::wstring_view family) {
    // 渲染线程调用：扫描进行中或目录尚未就绪时立即返回空，绝不阻塞等待后台任务。
    // Called from the render thread: returns null immediately while a scan is in progress or the catalog is not
    // ready yet, and never blocks waiting on the background job.
    std::unique_lock<std::mutex> lock(g_fontIndexMutex, std::try_to_lock);
    if (!lock.owns_lock() || !g_fontIndexReady) return {};
    const auto found = family.empty() ? g_fontIndex.begin() : g_fontIndex.find(family);
    if (found == g_fontIndex.end()) return {};
    return rendering::NativeFont::Open(ReadFont(found->second.path), found->second.faceIndex);
}
}
