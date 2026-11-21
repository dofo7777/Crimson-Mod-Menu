#include "core/cmm_config.h"
#include "core/cmm_log.h"
#include "bridge/cmm_i18n.h"
#include "crimson_mod_menu.hpp"
#include "crimson_mod_menu_version.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace cmm {
namespace {

std::mutex        g_cfg_mutex;
std::wstring      g_cfg_path;
HostConfig        g_cfg{};
std::atomic<bool> g_cfg_dirty{false};
HANDLE            g_wake_event = nullptr;

std::string TrimUtf8(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return std::string(s);
}

bool AsciiCaseInsensitiveEquals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::string WideToUtf8(std::wstring_view w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

bool ParseBoolValue(std::string_view v, bool fallback) {
    const std::string t = TrimUtf8(v);
    if (AsciiCaseInsensitiveEquals(t, "1") ||
        AsciiCaseInsensitiveEquals(t, "true") ||
        AsciiCaseInsensitiveEquals(t, "yes") ||
        AsciiCaseInsensitiveEquals(t, "on")) {
        return true;
    }
    if (AsciiCaseInsensitiveEquals(t, "0") ||
        AsciiCaseInsensitiveEquals(t, "false") ||
        AsciiCaseInsensitiveEquals(t, "no") ||
        AsciiCaseInsensitiveEquals(t, "off")) {
        return false;
    }
    return fallback;
}

std::string SanitizeKeyBinding(std::string_view raw, bool expectGamepad, const char* fallback) {
    const std::string t = TrimUtf8(raw);
    if (t.empty()) return {};
    crimson::Binding b{};
    if (crimson::ParseBinding(t, b) && b.gamepad == expectGamepad) {
        return t;
    }
    return fallback;
}

bool ReadFileBytesAsUtf8(const std::wstring& path, std::string* output) {
    if (!output || path.empty()) return false;
    const HANDLE file = CreateFileW(
        path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || size.QuadPart > 524288) {
        CloseHandle(file);
        return false;
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size.QuadPart));
    std::size_t total = 0;
    bool ok = true;
    while (total < bytes.size()) {
        const DWORD req = static_cast<DWORD>(std::min<std::size_t>(
            bytes.size() - total, std::numeric_limits<DWORD>::max()));
        DWORD read = 0;
        if (!ReadFile(file, bytes.data() + total, req, &read, nullptr) || read == 0) {
            ok = false;
            break;
        }
        total += read;
    }
    CloseHandle(file);
    if (!ok || total != bytes.size()) return false;

    if (bytes.size() >= 2 && bytes[0] == 0xff && bytes[1] == 0xfe) {
        if (((bytes.size() - 2) % sizeof(wchar_t)) != 0) return false;
        const std::size_t count = (bytes.size() - 2) / sizeof(wchar_t);
        std::wstring wide(count, L'\0');
        if (count != 0) std::memcpy(wide.data(), bytes.data() + 2, count * sizeof(wchar_t));
        *output = WideToUtf8(wide);
        return true;
    }

    std::size_t offset = 0;
    if (bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf) {
        offset = 3;
    }
    if (offset == bytes.size()) {
        output->clear();
        return true;
    }

    const char* rawPtr = reinterpret_cast<const char*>(bytes.data() + offset);
    const int rawLen = static_cast<int>(bytes.size() - offset);
    const int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, rawPtr, rawLen, nullptr, 0);
    if (wlen > 0) {
        output->assign(rawPtr, static_cast<std::size_t>(rawLen));
        return true;
    }

    const int acpWlen = MultiByteToWideChar(CP_ACP, 0, rawPtr, rawLen, nullptr, 0);
    if (acpWlen <= 0) return false;
    std::wstring wide(static_cast<std::size_t>(acpWlen), L'\0');
    MultiByteToWideChar(CP_ACP, 0, rawPtr, rawLen, wide.data(), acpWlen);
    *output = WideToUtf8(wide);
    return true;
}

// 保留现有注释、空白行与第三方自定义键值的高保真 INI 文档模型
struct IniLine {
    enum class Kind { Raw, Section, KeyValue };
    Kind        kind = Kind::Raw;
    std::string raw;
    std::string section;
    std::string key;
    std::string value;
};

