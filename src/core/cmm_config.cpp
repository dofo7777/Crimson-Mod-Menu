// 宿主配置读写：高保真 INI 解析、序列化与原子保存（保留注释、空行和第三方自定义键值）
// Host config I/O: high-fidelity INI parse/serialize with atomic save (preserves comments, blank lines and third-party custom keys)
#include "core/cmm_config.h"
#include "audio/cmm_ui_audio.h"
#include "core/cmm_log.h"
#include "bridge/cmm_i18n.h"
#include "crimson_mod_menu.hpp"
#include "crimson_mod_menu_version.h"
#include "cmm_default_config.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace cmm {
namespace {

// 全局配置状态：互斥锁保护路径与配置快照；dirty 标记待保存；wake_event 用于唤醒保存线程
// Global config state: the mutex guards path and snapshot; dirty marks a pending save; wake_event rouses the saver thread
std::mutex        g_cfg_mutex;
std::wstring      g_cfg_path;
HostConfig        g_cfg{};
std::atomic<GamepadIconStyle> g_gamepad_icon_style{GamepadIconStyle::Xbox};
std::atomic<bool> g_cfg_dirty{false};
HANDLE            g_wake_event = nullptr;

// 去除首尾空白字符（空格、制表符、回车、换行）
// Trim leading and trailing whitespace (space, tab, CR, LF)
std::string TrimUtf8(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.remove_prefix(1);
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.remove_suffix(1);
    }
    return std::string(s);
}

// ASCII 大小写不敏感比较
// ASCII case-insensitive comparison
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

// 宽字符串转 UTF-8（空串直接返回空）
// Convert a wide string to UTF-8 (empty in, empty out)
std::string WideToUtf8(std::wstring_view w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

// 解析布尔配置值：支持 1、true、yes、on 与 0、false、no、off，无法识别时返回 fallback
// Parse a boolean config value (1/true/yes/on, 0/false/no/off); return fallback when unrecognized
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

// 校验按键绑定字符串：必须能解析且手柄标志匹配，否则返回 fallback
// Validate a key-binding string: it must parse and match the expected gamepad flag, otherwise return fallback
std::string SanitizeKeyBinding(std::string_view raw, bool expectGamepad, const char* fallback) {
    const std::string t = TrimUtf8(raw);
    if (t.empty()) return {};
    crimson::Binding b{};
    if (crimson::ParseBinding(t, b, expectGamepad)) {
        return crimson::SerializeBinding(b);
    }
    return fallback;
}

// 读取结果：只有“文件不存在”才允许用模板新建；“存在但读不了”必须保留原文件
// Read result: only "file does not exist" may create it from the template; "exists but unreadable" must leave the file alone
enum class ReadStatus { Ok, NotFound, Failed };

// 读取文件并转换为 UTF-8 字符串：依次尝试 UTF-16LE(BOM)、UTF-8(BOM)、严格 UTF-8、系统 ANSI 代码页
// Read a file and convert it to UTF-8: try UTF-16LE BOM, UTF-8 BOM, strict UTF-8, then the system ANSI code page
ReadStatus ReadFileBytesAsUtf8(const std::wstring& path, std::string* output) {
    if (!output || path.empty()) return ReadStatus::Failed;
    HANDLE file = INVALID_HANDLE_VALUE;
    // 文件被编辑器或杀毒软件独占时短暂重试（只在后台工作线程调用，最多约 200ms）
    // Retry briefly while an editor or AV scanner holds the file exclusively (only called on the worker thread, ~200 ms max)
    for (int attempt = 0;; ++attempt) {
        file = CreateFileW(
            path.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) break;
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return ReadStatus::NotFound;
        if ((err != ERROR_SHARING_VIOLATION && err != ERROR_LOCK_VIOLATION) || attempt >= 4) {
            LogWarn("HostConfigStore: cannot open the existing ini (err=%lu)", err);
            return ReadStatus::Failed;
        }
        Sleep(50);
    }

    LARGE_INTEGER size{};
    // 限制最大 512KB（524288 字节），拒绝异常大的文件
    // Cap the file at 512KB (524288 bytes) to reject abnormally large files
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || size.QuadPart > 524288) {
        CloseHandle(file);
        LogWarn("HostConfigStore: the ini is larger than 512 KB or its size is unknown");
        return ReadStatus::Failed;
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
    if (!ok || total != bytes.size()) {
        LogWarn("HostConfigStore: failed to read the ini");
        return ReadStatus::Failed;
    }

    // FF FE 是 UTF-16 LE 的 BOM
    // FF FE marks a UTF-16 LE BOM
    if (bytes.size() >= 2 && bytes[0] == 0xff && bytes[1] == 0xfe) {
        if (((bytes.size() - 2) % sizeof(wchar_t)) != 0) {
            LogWarn("HostConfigStore: the ini has a UTF-16 BOM but an odd byte count");
            return ReadStatus::Failed;
        }
        const std::size_t count = (bytes.size() - 2) / sizeof(wchar_t);
        std::wstring wide(count, L'\0');
        if (count != 0) std::memcpy(wide.data(), bytes.data() + 2, count * sizeof(wchar_t));
        *output = WideToUtf8(wide);
        return ReadStatus::Ok;
    }

    std::size_t offset = 0;
    // EF BB BF 是 UTF-8 的 BOM，跳过前 3 字节
    // EF BB BF is the UTF-8 BOM; skip the first 3 bytes
    if (bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf) {
        offset = 3;
    }
    if (offset == bytes.size()) {
        output->clear();
        return ReadStatus::Ok;
    }

    const char* rawPtr = reinterpret_cast<const char*>(bytes.data() + offset);
    const int rawLen = static_cast<int>(bytes.size() - offset);
    // 严格校验 UTF-8：合法则原样保留
    // Strictly validate as UTF-8; keep the bytes as-is when valid
    const int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, rawPtr, rawLen, nullptr, 0);
    if (wlen > 0) {
        output->assign(rawPtr, static_cast<std::size_t>(rawLen));
        return ReadStatus::Ok;
    }

    // 不是合法 UTF-8 时，按系统 ANSI 代码页转换
    // Not valid UTF-8: convert via the system ANSI code page instead
    const int acpWlen = MultiByteToWideChar(CP_ACP, 0, rawPtr, rawLen, nullptr, 0);
    if (acpWlen <= 0) {
        LogWarn("HostConfigStore: the ini is neither UTF-8 nor decodable in the ANSI code page");
        return ReadStatus::Failed;
    }
    std::wstring wide(static_cast<std::size_t>(acpWlen), L'\0');
    MultiByteToWideChar(CP_ACP, 0, rawPtr, rawLen, wide.data(), acpWlen);
    *output = WideToUtf8(wide);
    return ReadStatus::Ok;
}

