#include "core/cmm_config.h"
#include "core/cmm_log.h"

#include <array>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string_view>

namespace cmm {
namespace {

std::mutex        g_cfg_mutex;
std::wstring      g_cfg_path;
HostConfig        g_cfg{};
std::atomic<bool> g_cfg_dirty{false};

std::string Trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return std::string(s);
}

} // namespace

HostConfigStore& HostConfigStore::Instance() {
    static HostConfigStore inst;
    return inst;
}

void HostConfigStore::SetPath(std::wstring path) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg_path = std::move(path);
}

void HostConfigStore::InitDefaultPath() {
    std::array<wchar_t, MAX_PATH> exe_path{};
    const DWORD len = GetModuleFileNameW(nullptr, exe_path.data(), static_cast<DWORD>(exe_path.size()));
    if (len == 0 || len >= exe_path.size()) return;
    const std::filesystem::path p = std::filesystem::path(exe_path.data()).parent_path() / L"CrimsonModMenu.ini";
    SetPath(p.wstring());
}

std::wstring HostConfigStore::GetPath() const {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    return g_cfg_path;
}

HostConfig HostConfigStore::Load() {
    std::wstring path;
    {
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        path = g_cfg_path;
    }
    HostConfig loaded{};
    if (!path.empty()) {
        std::ifstream in(std::filesystem::path(path), std::ios::binary);
        if (in.is_open()) {
            std::string section;
            std::string line;
            while (std::getline(in, line)) {
                const std::string t = Trim(line);
                if (t.empty() || t[0] == ';' || t[0] == '#') continue;
                if (t.front() == '[' && t.back() == ']') {
                    section = Trim(std::string_view(t).substr(1, t.size() - 2));
                    continue;
                }
                const auto eq = t.find('=');
                if (eq == std::string::npos) continue;
                const std::string key = Trim(std::string_view(t).substr(0, eq));
                const std::string val = Trim(std::string_view(t).substr(eq + 1));
                if (section == "General" && key == "Language" && !val.empty()) {
                    loaded.language_override = val;
                }
            }
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        g_cfg = loaded;
        g_cfg_dirty.store(false, std::memory_order_release);
    }
    return loaded;
}

void HostConfigStore::UpdateLanguageOverride(const std::string& lang_code) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.language_override = lang_code.empty() ? "Auto" : lang_code;
}

HostConfig HostConfigStore::GetSnapshot() const {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    return g_cfg;
}

void HostConfigStore::RequestAsyncSave() {
    g_cfg_dirty.store(true, std::memory_order_release);
}

bool HostConfigStore::FlushPendingSave() {
    if (!g_cfg_dirty.exchange(false, std::memory_order_acq_rel)) {
        return true;
    }
    std::wstring path;
    HostConfig snap;
    {
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        path = g_cfg_path;
        snap = g_cfg;
    }
    if (path.empty()) return false;
    const bool ok = WriteConfigFile(path, snap);
    if (!ok) {
        g_cfg_dirty.store(true, std::memory_order_release);
    }
    return ok;
}

bool HostConfigStore::SaveNow() {
    g_cfg_dirty.store(true, std::memory_order_release);
    return FlushPendingSave();
}

bool HostConfigStore::WriteConfigFile(const std::wstring& path, const HostConfig& cfg) {
    const std::filesystem::path target(path);
    const std::filesystem::path temp = target.wstring() + L".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            LogWarn("HostConfigStore: 无法创建临时配置文件");
            return false;
        }
        out << "; Crimson Mod Menu 宿主配置文件\r\n"
            << "[General]\r\n"
            << "Language=" << cfg.language_override << "\r\n";
        out.flush();
        if (!out.good()) return false;
    }
    if (!MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp.c_str());
        LogWarn("HostConfigStore: 原子替换配置文件失败 (err=%lu)", GetLastError());
        return false;
    }
    LogInfo("HostConfigStore: 已保存宿主配置 (Language=%s)", cfg.language_override.c_str());
    return true;
}

} // namespace cmm
