// 宿主配置读写：高保真 INI 解析、序列化与原子保存（保留注释、空行和第三方自定义键值）
// Host config I/O: high-fidelity INI parse/serialize with atomic save (preserves comments, blank lines and third-party custom keys)
#include "core/cmm_config.h"
#include "audio/cmm_ui_audio.h"
#include "core/cmm_log.h"
#include "core/cmm_diagnostics.h"
#include "mod_discovery/cmm_registry.h"
#include "mod_discovery/cmm_mod_persistence.h"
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
#include <optional>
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
bool              g_mod_choices_loaded = false;
std::mutex g_writer;
std::optional<HostConfig> g_committed_menu, g_queued_menu;
std::uint64_t g_edit_revision{}, g_queued_revision{}, g_request{};
std::atomic<bool> g_menu_failed{};
std::atomic<MenuSaveResult> g_menu_result{MenuSaveResult::None};
std::atomic<std::uint64_t> g_radial_revision{1};
std::atomic<GamepadIconStyle> g_gamepad_icon_style{GamepadIconStyle::Xbox};
std::atomic<bool> g_native_playstation_input{false};
// 紧凑性能叠加层的实时快照：渲染线程逐帧读取这些原子量，不触碰配置锁。
// Live compact overlay snapshot: the render thread reads these atomics every frame and never touches the config lock.
std::atomic<bool>     g_compact_overlay_enabled{false};
std::atomic<unsigned> g_compact_overlay_opacity{62};
std::atomic<unsigned> g_compact_overlay_rgb{0x000000u};
std::atomic<unsigned> g_compact_overlay_corner{0};
std::atomic<bool> g_cfg_dirty{false};
std::atomic<bool> g_toasts_enabled{true};
HANDLE            g_wake_event = nullptr;

// 收藏身份按十六进制编码，保持大小写和任意 UTF-8 名称，并避免 INI 分隔符冲突。
// Hexadecimal favorite identities preserve case and arbitrary UTF-8 names while avoiding INI separator collisions.
bool ValidRadialEntry(const RadialEntry& entry) {
    if (entry.mod_id.empty() || entry.tab_key.empty() != entry.item_key.empty()) return false;
    for (const auto* value : {&entry.mod_id, &entry.tab_key, &entry.item_key}) {
        if (value->size() > 1024) return false;
        for (const unsigned char ch : *value) if (ch < 32 || ch == 127) return false;
    }
    return true;
}

std::string EncodeRadialEntry(const RadialEntry& entry) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    for (const auto* value : {&entry.mod_id, &entry.tab_key, &entry.item_key}) {
        if (value != &entry.mod_id) result += '.';
        for (const unsigned char ch : *value) { result += digits[ch >> 4]; result += digits[ch & 15]; }
    }
    return result;
}

bool DecodeRadialEntry(const std::string& encoded, RadialEntry& entry) {
    const auto digit = [](char ch) { return ch >= '0' && ch <= '9' ? ch - '0' :
        ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1; };
    std::size_t start = 0;
    for (auto* value : {&entry.mod_id, &entry.tab_key, &entry.item_key}) {
        value->clear();
        const auto dot = encoded.find('.', start);
        if ((value != &entry.item_key) != (dot != std::string::npos)) return false;
        const auto end = dot == std::string::npos ? encoded.size() : dot;
        if ((end - start) % 2 || end - start > 2048) return false;
        for (auto i = start; i < end; i += 2) {
            const int high = digit(encoded[i]), low = digit(encoded[i + 1]);
            if (high < 0 || low < 0) return false;
            *value += static_cast<char>((high << 4) | low);
        }
        start = end + 1;
    }
    return ValidRadialEntry(entry);
}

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