// 高保真 INI 文档模型：保留现有注释、空白行与第三方自定义键值
// High-fidelity INI document model: preserves existing comments, blank lines and third-party custom keys
struct IniLine {
    enum class Kind { Raw, Section, KeyValue };
    Kind        kind = Kind::Raw;
    std::string raw;
    std::string section;
    std::string key;
    std::string value;
    // 值后的行内注释（含前导空白），写盘时原样保留
    // Inline comment after the value (with its leading whitespace), written back verbatim
    std::string comment;
};

// INI 文档：按行建模（Raw、Section、KeyValue 三类），支持解析、查询、更新与序列化
// INI document: line-based model with Raw, Section and KeyValue kinds; supports parse, lookup, update and serialize
class IniDocument {
public:
    // 解析 INI 文本为行模型
    // Parse INI text into the line model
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
            // 空行与以分号、井号开头的注释行原样保留
            // Blank lines and comment lines starting with ; or # are kept verbatim
            if (trimmed.empty() || trimmed[0] == ';' || trimmed[0] == '#') {
                m_lines.push_back({ IniLine::Kind::Raw, std::string(lineView), currentSection, {}, {} });
                continue;
            }
            // [section] 小节头，记录当前小节名
            // [section] header; remembers the current section name
            if (trimmed.front() == '[' && trimmed.back() == ']') {
                currentSection = TrimUtf8(std::string_view(trimmed).substr(1, trimmed.size() - 2));
                m_lines.push_back({ IniLine::Kind::Section, std::string(lineView), currentSection, {}, {} });
                continue;
            }
            // key=value 键值对，按第一个等号切分
            // key=value pair, split at the first '='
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
            // 非引号值中，空白后的 ; 或 # 起始行内注释（如 "ToggleKey=F6 ; 备注"）
            // In an unquoted value, ; or # after whitespace starts an inline comment (e.g. "ToggleKey=F6 ; note")
            if (!item.value.empty() && item.value.front() != '"') {
                for (std::size_t i = 1; i < item.value.size(); ++i) {
                    const char c = item.value[i];
                    const char prev = item.value[i - 1];
                    if ((c == ';' || c == '#') && (prev == ' ' || prev == '\t')) {
                        std::size_t cut = i;
                        while (cut > 0 && (item.value[cut - 1] == ' ' || item.value[cut - 1] == '\t')) --cut;
                        item.comment = item.value.substr(cut);
                        item.value.resize(cut);
                        break;
                    }
                }
            }
            m_lines.push_back(std::move(item));
        }
        // 去除末尾因结尾换行产生多余的空 Raw 行
        // Drop trailing empty Raw lines produced by a final newline
        while (!m_lines.empty() && m_lines.back().kind == IniLine::Kind::Raw && m_lines.back().raw.empty()) {
            m_lines.pop_back();
        }
    }

    // 按小节名加键名查询值（大小写不敏感）
    // Look up a value by section and key (case-insensitive)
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

    // 更新已有键值；键不存在则插到小节末尾，小节不存在则在文件尾追加新小节
    // Upsert a key: update in place, append at the section end when the key is missing, or create a new section at file end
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

    // 序列化为 CRLF 换行的 INI 文本
    // Serialize to INI text with CRLF line endings
    std::string Serialize() const {
        std::string out;
        out.reserve(512);
        for (const auto& l : m_lines) {
            if (l.kind == IniLine::Kind::KeyValue) {
                out += l.key;
                out += '=';
                out += l.value;
                out += l.comment;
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



} // namespace

// 单例访问
// Singleton accessor
HostConfigStore& HostConfigStore::Instance() {
    static HostConfigStore inst;
    return inst;
}

// 设置配置文件路径（加锁）
// Set the config file path (locked)
void HostConfigStore::SetPath(std::wstring path) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg_path = std::move(path);
}

// 由自身模块路径推导默认 INI 路径：传入模块句柄时用同名 .ini，否则用模块目录下的 CrimsonModMenu.ini
// Derive the default INI path from the own module: <module>.ini when a handle is given, else CrimsonModMenu.ini in the module directory
void HostConfigStore::InitDefaultPath(HMODULE self_module) {
    // 32768 字符缓冲，兼容超过 MAX_PATH 的长路径
    // 32768-char buffer, safe for paths longer than MAX_PATH
    std::array<wchar_t, 32768> pathBuf{};
    const DWORD len = GetModuleFileNameW(self_module, pathBuf.data(), static_cast<DWORD>(pathBuf.size()));
    if (len == 0 || len >= pathBuf.size()) return;
    std::wstring base(pathBuf.data(), len);
    if (self_module) {
        // 去掉扩展名，得到 <模块名>.ini
        // Strip the extension to obtain <module>.ini
        const std::size_t dot = base.find_last_of(L'.');
        if (dot != std::wstring::npos) base.resize(dot);
        SetPath(base + L".ini");
    } else {
        // 未传模块句柄：取模块所在目录，使用固定文件名
        // No module handle: use the module's directory with the fixed file name
        const std::size_t sep = base.find_last_of(L"\\/");
        const std::wstring dir = (sep == std::wstring::npos) ? std::wstring{} : base.substr(0, sep + 1);
        SetPath(dir + L"CrimsonModMenu.ini");
    }
}

// 获取当前配置文件路径（加锁）
// Get the current config file path (locked)
std::wstring HostConfigStore::GetPath() const {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    return g_cfg_path;
}

// 设置保存唤醒事件，由后台保存线程等待
// Set the wake event awaited by the background saver thread
void HostConfigStore::SetSaveWakeEvent(HANDLE wake_event) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_wake_event = wake_event;
}

