// 宿主托管的模组设置存储：类型保留的 INI 编码、合并保存与原子写盘
// Host-managed mod settings storage: type-preserving INI encoding, merging saves and atomic writes
#include "cmm_mod_persistence.h"
#include "cmm_control_values.h"
#include "crimson_mod_menu_persistence_api.h"
#include "../core/cmm_log.h"

#include <windows.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <limits>

namespace cmm {

namespace {

// 设置文件上限 16 MB；更大的文件视为无法读取，保持原样。
// Settings files are capped at 16 MB; larger files count as unreadable and stay untouched.
constexpr std::uint64_t kMaxStoredFileBytes = 16ull * 1024ull * 1024ull;

bool ValidUtf8(std::string_view text) {
    return text.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
        static_cast<int>(text.size()), nullptr, 0) > 0;
}

std::string_view Trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}

// 按行保存文档，未知键、注释和未加载页签的小节在合并后原样保留。
// Line-based document; unknown keys, comments and sections of unloaded tabs survive merges verbatim.
struct StoredLine {
    enum class Kind { Raw, Section, KeyValue };
    Kind kind = Kind::Raw;
    std::string raw, section, key, value;
};

struct StoredDocument {
    std::vector<StoredLine> lines;

    void Parse(std::string_view text) {
        lines.clear();
        std::string section;
        std::size_t cursor = 0;
        while (cursor < text.size()) {
            const std::size_t next = text.find('\n', cursor);
            const std::size_t end = next == std::string_view::npos ? text.size() : next;
            std::string_view line = text.substr(cursor, end - cursor);
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            cursor = next == std::string_view::npos ? text.size() : next + 1;
            const auto trimmed = Trim(line);
            if (trimmed.empty() || trimmed.front() == ';' || trimmed.front() == '#') {
                lines.push_back({StoredLine::Kind::Raw, std::string(line), section, {}, {}});
            } else if (trimmed.front() == '[' && trimmed.back() == ']') {
                section = std::string(Trim(trimmed.substr(1, trimmed.size() - 2)));
                lines.push_back({StoredLine::Kind::Section, std::string(line), section, {}, {}});
            } else if (const auto eq = trimmed.find('='); eq != std::string_view::npos) {
                lines.push_back({StoredLine::Kind::KeyValue, {}, section,
                    std::string(Trim(trimmed.substr(0, eq))), std::string(Trim(trimmed.substr(eq + 1)))});
            } else {
                lines.push_back({StoredLine::Kind::Raw, std::string(line), section, {}, {}});
            }
        }
    }

    const std::string* Find(std::string_view section, std::string_view key) const {
        for (const auto& l : lines)
            if (l.kind == StoredLine::Kind::KeyValue && l.section == section && l.key == key) return &l.value;
        return nullptr;
    }

    void Set(const std::string& section, const std::string& key, std::string value) {
        std::size_t last = SIZE_MAX;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            auto& l = lines[i];
            if (l.section != section) continue;
            if (l.kind == StoredLine::Kind::Section) last = i;
            else if (l.kind == StoredLine::Kind::KeyValue) {
                last = i;
                if (l.key == key) { l.value = std::move(value); return; }
            }
        }
        StoredLine kv{StoredLine::Kind::KeyValue, {}, section, key, std::move(value)};
        if (last != SIZE_MAX) {
            lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(last + 1), std::move(kv));
            return;
        }
        if (!lines.empty()) lines.push_back({StoredLine::Kind::Raw, {}, {}, {}, {}});
        lines.push_back({StoredLine::Kind::Section, "[" + section + "]", section, {}, {}});
        lines.push_back(std::move(kv));
    }

    // 删除整个小节（含其注释行），用于恢复默认后未加载的页签。
    // Remove a whole section including its comment lines, used for unloaded tabs after a reset.
    void EraseSection(const std::string& section) {
        if (section.empty()) return;
        std::erase_if(lines, [&](const StoredLine& l) { return l.section == section; });
    }

    std::string Serialize() const {
        std::string out;
        for (const auto& l : lines) {
            if (l.kind == StoredLine::Kind::KeyValue) out += l.key + "=" + l.value;
            else if (l.kind == StoredLine::Kind::Section) out += "[" + l.section + "]";
            else out += l.raw;
            out += "\r\n";
        }
        return out;
    }
};

enum class ReadResult { Missing, Loaded, Unreadable };