class IniDocument {
public:
    void Parse(std::string_view text) {
        m_lines.clear();
        std::string currentSection;
        std::size_t cursor = 0;
        while (cursor <= text.size()) {
            const std::size_t next = text.find('\n', cursor);
            const std::size_t end = (next == std::string_view::npos) ? text.size() : next;
            std::string_view lineView = text.substr(cursor, end - cursor);
            if (!lineView.empty() && lineView.back() == '\r') lineView.remove_suffix(1);
            cursor = (next == std::string_view::npos) ? (text.size() + 1) : (next + 1);

            const std::string trimmed = TrimUtf8(lineView);
            if (trimmed.empty() || trimmed[0] == ';' || trimmed[0] == '#') {
                m_lines.push_back({ IniLine::Kind::Raw, std::string(lineView), currentSection, {}, {} });
                continue;
            }
            if (trimmed.front() == '[' && trimmed.back() == ']') {
                currentSection = TrimUtf8(std::string_view(trimmed).substr(1, trimmed.size() - 2));
                m_lines.push_back({ IniLine::Kind::Section, std::string(lineView), currentSection, {}, {} });
                continue;
            }
            const std::size_t eq = trimmed.find('=');
            if (eq == std::string::npos) {
                m_lines.push_back({ IniLine::Kind::Raw, std::string(lineView), currentSection, {}, {} });
                continue;
            }
            IniLine item;
            item.kind = IniLine::Kind::KeyValue;
            item.section = currentSection;
            item.key = TrimUtf8(std::string_view(trimmed).substr(0, eq));
            item.value = TrimUtf8(std::string_view(trimmed).substr(eq + 1));
            m_lines.push_back(std::move(item));
        }
        // 去除末尾因结尾换行产生多余的空 Raw 行
        while (!m_lines.empty() && m_lines.back().kind == IniLine::Kind::Raw && m_lines.back().raw.empty()) {
            m_lines.pop_back();
        }
    }

    bool TryGet(std::string_view section, std::string_view key, std::string* out) const {
        for (const auto& l : m_lines) {
            if (l.kind == IniLine::Kind::KeyValue &&
                AsciiCaseInsensitiveEquals(l.section, section) &&
                AsciiCaseInsensitiveEquals(l.key, key)) {
                if (out) *out = l.value;
                return true;
            }
        }
        return false;
    }

    void Set(std::string_view section, std::string_view key, std::string_view value) {
        std::size_t lastSectionLine = SIZE_MAX;
        for (std::size_t i = 0; i < m_lines.size(); ++i) {
            auto& l = m_lines[i];
            if (l.kind == IniLine::Kind::Section && AsciiCaseInsensitiveEquals(l.section, section)) {
                lastSectionLine = i;
            } else if (l.kind == IniLine::Kind::KeyValue && AsciiCaseInsensitiveEquals(l.section, section)) {
                lastSectionLine = i;
                if (AsciiCaseInsensitiveEquals(l.key, key)) {
                    l.value = std::string(value);
                    return;
                }
            }
        }

        IniLine kv;
        kv.kind = IniLine::Kind::KeyValue;
        kv.section = std::string(section);
        kv.key = std::string(key);
        kv.value = std::string(value);

        if (lastSectionLine != SIZE_MAX) {
            m_lines.insert(m_lines.begin() + static_cast<std::ptrdiff_t>(lastSectionLine + 1), std::move(kv));
            return;
        }

        if (!m_lines.empty() && !(m_lines.back().kind == IniLine::Kind::Raw && m_lines.back().raw.empty())) {
            m_lines.push_back({ IniLine::Kind::Raw, "", {}, {}, {} });
        }
        m_lines.push_back({ IniLine::Kind::Section, "[" + std::string(section) + "]", std::string(section), {}, {} });
        m_lines.push_back(std::move(kv));
    }

    std::string Serialize() const {
        std::string out;
        out.reserve(512);
        for (const auto& l : m_lines) {
            if (l.kind == IniLine::Kind::KeyValue) {
                out += l.key;
                out += '=';
                out += l.value;
            } else if (l.kind == IniLine::Kind::Section) {
                out += '[';
                out += l.section;
                out += ']';
            } else {
                out += l.raw;
            }
            out += "\r\n";
        }
        return out;
    }

private:
    std::vector<IniLine> m_lines;
};

std::string BuildDefaultIniHeader() {
    return
        "; Crimson Mod Menu v" CRIMSON_MOD_MENU_VERSION_STRING " by dofo7777\r\n"
        "; Press F5 (or LB + View on gamepad) in game to open/close the Mod Settings Menu.\r\n"
        "; 在游戏中按 F5（或手柄 LB + View）打开/关闭模组设置菜单。\r\n"
        "; Supported Languages: Auto, zho-cn (简体中文), zho-tw (繁體中文), eng (English),\r\n"
        ";   kor (한국어), jpn (日本語), ger (Deutsch), fre (Français),\r\n"
        ";   spa-es (Español España), spa-mx (Español México), por-br (Português Brasil),\r\n"
        ";   rus (Русский), ita (Italiano), pol (Polski), tur (Türkçe), ara (العربية)\r\n\r\n";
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

void HostConfigStore::InitDefaultPath(HMODULE self_module) {
    std::array<wchar_t, 32768> pathBuf{};
    const DWORD len = GetModuleFileNameW(self_module, pathBuf.data(), static_cast<DWORD>(pathBuf.size()));
    if (len == 0 || len >= pathBuf.size()) return;
    std::wstring base(pathBuf.data(), len);
    if (self_module) {
        const std::size_t dot = base.find_last_of(L'.');
        if (dot != std::wstring::npos) base.resize(dot);
        SetPath(base + L".ini");
    } else {
        const std::size_t sep = base.find_last_of(L"\\/");
        const std::wstring dir = (sep == std::wstring::npos) ? std::wstring{} : base.substr(0, sep + 1);
        SetPath(dir + L"CrimsonModMenu.ini");
    }
}

std::wstring HostConfigStore::GetPath() const {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    return g_cfg_path;
}

void HostConfigStore::SetSaveWakeEvent(HANDLE wake_event) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_wake_event = wake_event;
}