// 解析六位 RGB 颜色配置值，允许前导 # 或 0x；长度或字符非法时返回 false
// Parse a six-digit RGB colour value with an optional leading # or 0x; returns false on a bad length or character
bool ParseRgbHexValue(std::string_view v, unsigned* out) {
    if (!out) return false;
    std::string t = TrimUtf8(v);
    if (!t.empty() && t.front() == '#') t.erase(0, 1);
    if (t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) t.erase(0, 2);
    if (t.size() != 6) return false;
    unsigned value = 0;
    for (const char c : t) {
        unsigned digit = 0;
        if (c >= '0' && c <= '9') digit = static_cast<unsigned>(c - '0');
        else if (c >= 'a' && c <= 'f') digit = static_cast<unsigned>(c - 'a') + 10u;
        else if (c >= 'A' && c <= 'F') digit = static_cast<unsigned>(c - 'A') + 10u;
        else return false;
        value = value * 16u + digit;
    }
    *out = value;
    return true;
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

// 宿主配置文件上限 512KB（524288 字节），拒绝异常大的文件
// Host config file cap of 512 KB (524288 bytes) to reject abnormally large files
constexpr std::uint64_t kMaxHostConfigBytes = 524288;

// 拆分未加引号值的行内注释（空白后的 ; 或 #）；无前导空白的分号属于值本身
// Split an inline comment (; or # after whitespace) from an unquoted value; a semicolon without leading whitespace stays in the value
void SplitInlineComment(std::string_view raw, std::string* value, std::string* comment) {
    std::string trimmed = TrimUtf8(raw);
    std::string trailing;
    if (!trimmed.empty() && trimmed.front() != '"') {
        for (std::size_t i = 1; i < trimmed.size(); ++i) {
            const char c = trimmed[i];
            const char prev = trimmed[i - 1];
            if ((c == ';' || c == '#') && (prev == ' ' || prev == '\t')) {
                std::size_t cut = i;
                while (cut > 0 && (trimmed[cut - 1] == ' ' || trimmed[cut - 1] == '\t')) --cut;
                trailing = trimmed.substr(cut);
                trimmed.resize(cut);
                break;
            }
        }
    }
    if (value) *value = std::move(trimmed);
    if (comment) *comment = std::move(trailing);
}

// 托管 INI 文档句柄的 RAII 守卫，离开作用域自动调用 ModIniRelease
// RAII guard for a managed INI document handle that calls ModIniRelease on scope exit
struct ScopedIniHandle {
    CrimsonIniHandle value = 0;
    explicit ScopedIniHandle(CrimsonIniHandle handle = 0) : value(handle) {}
    ~ScopedIniHandle() { if (value) ModIniRelease(value); }
    ScopedIniHandle(const ScopedIniHandle&) = delete;
    ScopedIniHandle& operator=(const ScopedIniHandle&) = delete;
};

// 从托管 INI 文档读取原始键值（保留行内注释）
// Read a raw key value from a managed INI document (preserving any inline comment)
bool TryGetRawIniValue(CrimsonIniHandle doc, const char* section, const char* key, std::string* out) {
    if (!doc) return false;
    const std::int64_t needed = ModIniGet(doc, section, key, nullptr, 0);
    if (needed <= 0) return false;
    std::string buf(static_cast<std::size_t>(needed), '\0');
    const std::int64_t written = ModIniGet(doc, section, key, buf.data(), static_cast<std::uint32_t>(buf.size()));
    if (written <= 0) return false;
    if (!buf.empty() && buf.back() == '\0') buf.pop_back();
    if (out) *out = std::move(buf);
    return true;
}

// 从托管 INI 文档读取去掉行内注释后的键值
// Read a key value from a managed INI document with any inline comment stripped
bool TryGetConfigValue(CrimsonIniHandle doc, const char* section, const char* key, std::string* out) {
    std::string raw;
    if (!TryGetRawIniValue(doc, section, key, &raw)) return false;
    SplitInlineComment(raw, out, nullptr);
    return true;
}

// 更新托管 INI 文档键值，保留原有行内注释
// Update a key value in a managed INI document while preserving any existing inline comment
void SetConfigValue(CrimsonIniHandle doc, const char* section, const char* key, std::string_view value) {
    std::string existingRaw;
    std::string comment;
    if (TryGetRawIniValue(doc, section, key, &existingRaw)) {
        SplitInlineComment(existingRaw, nullptr, &comment);
    }
    std::string combined(value);
    combined += comment;
    ModIniSet(doc, section, key, combined.c_str());
}

// 经 ModIniVisit 按出现顺序收集某小节的全部键值
// Collect every key and value of a section in file order via ModIniVisit
std::vector<std::pair<std::string, std::string>> CollectSectionEntries(CrimsonIniHandle doc, std::string_view section) {
    struct Context {
        std::string_view target;
        std::vector<std::pair<std::string, std::string>> entries;
    } ctx{section, {}};
    ModIniVisit(doc, [](const char* sec, const char* key, const char* val, void* rawCtx) {
        auto* c = static_cast<Context*>(rawCtx);
        if (!sec || !key || !val || !AsciiCaseInsensitiveEquals(sec, c->target)) return;
        std::string clean;
        SplitInlineComment(val, &clean, nullptr);
        c->entries.emplace_back(key, std::move(clean));
    }, &ctx);
    return ctx.entries;
}

// 读取启停选择，供启动查询与完整配置加载共用。
// Read enable choices for both startup queries and the full configuration load.
auto ReadModChoices(CrimsonIniHandle doc) {
    decltype(g_cfg.mod_enabled) choices;
    for (const auto& [key, value] : CollectSectionEntries(doc, "Mods")) {
        if (!key.empty()) choices[key] = ParseBoolValue(value, true);
    }
    return choices;
}

// 调用方持有配置锁，由首个查询发布启停选择，无需等待渲染线程或写入默认配置。
// With the configuration lock held, publish enable choices on first use without a render dispatch or writing defaults.
void EnsureModChoicesLocked() {
    if (g_mod_choices_loaded) return;
    const auto path = g_cfg_path.empty() ? ModPersistenceStore::Instance().PathFor("CrimsonModMenu") : g_cfg_path;
    std::string text;
    if (!path.empty() && ModIniReadFileUtf8(path, kMaxHostConfigBytes, true, &text) == ModIniReadStatus::Ok) {
        const ScopedIniHandle doc(ModIniParse(text.data(), static_cast<std::uint32_t>(text.size())));
        if (doc.value) g_cfg.mod_enabled = ReadModChoices(doc.value);
    }
    g_mod_choices_loaded = true;
}

// 将托管 INI 文档序列化为完整 UTF-8 文本
// Serialize a managed INI document into complete UTF-8 text
bool CopyIniDocumentText(CrimsonIniHandle doc, std::string* out) {
    if (!doc || !out) return false;
    const std::int64_t needed = ModIniCopyText(doc, nullptr, 0);
    if (needed <= 0) return false;
    out->assign(static_cast<std::size_t>(needed), '\0');
    const std::int64_t written = ModIniCopyText(doc, out->data(), static_cast<std::uint32_t>(out->size()));
    if (written <= 0) return false;
    if (!out->empty() && out->back() == '\0') out->pop_back();
    return true;
}
// 按配置路径派生的跨进程命名互斥锁守卫：把“重读-合并-替换”纳入同一个写事务，避免多写者丢失更新。
// Guard for a cross-process named mutex derived from the config path: it folds the re-read/merge/replace sequence into one write transaction so concurrent writers cannot lose updates.
class ScopedConfigWriteMutex {
public:
    explicit ScopedConfigWriteMutex(const std::wstring& path) {
        // 路径先转小写再哈希，保证大小写不同的同一路径映射到同一个互斥锁。
        // Lowercase the path before hashing so the same path with different casing maps to one mutex.
        std::wstring lowered = path;
        if (!lowered.empty()) CharLowerBuffW(lowered.data(), static_cast<DWORD>(lowered.size()));
        std::uint64_t hash = 14695981039346656037ull;
        for (const wchar_t c : lowered) {
            hash ^= static_cast<std::uint64_t>(c);
            hash *= 1099511628211ull;
        }
        const std::wstring name = L"Local\\CrimsonModMenuCfg-" + std::to_wstring(hash);
        handle_ = CreateMutexW(nullptr, FALSE, name.c_str());
        if (handle_) {
            const DWORD wait = WaitForSingleObject(handle_, 5000);
            owned_ = (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED);
        }
    }
    ~ScopedConfigWriteMutex() {
        if (owned_) ReleaseMutex(handle_);
        if (handle_) CloseHandle(handle_);
    }
    ScopedConfigWriteMutex(const ScopedConfigWriteMutex&) = delete;
    ScopedConfigWriteMutex& operator=(const ScopedConfigWriteMutex&) = delete;
    bool Owned() const { return owned_; }
private:
    HANDLE handle_ = nullptr;
    bool owned_ = false;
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
    g_cfg.mod_enabled.clear();
    g_mod_choices_loaded = false;
    g_committed_menu.reset();
    g_queued_menu.reset();
    ++g_request;
    g_menu_failed = false;
    g_menu_result = MenuSaveResult::None;
}

// 默认 INI 路径固定为托管目录 CrimsonModMenu\<宿主 id>\<宿主 id>.ini，托管目录不可用时保持空路径且不落盘
// The default INI path is always the managed folder CrimsonModMenu\<host id>\<host id>.ini; when that folder is unavailable the path stays empty and nothing is written
void HostConfigStore::InitDefaultPath(HMODULE self_module) {
    // 32768 字符缓冲，兼容超过 MAX_PATH 的长路径
    // 32768-char buffer, safe for paths longer than MAX_PATH
    std::array<wchar_t, 32768> pathBuf{};
    const DWORD len = GetModuleFileNameW(self_module, pathBuf.data(), static_cast<DWORD>(pathBuf.size()));
    if (len == 0 || len >= pathBuf.size()) return;
    std::wstring base(pathBuf.data(), len);
    // 配置文件只放在宿主托管目录，模块旁不再写任何文件
    // The configuration lives only in the host managed folder; nothing is written beside the module
    std::wstring folder;
    if (!cmm::HostManagedFolderPath(&folder) || folder.empty()) return;
    const std::size_t sep = base.find_last_of(L"\\/");
    const std::wstring dir = (sep == std::wstring::npos) ? std::wstring{} : base.substr(0, sep + 1);
    // 模块旁的旧 ini 走托管目录的导入规则，之后不再读取该位置
    // The legacy ini beside the module moves through the managed folder import rule and is never read from there again
    const std::string legacy_utf8 = WideToUtf8(dir + kHostModWide + L".ini");
    const std::string target_utf8 = WideToUtf8(kHostModWide + std::wstring(L".ini"));
    cmm::HostManagedImportLegacy(legacy_utf8.c_str(), target_utf8.c_str(), false);
    SetPath(folder + L"\\" + kHostModWide + L".ini");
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
    // 文件缺失时默认配置创建是否失败；失败时结束处保留脏标记供后台保存重试。
    // Whether the default config creation failed when the file was missing; on failure the dirty flag stays set at the end so the background saver retries.
    bool defaultSaveFailed = false;
    std::string iniText;
    const ModIniReadStatus status = path.empty()
        ? ModIniReadStatus::Failed
        : ModIniReadFileUtf8(path, kMaxHostConfigBytes, true, &iniText);
    if (status == ModIniReadStatus::Ok) {
        const ScopedIniHandle doc(ModIniParse(iniText.data(), static_cast<std::uint32_t>(iniText.size())));
        if (doc.value) {
            std::string val;
            // 读取 [Localization] 下的 Language 键
            // Read the Language key under [Localization]
            if (TryGetConfigValue(doc.value, "Localization", "Language", &val)) {
                if (!val.empty()) {
                    loaded.language_override = I18nManager::CanonicalizeLanguageCode(val);
                }
            }
            if (TryGetConfigValue(doc.value, "Input", "ToggleKey", &val)) {
                loaded.toggle_key = SanitizeKeyBinding(val, false, "F5");
            }
            if (TryGetConfigValue(doc.value, "Input", "GamepadToggle", &val)) {
                loaded.gamepad_toggle = SanitizeKeyBinding(val, true, "Back,LeftShoulder");
            }
            if (TryGetConfigValue(doc.value, "Radial", "Enabled", &val)) {
                loaded.radial_enabled = ParseBoolValue(val, true);
            }
            if (TryGetConfigValue(doc.value, "Radial", "Key", &val)) {
                loaded.radial_key = SanitizeKeyBinding(val, false, "F6");
            }
            if (TryGetConfigValue(doc.value, "Radial", "GamepadKey", &val)) {
                loaded.radial_gamepad = SanitizeKeyBinding(val, true, "Back,RightShoulder");
            }
            std::vector<std::pair<unsigned, RadialEntry>> favorites;
            for (const auto& [key, value] : CollectSectionEntries(doc.value, "RadialEntries")) {
                unsigned order = 0;
                const auto parsed = std::from_chars(key.data(), key.data() + key.size(), order);
                RadialEntry entry;
                if (parsed.ec == std::errc{} && parsed.ptr == key.data() + key.size() && DecodeRadialEntry(value, entry))
                    favorites.emplace_back(order, std::move(entry));
            }
            std::stable_sort(favorites.begin(), favorites.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            for (auto& [order, entry] : favorites)
                if (loaded.radial_entries.size() < 1024 &&
                    std::find(loaded.radial_entries.begin(), loaded.radial_entries.end(), entry) == loaded.radial_entries.end())
                    loaded.radial_entries.push_back(std::move(entry));
            if (TryGetConfigValue(doc.value, "Input", "GamepadIconStyle", &val)) {
                loaded.gamepad_icon_style = AsciiCaseInsensitiveEquals(TrimUtf8(val), "PlayStation")
                    ? GamepadIconStyle::PlayStation
                    : AsciiCaseInsensitiveEquals(TrimUtf8(val), "Auto") ? GamepadIconStyle::Auto : GamepadIconStyle::Xbox;
            }
            if (TryGetConfigValue(doc.value, "Rendering", "Renderer", &val)) {
                loaded.renderer = AsciiCaseInsensitiveEquals(TrimUtf8(val), "DirectComposition")
                    ? OverlayRendererMode::DirectComposition : OverlayRendererMode::Present;
            }
            if (TryGetConfigValue(doc.value, "Rendering", "IsolateDirectComposition", &val)) {
                loaded.isolate_direct_composition = ParseBoolValue(val, false);
            }
            if (TryGetConfigValue(doc.value, "Input", "ForceGamepadUI", &val)) {
                loaded.force_gamepad_ui = ParseBoolValue(val, false);
            }
            if (TryGetConfigValue(doc.value, "Input", "ForceVirtualKeyboard", &val)) {
                loaded.force_virtual_keyboard = ParseBoolValue(val, false);
            }
            if (TryGetConfigValue(doc.value, "Input", "VirtualGamepadOverlay", &val)) {
                loaded.virtual_gamepad_overlay = ParseBoolValue(val, false);
            }
            if (TryGetConfigValue(doc.value, "Notifications", "Enabled", &val)) {
                loaded.toasts_enabled = ParseBoolValue(val, true);
            }
            if (TryGetConfigValue(doc.value, "General", "AutoSave", &val)) {
                loaded.auto_save = ParseBoolValue(val, false);
            }
            if (TryGetConfigValue(doc.value, "Diagnostics", "Logging", &val)) {
                loaded.logging_enabled = ParseBoolValue(val, true);
            }
            if (TryGetConfigValue(doc.value, "Diagnostics", "Performance", &val)) {
                loaded.diagnostics_enabled = ParseBoolValue(val, true);
            }
            if (TryGetConfigValue(doc.value, "Diagnostics", "CrashReportsPerType", &val)) {
                int limit = 0;
                const auto parsed = std::from_chars(val.data(), val.data() + val.size(), limit);
                if (parsed.ec == std::errc{} && parsed.ptr == val.data() + val.size())
                    loaded.crash_reports_per_type = std::clamp(limit, 1, thread_dump::kMaxReportsPerType);
            }
            if (TryGetConfigValue(doc.value, "Diagnostics", "PeriodSeconds", &val)) {
                unsigned seconds = 60;
                const auto parsed = std::from_chars(val.data(), val.data() + val.size(), seconds);
                if (parsed.ec == std::errc{} && parsed.ptr == val.data() + val.size() && seconds >= 10 && seconds <= 600)
                    loaded.diagnostics_period_seconds = seconds;
            }
            if (TryGetConfigValue(doc.value, "Diagnostics", "CompactOverlay", &val)) {
                loaded.compact_overlay = ParseBoolValue(val, false);
            }
            if (TryGetConfigValue(doc.value, "Diagnostics", "CompactOverlayOpacity", &val)) {
                unsigned percent = 62;
                const auto parsed = std::from_chars(val.data(), val.data() + val.size(), percent);
                if (parsed.ec == std::errc{} && parsed.ptr == val.data() + val.size())
                    loaded.compact_overlay_opacity = std::clamp(percent, 20u, 100u);
            }
            if (TryGetConfigValue(doc.value, "Diagnostics", "CompactOverlayColor", &val)) {
                unsigned rgb = 0;
                if (ParseRgbHexValue(val, &rgb)) loaded.compact_overlay_rgb = rgb;
            }
            if (TryGetConfigValue(doc.value, "Diagnostics", "CompactOverlayCorner", &val)) {
                unsigned corner = 0;
                const auto parsed = std::from_chars(val.data(), val.data() + val.size(), corner);
                if (parsed.ec == std::errc{} && parsed.ptr == val.data() + val.size() && corner <= 3)
                    loaded.compact_overlay_corner = corner;
            }
            if (TryGetConfigValue(doc.value, "Audio", "Volume", &val)) {
                unsigned percent = 100;
                const auto parsed = std::from_chars(val.data(), val.data() + val.size(), percent);
                if (parsed.ec == std::errc{} && parsed.ptr == val.data() + val.size() && percent <= 100)
                    loaded.ui_sound_volume = percent;
            }
            if (TryGetConfigValue(doc.value, "Appearance", "MenuBackground", &val)) {
                const auto mode = TrimUtf8(val);
                loaded.menu_background = AsciiCaseInsensitiveEquals(mode, "Gameplay") ? MenuBackgroundMode::Gameplay :
                    AsciiCaseInsensitiveEquals(mode, "Menu") ? MenuBackgroundMode::Menu : MenuBackgroundMode::Automatic;
            }
            for (const auto& entry : {std::pair{"MenuBackgroundOpacity", &loaded.menu_background_opacity},
                                     std::pair{"RadialBackgroundOpacity", &loaded.radial_background_opacity}}) {
                if (TryGetConfigValue(doc.value, "Appearance", entry.first, &val)) {
                    unsigned percent = 100;
                    const auto parsed = std::from_chars(val.data(), val.data() + val.size(), percent);
                    if (parsed.ec == std::errc{} && parsed.ptr == val.data() + val.size() && percent <= 100) *entry.second = percent;
                }
            }
            if (TryGetConfigValue(doc.value, "Appearance", "AutoOpacityEnabled", &val)) {
                const auto mode = TrimUtf8(val);
                loaded.auto_opacity_enabled = AsciiCaseInsensitiveEquals(mode, "true") || mode == "1";
            }
            for (const auto& entry : {std::pair{"AutoOpacityDark", &loaded.auto_opacity_dark},
                                     std::pair{"AutoOpacityBright", &loaded.auto_opacity_bright}}) {
                if (TryGetConfigValue(doc.value, "Appearance", entry.first, &val)) {
                    unsigned percent = 0;
                    const auto parsed = std::from_chars(val.data(), val.data() + val.size(), percent);
                    if (parsed.ec == std::errc{} && parsed.ptr == val.data() + val.size() && percent <= 100) *entry.second = percent;
                }
            }
            if (TryGetConfigValue(doc.value, "Appearance", "AutoOpacityThreshold", &val)) {
                unsigned threshold = 128;
                const auto parsed = std::from_chars(val.data(), val.data() + val.size(), threshold);
                if (parsed.ec == std::errc{} && parsed.ptr == val.data() + val.size() && threshold <= 255)
                    loaded.auto_opacity_threshold = threshold;
            }
            loaded.mod_enabled = ReadModChoices(doc.value);
            if (TryGetConfigValue(doc.value, "Safety", "CallbackTimeoutMs", &val)) {
                std::uint32_t timeout = 0;
                const auto parsed = std::from_chars(val.data(), val.data() + val.size(), timeout);
                if (parsed.ec == std::errc{} && parsed.ptr == val.data() + val.size() &&
                    (timeout == 0 || (timeout >= kMinCallbackTimeoutMs && timeout <= kMaxCallbackTimeoutMs))) {
                    loaded.callback_timeout_ms = timeout;
                }
            }
        }
    } else if (status == ModIniReadStatus::Missing) {
        // 文件不存在：落盘一份默认配置；创建失败时记录下来，结束处保留脏标记并唤醒保存线程重试。
        // File missing: persist a default config; record a failure so the dirty flag stays set at the end and the saver thread is woken to retry.
        defaultSaveFailed = !WriteConfigFile(path, loaded);
    } else if (!path.empty()) {
        // 文件存在但读不了：只在内存中使用默认值，不覆盖用户文件
        // File exists but cannot be read: use defaults in memory only and never overwrite the user's file
        LogWarn("HostConfigStore: using default settings; the existing ini was left unchanged");
    }

    {
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        g_cfg = loaded;
        g_mod_choices_loaded = true;
        g_committed_menu.reset();
        g_queued_menu.reset();
        ++g_request;
        g_menu_failed = false;
        g_menu_result = MenuSaveResult::None;
        g_radial_revision.fetch_add(1, std::memory_order_release);
        g_toasts_enabled.store(loaded.toasts_enabled,std::memory_order_release);
        audio::SetVolume(loaded.ui_sound_volume * 0.01f);
        SetCallbackTimeoutMs(loaded.callback_timeout_ms);
        Diagnostics::Instance().SetEnabled(loaded.diagnostics_enabled);
        thread_dump::SetRetentionLimit(loaded.crash_reports_per_type);
        Diagnostics::Instance().SetPeriodSeconds(loaded.diagnostics_period_seconds);
        g_gamepad_icon_style.store(loaded.gamepad_icon_style, std::memory_order_relaxed);
        g_compact_overlay_enabled.store(loaded.compact_overlay, std::memory_order_relaxed);
        g_compact_overlay_opacity.store(loaded.compact_overlay_opacity, std::memory_order_relaxed);
        g_compact_overlay_rgb.store(loaded.compact_overlay_rgb, std::memory_order_relaxed);
        g_compact_overlay_corner.store(loaded.compact_overlay_corner, std::memory_order_relaxed);
        // 默认配置创建失败时保持脏标记并唤醒保存线程，允许后台保存自动重试，而不是无条件清除。
        // Keep the dirty flag and wake the saver thread when the default config creation failed so the background save retries automatically instead of clearing it unconditionally.
        g_cfg_dirty.store(defaultSaveFailed, std::memory_order_release);
        if (defaultSaveFailed && g_wake_event) SetEvent(g_wake_event);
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

// 轮盘快捷菜单开关与按键：与菜单开关键使用同一套绑定校验。
// Radial quick menu switch and bindings share the menu toggle's binding validation.
void HostConfigStore::UpdateRadialEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.radial_enabled = enabled;
}

void HostConfigStore::UpdateRadialKey(const std::string& binding_str) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.radial_key = SanitizeKeyBinding(binding_str, false, "F6");
}

void HostConfigStore::UpdateRadialGamepad(const std::string& binding_str) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.radial_gamepad = SanitizeKeyBinding(binding_str, true, "Back,RightShoulder");
}

bool HostConfigStore::HasRadialEntry(const RadialEntry& entry) const {
    if (!ValidRadialEntry(entry)) return false;
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    return std::find(g_cfg.radial_entries.begin(), g_cfg.radial_entries.end(), entry) != g_cfg.radial_entries.end();
}

bool HostConfigStore::AddRadialEntry(const RadialEntry& entry) {
    if (!ValidRadialEntry(entry)) return false;
    {
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        if (std::find(g_cfg.radial_entries.begin(), g_cfg.radial_entries.end(), entry) != g_cfg.radial_entries.end()) return true;
        if (g_cfg.radial_entries.size() >= 1024) return false;
        g_cfg.radial_entries.push_back(entry);
        g_radial_revision.fetch_add(1, std::memory_order_release);
    }
    RequestAsyncSave();
    return true;
}

bool HostConfigStore::RemoveRadialEntry(const RadialEntry& entry) {
    {
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        if (!std::erase(g_cfg.radial_entries, entry)) return false;
        g_radial_revision.fetch_add(1, std::memory_order_release);
    }
    RequestAsyncSave();
    return true;
}

bool HostConfigStore::MoveRadialEntry(const RadialEntry& entry, int delta) {
    if (delta == 0) return false;
    {
        std::lock_guard<std::mutex> lock(g_cfg_mutex);
        const auto it = std::find(g_cfg.radial_entries.begin(), g_cfg.radial_entries.end(), entry);
        if (it == g_cfg.radial_entries.end()) return false;
        const std::size_t idx = static_cast<std::size_t>(it - g_cfg.radial_entries.begin());
        const std::size_t target = delta < 0
            ? (idx > 0 ? idx - 1 : idx)
            : (idx + 1 < g_cfg.radial_entries.size() ? idx + 1 : idx);
        if (target == idx) return false;
        std::swap(g_cfg.radial_entries[idx], g_cfg.radial_entries[target]);
        g_radial_revision.fetch_add(1, std::memory_order_release);
    }
    RequestAsyncSave();
    return true;
}

std::uint64_t HostConfigStore::RadialEntriesRevision() const noexcept {
    return g_radial_revision.load(std::memory_order_acquire);
}

// 同步持久化配置与绘制快照；非法枚举值安全回退为 Xbox。
// Synchronize persisted configuration and the rendering snapshot; invalid enum values fall back to Xbox.
void HostConfigStore::UpdateGamepadIconStyle(GamepadIconStyle style) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.gamepad_icon_style = style == GamepadIconStyle::PlayStation || style == GamepadIconStyle::Auto
        ? style : GamepadIconStyle::Xbox;
    g_gamepad_icon_style.store(g_cfg.gamepad_icon_style, std::memory_order_relaxed);
}