// 加载配置：读取 INI 文件；文件不存在时写入一份默认配置
// Load config: read the INI file; write a default config when the file is missing
HostConfig HostConfigStore::Load() {
    std::wstring path;
    {
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        path = g_cfg_path;
    }

    HostConfig loaded{};
    std::string iniText;
    const ReadStatus status = path.empty() ? ReadStatus::Failed : ReadFileBytesAsUtf8(path, &iniText);
    if (status == ReadStatus::Ok) {
        IniDocument doc;
        doc.Parse(iniText);

        std::string val;
        // 读取 [Localization] 下的 Language 键
        // Read the Language key under [Localization]
        if (doc.TryGet("Localization", "Language", &val)) {
            if (!val.empty()) {
                loaded.language_override = I18nManager::CanonicalizeLanguageCode(val);
            }
        }
        if (doc.TryGet("Input", "ToggleKey", &val)) {
            loaded.toggle_key = SanitizeKeyBinding(val, false, "F5");
        }
        if (doc.TryGet("Input", "GamepadToggle", &val)) {
            loaded.gamepad_toggle = SanitizeKeyBinding(val, true, "Back,LeftShoulder");
        }
        if (doc.TryGet("Input", "GamepadIconStyle", &val)) {
            loaded.gamepad_icon_style = AsciiCaseInsensitiveEquals(TrimUtf8(val), "PlayStation")
                ? GamepadIconStyle::PlayStation : GamepadIconStyle::Xbox;
        }
        if (doc.TryGet("Input", "ForceGamepadUI", &val)) {
            loaded.force_gamepad_ui = ParseBoolValue(val, false);
        }
        if (doc.TryGet("Input", "ForceVirtualKeyboard", &val)) {
            loaded.force_virtual_keyboard = ParseBoolValue(val, false);
        }
        if (doc.TryGet("Input", "VirtualGamepadOverlay", &val)) {
            loaded.virtual_gamepad_overlay = ParseBoolValue(val, false);
        }
        if (doc.TryGet("General", "AutoSave", &val)) {
            loaded.auto_save = ParseBoolValue(val, false);
        }
        if (doc.TryGet("Audio", "Volume", &val)) {
            unsigned percent = 100;
            const auto parsed = std::from_chars(val.data(), val.data() + val.size(), percent);
            if (parsed.ec == std::errc{} && parsed.ptr == val.data() + val.size() && percent <= 100)
                loaded.ui_sound_volume = percent;
        }
        if (doc.TryGet("Safety", "CallbackTimeoutMs", &val)) {
            std::uint32_t timeout = 0;
            const auto parsed = std::from_chars(val.data(), val.data() + val.size(), timeout);
            if (parsed.ec == std::errc{} && parsed.ptr == val.data() + val.size() &&
                (timeout == 0 || (timeout >= kMinCallbackTimeoutMs && timeout <= kMaxCallbackTimeoutMs))) {
                loaded.callback_timeout_ms = timeout;
            }
        }
    } else if (status == ReadStatus::NotFound) {
        // 文件不存在：落盘一份默认配置
        // File missing: persist a default config
        WriteConfigFile(path, loaded);
    } else if (!path.empty()) {
        // 文件存在但读不了：只在内存中使用默认值，不覆盖用户文件
        // File exists but cannot be read: use defaults in memory only and never overwrite the user's file
        LogWarn("HostConfigStore: using default settings; the existing ini was left unchanged");
    }

    {
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        g_cfg = loaded;
        audio::SetVolume(loaded.ui_sound_volume * 0.01f);
        SetCallbackTimeoutMs(loaded.callback_timeout_ms);
        g_gamepad_icon_style.store(loaded.gamepad_icon_style, std::memory_order_relaxed);
        g_cfg_dirty.store(false, std::memory_order_release);
    }
    return loaded;
}