HostConfig HostConfigStore::Load() {
    std::wstring path;
    {
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        path = g_cfg_path;
    }

    HostConfig loaded{};
    std::string iniText;
    if (!path.empty() && ReadFileBytesAsUtf8(path, &iniText)) {
        IniDocument doc;
        doc.Parse(iniText);

        std::string val;
        if (doc.TryGet("Localization", "Language", &val) || doc.TryGet("General", "Language", &val)) {
            if (!val.empty()) {
                loaded.language_override = I18nManager::CanonicalizeLanguageCode(val);
            }
        }
        if (doc.TryGet("Input", "ToggleKey", &val)) {
            loaded.toggle_key = SanitizeKeyBinding(val, false, "Key:0+116");
        }
        if (doc.TryGet("Input", "GamepadToggle", &val)) {
            loaded.gamepad_toggle = SanitizeKeyBinding(val, true, "Pad:288");
        }
        if (doc.TryGet("General", "AutoSave", &val)) {
            loaded.auto_save = ParseBoolValue(val, false);
        }
    } else if (!path.empty()) {
        WriteConfigFile(path, loaded);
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
    g_cfg.language_override = I18nManager::CanonicalizeLanguageCode(lang_code);
}

void HostConfigStore::UpdateToggleKey(const std::string& binding_str) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.toggle_key = SanitizeKeyBinding(binding_str, false, "Key:0+116");
}

void HostConfigStore::UpdateGamepadToggle(const std::string& binding_str) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.gamepad_toggle = SanitizeKeyBinding(binding_str, true, "Pad:288");
}

void HostConfigStore::UpdateAutoSave(bool enabled) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.auto_save = enabled;
}

void HostConfigStore::ResetDefaults() {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg = HostConfig{};
}

HostConfig HostConfigStore::GetSnapshot() const {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    return g_cfg;
}

void HostConfigStore::RequestAsyncSave() {
    g_cfg_dirty.store(true, std::memory_order_release);
    HANDLE wake = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        wake = g_wake_event;
    }
    if (wake) SetEvent(wake);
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
    IniDocument doc;
    std::string existing;
    if (ReadFileBytesAsUtf8(path, &existing) && !existing.empty()) {
        doc.Parse(existing);
    } else {
        doc.Parse(BuildDefaultIniHeader());
    }

    doc.Set("Localization", "Language", cfg.language_override);
    doc.Set("Input", "ToggleKey", cfg.toggle_key);
    doc.Set("Input", "GamepadToggle", cfg.gamepad_toggle);
    doc.Set("General", "AutoSave", cfg.auto_save ? "true" : "false");

    const std::string content = doc.Serialize();
    const std::wstring tempPath = path + L".tmp";
    const HANDLE file = CreateFileW(
        tempPath.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        LogWarn("HostConfigStore: failed to create temp ini (err=%lu)", GetLastError());
        return false;
    }

    std::size_t total = 0;
    bool ok = true;
    while (total < content.size()) {
        const DWORD req = static_cast<DWORD>(std::min<std::size_t>(
            content.size() - total, std::numeric_limits<DWORD>::max()));
        DWORD written = 0;
        if (!WriteFile(file, content.data() + total, req, &written, nullptr) || written == 0) {
            ok = false;
            break;
        }
        total += written;
    }
    if (ok && total == content.size()) ok = FlushFileBuffers(file) != FALSE;
    else ok = false;
    CloseHandle(file);

    if (!ok || !MoveFileExW(tempPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tempPath.c_str());
        LogWarn("HostConfigStore: atomic config replace failed (err=%lu)", GetLastError());
        return false;
    }
    LogInfo("HostConfigStore: saved config (Language=%s, ToggleKey=%s, GamepadToggle=%s, AutoSave=%s)",
            cfg.language_override.c_str(), cfg.toggle_key.c_str(),
            cfg.gamepad_toggle.c_str(), cfg.auto_save ? "true" : "false");
    return true;
}

} // namespace cmm