GamepadIconStyle HostConfigStore::GetGamepadIconStyle() const noexcept {
    const auto style = g_gamepad_icon_style.load(std::memory_order_relaxed);
    if (style != GamepadIconStyle::Auto) return style;
    return g_native_playstation_input.load(std::memory_order_relaxed)
        ? GamepadIconStyle::PlayStation : GamepadIconStyle::Xbox;
}

void HostConfigStore::SetNativePlayStationInput(bool native) noexcept {
    g_native_playstation_input.store(native, std::memory_order_relaxed);
}

// 配置锁释放后再清队列，防止与模组注册表锁形成反向锁序。
// Release the config lock before clearing the queue to avoid an inverted registry lock order.
// 更新性能诊断开关，并立即同步到诊断模块
// Update the performance diagnostics switch and synchronize it to the diagnostics module right away
void HostConfigStore::UpdateDiagnosticsEnabled(bool enabled) {
    {
        std::lock_guard lock(g_cfg_mutex);
        g_cfg.diagnostics_enabled = enabled;
    }
    Diagnostics::Instance().SetEnabled(enabled);
}

// 紧凑性能叠加层的开关：只重写原子快照，渲染线程下一帧即可读到
// Compact overlay switch: it only rewrites the atomic snapshot, so the render thread sees it on the next frame
void HostConfigStore::UpdateCompactOverlayEnabled(bool enabled) {
    {
        std::lock_guard lock(g_cfg_mutex);
        g_cfg.compact_overlay = enabled;
    }
    g_compact_overlay_enabled.store(enabled, std::memory_order_release);
}