// 更新语言覆盖（语言码会被规范化）
// Update the language override (the code is canonicalized)
void HostConfigStore::UpdateLanguageOverride(const std::string& lang_code) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.language_override = I18nManager::CanonicalizeLanguageCode(lang_code);
}

// 更新键盘开关菜单按键（非法绑定回退为 F5）。
// Update the keyboard menu-toggle binding (invalid input falls back to F5).
void HostConfigStore::UpdateToggleKey(const std::string& binding_str) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.toggle_key = SanitizeKeyBinding(binding_str, false, "F5");
}

// 更新手柄开关菜单按键（非法绑定回退为默认手柄组合键 Back,LeftShoulder）
// Update the gamepad menu-toggle binding (invalid input falls back to the default pad combo Back,LeftShoulder)
void HostConfigStore::UpdateGamepadToggle(const std::string& binding_str) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.gamepad_toggle = SanitizeKeyBinding(binding_str, true, "Back,LeftShoulder");
}

// 同步持久化配置与绘制快照；非法枚举值安全回退为 Xbox。
// Synchronize persisted configuration and the rendering snapshot; invalid enum values fall back to Xbox.
void HostConfigStore::UpdateGamepadIconStyle(GamepadIconStyle style) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.gamepad_icon_style = style == GamepadIconStyle::PlayStation ? style : GamepadIconStyle::Xbox;
    g_gamepad_icon_style.store(g_cfg.gamepad_icon_style, std::memory_order_relaxed);
}

GamepadIconStyle HostConfigStore::GetGamepadIconStyle() const noexcept {
    return g_gamepad_icon_style.load(std::memory_order_relaxed);
}

// 更新自动保存开关
// Update the auto-save flag
void HostConfigStore::UpdateAutoSave(bool enabled) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.auto_save = enabled;
}

// 更新强制手柄 UI 开关
// Update the force gamepad UI flag
void HostConfigStore::UpdateForceGamepadUi(bool enabled) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.force_gamepad_ui = enabled;
}