// 区分“文件不存在”和“文件存在但无法读取”；只有前者允许新建文件。
// Distinguish a missing file from an existing unreadable one; only the former allows creating a new file.
ReadResult ReadStoredFile(const std::wstring& path, std::string& text) {
    text.clear();
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? ReadResult::Missing : ReadResult::Unreadable;
    }
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(file, &size) && size.QuadPart >= 0 &&
        static_cast<std::uint64_t>(size.QuadPart) <= kMaxStoredFileBytes;
    if (ok) {
        text.resize(static_cast<std::size_t>(size.QuadPart));
        std::size_t total = 0;
        while (ok && total < text.size()) {
            DWORD read = 0;
            ok = ReadFile(file, text.data() + total, static_cast<DWORD>(text.size() - total), &read, nullptr) && read != 0;
            total += read;
        }
    }
    CloseHandle(file);
    if (!ok) return ReadResult::Unreadable;
    if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);
    // 宿主只写 UTF-8；其他编码可能是手工编辑，保留原文件而不是覆盖。
    // The host only writes UTF-8; other encodings may be hand edits, so keep the file instead of overwriting it.
    return ValidUtf8(text) ? ReadResult::Loaded : ReadResult::Unreadable;
}

bool WriteFileAtomically(const std::wstring& path, const std::string& content) {
    const std::wstring tempPath = path + L".tmp";
    const HANDLE file = CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        LogWarn("ModPersistenceStore: failed to create temp file (err=%lu)", GetLastError());
        return false;
    }
    std::size_t total = 0;
    bool ok = true;
    while (total < content.size()) {
        const DWORD req = static_cast<DWORD>(std::min<std::size_t>(content.size() - total, std::numeric_limits<DWORD>::max()));
        DWORD written = 0;
        if (!WriteFile(file, content.data() + total, req, &written, nullptr) || written == 0) { ok = false; break; }
        total += written;
    }
    if (ok) ok = FlushFileBuffers(file) != FALSE;
    CloseHandle(file);
    if (!ok || !MoveFileExW(tempPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        LogWarn("ModPersistenceStore: atomic replace failed (err=%lu)", GetLastError());
        DeleteFileW(tempPath.c_str());
        return false;
    }
    return true;
}

// Windows 设备名不能作为文件名，加前缀避开。
// Windows device names cannot be file names, so prefix them.
std::wstring FileNameFor(const std::string& mod_id) {
    std::string upper(mod_id);
    for (auto& c : upper) c = static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
    const bool device = upper == "CON" || upper == "PRN" || upper == "AUX" || upper == "NUL" ||
        (upper.size() == 4 && (upper.starts_with("COM") || upper.starts_with("LPT")) && upper[3] >= '0' && upper[3] <= '9');
    return (device ? L"_" : L"") + std::wstring(mod_id.begin(), mod_id.end()) + L".ini";
}

std::wstring DefaultDirectory() {
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&DefaultDirectory), &module)) return {};
    std::array<wchar_t, 32768> buffer{};
    const DWORD len = GetModuleFileNameW(module, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (len == 0 || len >= buffer.size()) return {};
    std::wstring base(buffer.data(), len);
    const auto sep = base.find_last_of(L"\\/");
    const auto dot = base.find_last_of(L'.');
    if (dot != std::wstring::npos && (sep == std::wstring::npos || dot > sep)) base.resize(dot);
    return base + L".mods";
}

int Hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

} // namespace

struct ModPersistenceStore::CachedFile {
    ReadResult state = ReadResult::Missing;
    StoredDocument doc;
};

ModPersistenceStore& ModPersistenceStore::Instance() {
    static ModPersistenceStore s_instance;
    return s_instance;
}

void ModPersistenceStore::SetDirectory(std::wstring directory) {
    std::lock_guard lock(m_mutex);
    m_directory = std::move(directory);
    m_cache.clear();
}

std::wstring ModPersistenceStore::GetDirectory() const {
    std::lock_guard lock(m_mutex);
    return m_directory.empty() ? DefaultDirectory() : m_directory;
}

std::wstring ModPersistenceStore::PathFor(const std::string& mod_id) const {
    const auto dir = GetDirectory();
    return dir.empty() ? std::wstring{} : dir + L"\\" + FileNameFor(mod_id);
}

void ModPersistenceStore::Clear() {
    { std::lock_guard lock(m_enabled_mutex); m_enabled.clear(); }
    std::lock_guard lock(m_mutex);
    m_cache.clear();
}

bool ModPersistenceStore::Enable(const std::string& mod_id, std::uint32_t flags) {
    if (!SafeModId(mod_id) || flags != CRIMSON_HOST_PERSISTENCE_DEFAULT) return false;
    {
        std::lock_guard lock(m_enabled_mutex);
        m_enabled.insert(mod_id);
    }
    // 在调用方线程预读文件，之后页签加载只访问内存缓存。
    // Pre-read the file on the caller's thread so later tab loads only touch the memory cache.
    std::lock_guard lock(m_mutex);
    LoadLocked(mod_id);
    return true;
}