// 背景不透明度百分比，收敛到 20 到 100，保证任何档位都还能看清数字
// Background opacity percent, clamped to 20 through 100 so the digits stay readable at every step
void HostConfigStore::UpdateCompactOverlayOpacity(unsigned percent) {
    const unsigned clamped = std::clamp(percent, 20u, 100u);
    {
        std::lock_guard lock(g_cfg_mutex);
        g_cfg.compact_overlay_opacity = clamped;
    }
    g_compact_overlay_opacity.store(clamped, std::memory_order_release);
}

// 背景颜色只接受 24 位 RGB，超出范围的值直接忽略
// The background colour only accepts 24-bit RGB, anything above that range is ignored
void HostConfigStore::UpdateCompactOverlayColor(unsigned rgb) {
    if (rgb > 0xFFFFFFu) return;
    {
        std::lock_guard lock(g_cfg_mutex);
        g_cfg.compact_overlay_rgb = rgb;
    }
    g_compact_overlay_rgb.store(rgb, std::memory_order_release);
}

// 显示角落只接受 0 到 3，其余取值忽略，避免绘制阶段再纠正
// The display corner only accepts 0 through 3 so the draw stage never has to correct it
void HostConfigStore::UpdateCompactOverlayCorner(unsigned corner) {
    if (corner > 3) return;
    {
        std::lock_guard lock(g_cfg_mutex);
        g_cfg.compact_overlay_corner = corner;
    }
    g_compact_overlay_corner.store(corner, std::memory_order_release);
}