void HostConfigStore::UpdateForceVirtualKeyboard(bool enabled) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.force_virtual_keyboard = enabled;
}

void HostConfigStore::UpdateUiSoundVolume(unsigned percent) {
    if (percent > 100) return;
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.ui_sound_volume = percent;
    audio::SetVolume(percent * 0.01f);
}

// 更新虚拟手柄测试面板开关
// Update the virtual gamepad overlay flag
void HostConfigStore::UpdateVirtualGamepadOverlay(bool enabled) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.virtual_gamepad_overlay = enabled;
}

// 配置重置为默认值
// Reset the config to defaults
void HostConfigStore::ResetDefaults() {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg = HostConfig{};
    audio::SetVolume(g_cfg.ui_sound_volume * 0.01f);
    SetCallbackTimeoutMs(g_cfg.callback_timeout_ms);
    g_gamepad_icon_style.store(g_cfg.gamepad_icon_style, std::memory_order_relaxed);
}

// 获取当前配置快照（加锁）
// Get a snapshot of the current config (locked)
HostConfig HostConfigStore::GetSnapshot() const {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    return g_cfg;
}

// 标记脏数据并唤醒保存线程，由后台异步落盘
// Mark dirty and wake the saver thread so the save happens asynchronously in the background
void HostConfigStore::RequestAsyncSave() {
    g_cfg_dirty.store(true, std::memory_order_release);
    HANDLE wake = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        wake = g_wake_event;
    }
    if (wake) SetEvent(wake);
}

// 如有待保存数据则立即写盘；写失败会重新标记为脏
// Flush the pending save to disk now; re-mark dirty when the write fails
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

// 立即同步保存：先标脏再冲刷
// Save synchronously right now: mark dirty, then flush
bool HostConfigStore::SaveNow() {
    g_cfg_dirty.store(true, std::memory_order_release);
    return FlushPendingSave();
}

// 原子写盘：在已有文件基础上更新已知键，先写 .tmp 再用 MoveFileEx 替换，保留未知键与注释
// Atomic write: update known keys on top of the existing file, write .tmp first, then MoveFileEx-replace; unknown keys and comments survive
bool HostConfigStore::WriteConfigFile(const std::wstring& path, const HostConfig& cfg) {
    IniDocument doc;
    std::string existing;
    // 已有文件则在其基础上更新；否则从编译期默认配置模板初始化
    // Update on top of the existing file when present; otherwise start from the compiled default config template
    // 文件存在但读不了时放弃保存（脏标记保留，下次再试），避免用模板覆盖用户注释与第三方键
    // When the file exists but cannot be read, skip the save (the dirty flag stays for a retry) instead of overwriting the user's comments and third-party keys with the template
    const ReadStatus status = ReadFileBytesAsUtf8(path, &existing);
    if (status == ReadStatus::Failed) {
        LogWarn("HostConfigStore: save skipped; the existing ini could not be read");
        return false;
    }
    if (status == ReadStatus::Ok && !existing.empty()) {
        doc.Parse(existing);
    } else {
        doc.Parse(reinterpret_cast<const char*>(cmm_generated::kDefaultConfig));
    }

    // 只更新宿主自己管理的键，文件中其余内容保持原样
    // Only the host-owned keys are updated; everything else in the file is left untouched
    doc.Set("Localization", "Language", cfg.language_override);
    doc.Set("Audio", "Volume", std::to_string(cfg.ui_sound_volume));
    doc.Set("Input", "ToggleKey", cfg.toggle_key);
    doc.Set("Input", "GamepadToggle", cfg.gamepad_toggle);
    doc.Set("Input", "ForceGamepadUI", cfg.force_gamepad_ui ? "true" : "false");
    doc.Set("Input", "GamepadIconStyle", cfg.gamepad_icon_style == GamepadIconStyle::PlayStation ? "PlayStation" : "Xbox");
    doc.Set("Input", "ForceVirtualKeyboard", cfg.force_virtual_keyboard ? "true" : "false");
    doc.Set("Input", "VirtualGamepadOverlay", cfg.virtual_gamepad_overlay ? "true" : "false");
    doc.Set("General", "AutoSave", cfg.auto_save ? "true" : "false");
    doc.Set("Safety", "CallbackTimeoutMs", std::to_string(cfg.callback_timeout_ms));

    const std::string content = doc.Serialize();
    // 先写入同目录的 .tmp 临时文件
    // Write to a .tmp file in the same directory first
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

    // 写成功后用 MoveFileEx 原子替换正式文件；失败则删除临时文件
    // On success, atomically replace the real file via MoveFileEx; delete the temp file on failure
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