bool ModPersistenceStore::IsEnabled(const std::string& mod_id) const {
    std::lock_guard lock(m_enabled_mutex);
    return m_enabled.contains(mod_id);
}

ModPersistenceStore::CachedFile& ModPersistenceStore::LoadLocked(const std::string& mod_id) {
    auto& slot = m_cache[mod_id];
    if (slot) return *slot;
    slot = std::make_shared<CachedFile>();
    const auto dir = m_directory.empty() ? DefaultDirectory() : m_directory;
    if (dir.empty()) return *slot;
    std::string text;
    slot->state = ReadStoredFile(dir + L"\\" + FileNameFor(mod_id), text);
    if (slot->state == ReadResult::Loaded) slot->doc.Parse(text);
    else if (slot->state == ReadResult::Unreadable)
        LogWarn("ModPersistenceStore: stored settings for '%s' are unreadable and will not be overwritten", mod_id.c_str());
    return *slot;
}

bool ModPersistenceStore::GetValue(const std::string& mod_id, const std::string& tab_key, const std::string& item_key,
                                   OwnedSettingValue& out) {
    out = {};
    if (!SafeModId(mod_id)) return false;
    std::lock_guard lock(m_mutex);
    const auto& file = LoadLocked(mod_id);
    if (file.state != ReadResult::Loaded) return false;
    const auto* text = file.doc.Find(tab_key, item_key);
    if (!text || !DecodeValue(*text, out)) { out = {}; return false; }
    return true;
}

std::unordered_map<std::string, OwnedSettingValue> ModPersistenceStore::GetTabValues(const std::string& mod_id,
                                                                                     const std::string& tab_key) {
    std::unordered_map<std::string, OwnedSettingValue> values;
    if (!SafeModId(mod_id)) return values;
    std::lock_guard lock(m_mutex);
    const auto& file = LoadLocked(mod_id);
    if (file.state != ReadResult::Loaded) return values;
    for (const auto& line : file.doc.lines) {
        OwnedSettingValue value;
        if (line.kind == StoredLine::Kind::KeyValue && line.section == tab_key && !values.contains(line.key) &&
            DecodeValue(line.value, value)) values.emplace(line.key, std::move(value));
    }
    return values;
}

bool ModPersistenceStore::Save(const std::string& mod_id, const std::vector<StoredEntry>& entries,
                               const std::vector<std::string>& cleared_tabs) {
    if (!SafeModId(mod_id)) return false;
    std::lock_guard lock(m_mutex);
    const auto dir = m_directory.empty() ? DefaultDirectory() : m_directory;
    if (dir.empty()) return false;
    const auto path = dir + L"\\" + FileNameFor(mod_id);
    // 保存前重新读取磁盘，合并期间被外部修改的键也能保留。
    // Re-read the disk before saving so keys edited externally in the meantime are preserved.
    std::string text;
    const auto state = ReadStoredFile(path, text);
    if (state == ReadResult::Unreadable) {
        LogError("ModPersistenceStore: refusing to overwrite unreadable stored settings for '%s'", mod_id.c_str());
        auto& slot = m_cache[mod_id];
        if (!slot) slot = std::make_shared<CachedFile>();
        slot->state = ReadResult::Unreadable;
        return false;
    }
    StoredDocument doc;
    if (state == ReadResult::Loaded) doc.Parse(text);
    else if (entries.empty()) return true;
    else doc.lines.push_back({StoredLine::Kind::Raw, "; Crimson Mod Menu stored settings for " + mod_id +
        " (b: bool, i: int, f: float, s: text, c: RRGGBBAA)", {}, {}, {}});
    for (const auto& tab : cleared_tabs) doc.EraseSection(tab);
    for (const auto& entry : entries) {
        if (entry.value.type == CRIMSON_VALUE_NONE) continue;
        if (!SafeIniName(entry.tab_key) || !SafeIniName(entry.item_key)) {
            LogWarn("ModPersistenceStore: skipping '%s/%s' for '%s' (key not storable)",
                    entry.tab_key.c_str(), entry.item_key.c_str(), mod_id.c_str());
            continue;
        }
        doc.Set(entry.tab_key, entry.item_key, EncodeValue(entry.value));
    }
    if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
        LogWarn("ModPersistenceStore: cannot create settings folder (err=%lu)", GetLastError());
        return false;
    }
    if (!WriteFileAtomically(path, doc.Serialize())) return false;
    auto cached = std::make_shared<CachedFile>();
    cached->state = ReadResult::Loaded;
    cached->doc = std::move(doc);
    m_cache[mod_id] = std::move(cached);
    return true;
}