// 读取紧凑性能叠加层的绘制参数，全部来自无锁原子快照
// Read the compact overlay draw parameters, all taken from the lock-free atomic snapshot
CompactOverlaySettings HostConfigStore::GetCompactOverlaySettings() const noexcept {
    CompactOverlaySettings settings;
    settings.enabled = g_compact_overlay_enabled.load(std::memory_order_relaxed);
    settings.opacity_percent = g_compact_overlay_opacity.load(std::memory_order_relaxed);
    settings.rgb = g_compact_overlay_rgb.load(std::memory_order_relaxed);
    settings.corner = g_compact_overlay_corner.load(std::memory_order_relaxed);
    return settings;
}

// 更新聚合周期，写入 g_cfg 前先夹紧到 10 到 600 秒，保证落盘的 INI 值与运行期一致。
// Update the aggregation period, clamped into 10 through 600 seconds before storing so the persisted INI value matches the runtime value.
void HostConfigStore::UpdateDiagnosticsPeriodSeconds(unsigned seconds) {
    const unsigned clamped = std::clamp(seconds, 10u, 600u);
    {
        std::lock_guard lock(g_cfg_mutex);
        g_cfg.diagnostics_period_seconds = clamped;
    }
    Diagnostics::Instance().SetPeriodSeconds(clamped);
}

void HostConfigStore::UpdateCrashReportsPerType(int limit) {
    std::lock_guard lock(g_cfg_mutex);
    g_cfg.crash_reports_per_type = std::clamp(limit, 1, thread_dump::kMaxReportsPerType);
    thread_dump::SetRetentionLimit(g_cfg.crash_reports_per_type);
}

void HostConfigStore::UpdateToastsEnabled(bool enabled) {
    {
        std::lock_guard lock(g_cfg_mutex);
        g_cfg.toasts_enabled=enabled;
        g_toasts_enabled.store(enabled,std::memory_order_release);
    }
    if (!enabled) ModRegistry::Instance().ClearToasts();
}
bool HostConfigStore::ToastsEnabled() const noexcept {
    return g_toasts_enabled.load(std::memory_order_acquire);
}

// 更新自动保存开关
// Update the auto-save flag
void HostConfigStore::UpdateAutoSave(bool enabled) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.auto_save = enabled;
}

void HostConfigStore::UpdateLoggingEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.logging_enabled = enabled;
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

void HostConfigStore::UpdateRenderer(OverlayRendererMode renderer) {
    if (renderer != OverlayRendererMode::Present && renderer != OverlayRendererMode::DirectComposition) return;
    std::lock_guard lock(g_cfg_mutex);
    g_cfg.renderer = renderer;
}

void HostConfigStore::UpdateMenuBackground(MenuBackgroundMode mode) {
    if (mode != MenuBackgroundMode::Automatic && mode != MenuBackgroundMode::Menu && mode != MenuBackgroundMode::Gameplay) return;
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.menu_background = mode;
}
void HostConfigStore::UpdateMenuBackgroundOpacity(unsigned percent) {
    if (percent > 100) return;
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.menu_background_opacity = percent;
}
void HostConfigStore::UpdateRadialBackgroundOpacity(unsigned percent) {
    if (percent > 100) return;
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.radial_background_opacity = percent;
}

void HostConfigStore::UpdateAutoOpacityEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.auto_opacity_enabled = enabled;
}

void HostConfigStore::UpdateAutoOpacityDark(unsigned percent) {
    if (percent > 100) return;
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.auto_opacity_dark = percent;
}

void HostConfigStore::UpdateAutoOpacityBright(unsigned percent) {
    if (percent > 100) return;
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.auto_opacity_bright = percent;
}

void HostConfigStore::UpdateAutoOpacityThreshold(unsigned threshold) {
    if (threshold > 255) return;
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.auto_opacity_threshold = threshold;
}

// 更新虚拟手柄测试面板开关
// Update the virtual gamepad overlay flag
void HostConfigStore::UpdateVirtualGamepadOverlay(bool enabled) {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    g_cfg.virtual_gamepad_overlay = enabled;
}

bool HostConfigStore::IsModEnabled(const std::string& mod_id) const {
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    EnsureModChoicesLocked();
    const auto found = g_cfg.mod_enabled.find(mod_id);
    return found == g_cfg.mod_enabled.end() || found->second;
}

void HostConfigStore::UpdateModEnabled(const std::string& mod_id, bool enabled) {
    if (mod_id.empty()) return;
    std::lock_guard<std::mutex> lock(g_cfg_mutex);
    EnsureModChoicesLocked();
    g_cfg.mod_enabled[mod_id] = enabled;
}