std::string ModPersistenceStore::EncodeValue(const OwnedSettingValue& value) {
    char buffer[64]{};
    switch (value.type) {
    case CRIMSON_VALUE_BOOL: return value.bool_val ? "b:1" : "b:0";
    case CRIMSON_VALUE_INT: {
        const auto r = std::to_chars(buffer, buffer + sizeof(buffer), value.int_val);
        return "i:" + std::string(buffer, r.ptr);
    }
    case CRIMSON_VALUE_FLOAT: {
        // 最短往返表示，重新读取得到完全相同的浮点数。
        // Shortest round-trip form, so reading it back yields the identical float.
        const auto r = std::to_chars(buffer, buffer + sizeof(buffer), value.float_val);
        return "f:" + std::string(buffer, r.ptr);
    }
    case CRIMSON_VALUE_COLOR:
        std::snprintf(buffer, sizeof(buffer), "c:%02X%02X%02X%02X", value.color_val.r, value.color_val.g,
                      value.color_val.b, value.color_val.a);
        return buffer;
    case CRIMSON_VALUE_STRING: {
        // 控制字符、反斜杠和末尾空格转义；非法 UTF-8 字节也转义，保证文件始终是有效 UTF-8。
        // Escape control characters, backslashes and a trailing space; invalid UTF-8 bytes are escaped too so the file stays valid UTF-8.
        const auto& s = value.str_val;
        const bool escapeHigh = !ValidUtf8(s);
        std::string out = "s:";
        for (std::size_t i = 0; i < s.size(); ++i) {
            const auto c = static_cast<unsigned char>(s[i]);
            if (c == '\\') out += "\\\\";
            else if (c == '\n') out += "\\n";
            else if (c == '\r') out += "\\r";
            else if (c == '\t') out += "\\t";
            else if (c < 0x20 || c == 0x7F || (c >= 0x80 && escapeHigh) || (c == ' ' && i + 1 == s.size())) {
                std::snprintf(buffer, sizeof(buffer), "\\x%02X", c);
                out += buffer;
            } else out += static_cast<char>(c);
        }
        return out;
    }
    default: return {};
    }
}

bool ModPersistenceStore::DecodeValue(std::string_view text, OwnedSettingValue& out) {
    out = {};
    if (text.size() < 2 || text[1] != ':') return false;
    const auto body = text.substr(2);
    switch (text[0]) {
    case 'b':
        if (body != "0" && body != "1") return false;
        out.type = CRIMSON_VALUE_BOOL;
        out.bool_val = body == "1";
        return true;
    case 'i':
        if (!Number(body, out.int_val)) return false;
        out.type = CRIMSON_VALUE_INT;
        return true;
    case 'f':
        if (!Number(body, out.float_val)) return false;
        out.type = CRIMSON_VALUE_FLOAT;
        return true;
    case 'c': {
        if (body.size() != 8) return false;
        std::uint8_t parts[4]{};
        for (int i = 0; i < 4; ++i) {
            const int hi = Hex(body[i * 2]), lo = Hex(body[i * 2 + 1]);
            if (hi < 0 || lo < 0) return false;
            parts[i] = static_cast<std::uint8_t>(hi * 16 + lo);
        }
        out.type = CRIMSON_VALUE_COLOR;
        out.color_val = {parts[0], parts[1], parts[2], parts[3]};
        return true;
    }
    case 's': {
        std::string value;
        value.reserve(body.size());
        for (std::size_t i = 0; i < body.size(); ++i) {
            if (body[i] != '\\') { value += body[i]; continue; }
            if (++i == body.size()) return false;
            switch (body[i]) {
            case '\\': value += '\\'; break;
            case 'n': value += '\n'; break;
            case 'r': value += '\r'; break;
            case 't': value += '\t'; break;
            case 'x': {
                const int hi = i + 1 < body.size() ? Hex(body[i + 1]) : -1;
                const int lo = i + 2 < body.size() ? Hex(body[i + 2]) : -1;
                if (hi < 0 || lo < 0) return false;
                value += static_cast<char>(hi * 16 + lo);
                i += 2;
                break;
            }
            default: return false;
            }
        }
        // 嵌入的空字符无法经由 C 字符串传给模组。
        // Embedded NUL characters cannot reach the mod through C strings.
        if (value.find('\0') != std::string::npos) return false;
        out.type = CRIMSON_VALUE_STRING;
        out.str_val = std::move(value);
        return true;
    }
    default: return false;
    }
}

} // namespace cmm