// 这两类数据独立于菜单设置页保存。
// These two collections are committed independently of the menu settings page.
static void ApplyMenuValuesLocked(HostConfig values) {
    auto modEnabled = std::move(g_cfg.mod_enabled);
    auto radialEntries = std::move(g_cfg.radial_entries);
    g_cfg = std::move(values);
    Diagnostics::Instance().SetEnabled(g_cfg.diagnostics_enabled);
    thread_dump::SetRetentionLimit(g_cfg.crash_reports_per_type);
    Diagnostics::Instance().SetPeriodSeconds(g_cfg.diagnostics_period_seconds);
    g_toasts_enabled.store(g_cfg.toasts_enabled,std::memory_order_release);
    g_cfg.mod_enabled = std::move(modEnabled);
    g_cfg.radial_entries = std::move(radialEntries);
    audio::SetVolume(g_cfg.ui_sound_volume * 0.01f);
    SetCallbackTimeoutMs(g_cfg.callback_timeout_ms);
    g_gamepad_icon_style.store(g_cfg.gamepad_icon_style, std::memory_order_relaxed);
    g_compact_overlay_enabled.store(g_cfg.compact_overlay, std::memory_order_relaxed);
    g_compact_overlay_opacity.store(g_cfg.compact_overlay_opacity, std::memory_order_relaxed);
    g_compact_overlay_rgb.store(g_cfg.compact_overlay_rgb, std::memory_order_relaxed);
    g_compact_overlay_corner.store(g_cfg.compact_overlay_corner, std::memory_order_relaxed);
}

void HostConfigStore::ResetDefaults() {
    std::lock_guard lock(g_cfg_mutex);
    ApplyMenuValuesLocked(HostConfig{});
}

void HostConfigStore::BeginMenuEdit() {
    std::lock_guard lock(g_cfg_mutex);
    if (!g_committed_menu) g_committed_menu = g_cfg;
    ++g_edit_revision;
}

void HostConfigStore::RequestMenuSave() {
    std::lock_guard lock(g_cfg_mutex);
    g_queued_menu = g_cfg;
    g_queued_revision = g_edit_revision;
    ++g_request;
    g_menu_result = MenuSaveResult::None;
    g_cfg_dirty = true;
    if (g_wake_event) SetEvent(g_wake_event);
}

bool HostConfigStore::DiscardMenuEdits() {
    // 渲染线程不等待文件操作，也不与正在执行的文件替换抢占。
    // Avoid waiting for file I/O on the render thread or racing an in-flight replacement.
    std::unique_lock writer(g_writer, std::try_to_lock);
    if (!writer) return false;
    std::lock_guard lock(g_cfg_mutex);
    if (g_committed_menu) ApplyMenuValuesLocked(std::move(*g_committed_menu));
    g_committed_menu.reset();
    g_queued_menu.reset();
    g_menu_result = MenuSaveResult::None;
    g_menu_failed = false;
    return true;
}

bool HostConfigStore::MenuSaveFailed() const noexcept {
    return g_menu_failed.load();
}

MenuSaveResult HostConfigStore::TakeMenuSaveResult() noexcept {
    return g_menu_result.exchange(MenuSaveResult::None);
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
    std::lock_guard lock(g_cfg_mutex);
    g_cfg_dirty = true;
    if (g_wake_event) SetEvent(g_wake_event);
}

bool HostConfigStore::FlushPendingSave() {
    std::unique_lock writer(g_writer);
    std::wstring path;
    HostConfig snap;
    bool menu = false;
    std::uint64_t request = 0, revision = 0;
    {
        std::lock_guard lock(g_cfg_mutex);
        if (!g_cfg_dirty.exchange(false)) return true;
        path = g_cfg_path;
        request = g_request;
        revision = g_queued_revision;
        menu = g_queued_menu.has_value();
        if (menu || g_committed_menu) {
            snap = menu ? *g_queued_menu : *g_committed_menu;
            snap.mod_enabled = g_cfg.mod_enabled;
            snap.radial_entries = g_cfg.radial_entries;
        } else {
            snap = g_cfg;
        }
    }

    const bool ok = !path.empty() && WriteConfigFile(path, snap);
    std::unique_lock lock(g_cfg_mutex);
    if (path != g_cfg_path) {
        // 写盘期间路径代次已改变：重新标记脏并唤醒保存线程，避免待保存内容只因路径不同就丢失。
        // The path generation changed during the write: re-mark dirty and wake the saver thread so pending content is not lost just because the path differs.
        g_cfg_dirty = true;
        if (g_wake_event) SetEvent(g_wake_event);
        return ok;
    }
    // 仅当本次写入成功且渲染器发生变化时才需要提示重启。
    // The renderer only requires a restart if the successful write changed it.
    const bool rendererChanged = menu && ok && g_committed_menu && g_committed_menu->renderer != snap.renderer;
    if (!ok) g_cfg_dirty = true;
    if (menu && ok && g_committed_menu) {
        // 较早的写入成功后，较新的编辑仍保持预览状态。
        // A later edit remains a preview when an older write succeeds.
        if (g_edit_revision == revision && request == g_request) g_committed_menu.reset();
        else g_committed_menu = std::move(snap);
    }
    if (menu && request == g_request) {
        if (ok) g_queued_menu.reset();
        g_menu_failed = !ok;
        g_menu_result = ok ? MenuSaveResult::Saved : MenuSaveResult::Failed;
    }
    lock.unlock();
    writer.unlock();
    if (rendererChanged) ModRegistry::Instance().NotifyHostRendererSaved();
    return ok;
}

// 立即同步保存：先标脏再冲刷
// Save synchronously right now: mark dirty, then flush
bool HostConfigStore::SaveNow() {
    g_cfg_dirty.store(true, std::memory_order_release);
    return FlushPendingSave();
}

// 原子写盘：通过共享 ModIni 文档与原子写盘接口在已有文件基础上更新已知键，保留未知键与注释
// Atomic write: update known keys on top of the existing file via the shared ModIni document and atomic write API, keeping unknown keys and comments
bool HostConfigStore::WriteConfigFile(const std::wstring& path, const HostConfig& cfg) {
    // 跨进程写事务：同一配置路径的“重读-合并-替换”必须在命名互斥锁内完成。
    // Cross-process write transaction: the re-read/merge/replace for one config path must complete inside the named mutex.
    const ScopedConfigWriteMutex writeTransaction(path);
    if (!writeTransaction.Owned()) {
        LogWarn("HostConfigStore: save skipped; could not acquire the cross-process write mutex");
        return false;
    }
    std::string existing;
    // 已有文件则在其基础上更新；否则从编译期默认配置模板初始化
    // Update on top of the existing file when present; otherwise start from the compiled default config template
    // 文件存在但读不了时放弃保存（脏标记保留，下次再试），避免用模板覆盖用户注释与第三方键
    // When the file exists but cannot be read, skip the save (the dirty flag stays for a retry) instead of overwriting the user's comments and third-party keys with the template
    const ModIniReadStatus status = ModIniReadFileUtf8(path, kMaxHostConfigBytes, true, &existing);
    if (status == ModIniReadStatus::Failed) {
        LogWarn("HostConfigStore: save skipped; the existing ini could not be read");
        return false;
    }
    const std::string_view baseText = (status == ModIniReadStatus::Ok && !existing.empty())
        ? std::string_view(existing)
        : std::string_view(reinterpret_cast<const char*>(cmm_generated::kDefaultConfig));
    const ScopedIniHandle doc(ModIniParse(baseText.data(), static_cast<std::uint32_t>(baseText.size())));
    if (!doc.value) {
        LogWarn("HostConfigStore: failed to parse config document");
        return false;
    }

    // 只更新宿主自己管理的键，文件中其余内容保持原样
    // Only the host-owned keys are updated; everything else in the file is left untouched
    SetConfigValue(doc.value, "Localization", "Language", cfg.language_override);
    SetConfigValue(doc.value, "Rendering", "IsolateDirectComposition", cfg.isolate_direct_composition ? "true" : "false");
    SetConfigValue(doc.value, "Rendering", "Renderer", cfg.renderer == OverlayRendererMode::DirectComposition ? "DirectComposition" : "Present");
    SetConfigValue(doc.value, "Audio", "Volume", std::to_string(cfg.ui_sound_volume));
    SetConfigValue(doc.value, "Appearance", "MenuBackground", cfg.menu_background == MenuBackgroundMode::Gameplay ? "Gameplay" :
        cfg.menu_background == MenuBackgroundMode::Menu ? "Menu" : "Automatic");
    SetConfigValue(doc.value, "Appearance", "MenuBackgroundOpacity", std::to_string(cfg.menu_background_opacity));
    SetConfigValue(doc.value, "Appearance", "RadialBackgroundOpacity", std::to_string(cfg.radial_background_opacity));
    SetConfigValue(doc.value, "Appearance", "AutoOpacityEnabled", cfg.auto_opacity_enabled ? "true" : "false");
    SetConfigValue(doc.value, "Appearance", "AutoOpacityDark", std::to_string(cfg.auto_opacity_dark));
    SetConfigValue(doc.value, "Appearance", "AutoOpacityBright", std::to_string(cfg.auto_opacity_bright));
    SetConfigValue(doc.value, "Appearance", "AutoOpacityThreshold", std::to_string(cfg.auto_opacity_threshold));
    SetConfigValue(doc.value, "Input", "ToggleKey", cfg.toggle_key);
    SetConfigValue(doc.value, "Input", "GamepadToggle", cfg.gamepad_toggle);
    SetConfigValue(doc.value, "Input", "ForceGamepadUI", cfg.force_gamepad_ui ? "true" : "false");
    SetConfigValue(doc.value, "Input", "GamepadIconStyle",
        cfg.gamepad_icon_style == GamepadIconStyle::Auto ? "Auto" :
        cfg.gamepad_icon_style == GamepadIconStyle::PlayStation ? "PlayStation" : "Xbox");
    SetConfigValue(doc.value, "Input", "ForceVirtualKeyboard", cfg.force_virtual_keyboard ? "true" : "false");
    SetConfigValue(doc.value, "Input", "VirtualGamepadOverlay", cfg.virtual_gamepad_overlay ? "true" : "false");
    SetConfigValue(doc.value, "Radial", "Enabled", cfg.radial_enabled ? "true" : "false");
    SetConfigValue(doc.value, "Radial", "Key", cfg.radial_key);
    SetConfigValue(doc.value, "Radial", "GamepadKey", cfg.radial_gamepad);
    ModIniClearSectionEntries(doc.value, "RadialEntries");
    for (std::size_t i = 0; i < cfg.radial_entries.size(); ++i)
        SetConfigValue(doc.value, "RadialEntries", std::to_string(i).c_str(), EncodeRadialEntry(cfg.radial_entries[i]));
    SetConfigValue(doc.value, "General", "AutoSave", cfg.auto_save ? "true" : "false");
    SetConfigValue(doc.value, "Diagnostics", "Logging", cfg.logging_enabled ? "true" : "false");
    SetConfigValue(doc.value, "Diagnostics", "Performance", cfg.diagnostics_enabled ? "true" : "false");
    SetConfigValue(doc.value, "Diagnostics", "CrashReportsPerType", std::to_string(cfg.crash_reports_per_type));
    SetConfigValue(doc.value, "Diagnostics", "PeriodSeconds", std::to_string(cfg.diagnostics_period_seconds));
    SetConfigValue(doc.value, "Diagnostics", "CompactOverlay", cfg.compact_overlay ? "true" : "false");
    SetConfigValue(doc.value, "Diagnostics", "CompactOverlayOpacity", std::to_string(cfg.compact_overlay_opacity));
    {
        char rgb_hex[8]{};
        std::snprintf(rgb_hex, sizeof(rgb_hex), "%06X", cfg.compact_overlay_rgb & 0xFFFFFFu);
        SetConfigValue(doc.value, "Diagnostics", "CompactOverlayColor", rgb_hex);
    }
    SetConfigValue(doc.value, "Diagnostics", "CompactOverlayCorner", std::to_string(cfg.compact_overlay_corner));
    SetConfigValue(doc.value, "Notifications", "Enabled", cfg.toasts_enabled ? "true" : "false");
    SetConfigValue(doc.value, "Safety", "CallbackTimeoutMs", std::to_string(cfg.callback_timeout_ms));
    for (const auto& [mod_id, enabled] : cfg.mod_enabled)
        SetConfigValue(doc.value, "Mods", mod_id.c_str(), enabled ? "1" : "0");

    std::string content;
    if (!CopyIniDocumentText(doc.value, &content)) return false;
    if (content.size() > kMaxHostConfigBytes) {
        LogWarn("HostConfigStore: config exceeds the read limit, preserving the previous file");
        return false;
    }
    if (!ModIniWriteFileAtomically(path, content)) {
        LogWarn("HostConfigStore: atomic config replace failed (err=%lu)", GetLastError());
        return false;
    }
    LogInfo("HostConfigStore: saved config (Language=%s, ToggleKey=%s, GamepadToggle=%s, AutoSave=%s)",
            cfg.language_override.c_str(), cfg.toggle_key.c_str(),
            cfg.gamepad_toggle.c_str(), cfg.auto_save ? "true" : "false");
    return true;
}

} // namespace cmm
