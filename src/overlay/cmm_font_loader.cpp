// Crimson Mod Menu 游戏内嵌字体加载器：解析游戏 .pamt/.paz 归档，把 ui/fonts 字体注册为内存字体（DWrite + GDI）
// Crimson Mod Menu in-game font loader: parses the game's .pamt/.paz archives and registers ui/fonts fonts as in-memory fonts (DWrite + GDI)
#include "cmm_font_loader.h"
#include "../core/cmm_log.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <limits>
#include <string_view>

// std::filesystem 别名
// Alias for std::filesystem
namespace fs = std::filesystem;

namespace cmm {
// 匿名命名空间：仅本编译单元可见的内部工具函数与常量
// Anonymous namespace: internal helpers and constants visible only in this translation unit
namespace {

// 读取 .pamt 归档索引时允许的最大字节数（防御性上限）
// Maximum bytes allowed when reading a .pamt archive index (defensive cap)
constexpr std::size_t kMaximumPamtBytes = 64u * 1024u * 1024u;
// 单个字体文件允许的最大字节数（原始或解压后）
// Maximum bytes allowed for a single font file (raw or decompressed)
constexpr std::size_t kMaximumFontBytes = 32u * 1024u * 1024u;

// 仅将 ASCII 大写字母转为小写（用于路径/扩展名的不区分大小写比较）
// Lowercase ASCII letters only (for case-insensitive path/extension comparisons)
std::string LowerAscii(std::string_view input) {
    std::string out(input);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return out;
}

// 将宽字符串中的宽字符转为小写（用于目录名比较，如 bin64）
// Lowercase the wide chars of a wide string (used for directory-name compares, e.g. bin64)
std::wstring LowerWide(std::wstring input) {
    for (wchar_t& ch : input) {
        ch = static_cast<wchar_t>(towlower(ch));
    }
    return input;
}

// 检查 [offset, offset+length) 是否完全落在字节缓冲区内（防越界）
// Check that [offset, offset+length) lies fully inside the byte buffer (bounds check)
bool InRange(const std::vector<std::uint8_t>& bytes, std::size_t offset, std::size_t length) {
    return offset <= bytes.size() && length <= bytes.size() - offset;
}

// 以小端序读取 uint16；越界或指针为空时返回 false
// Read a little-endian uint16; false on out-of-bounds or null pointer
bool ReadU16(const std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint16_t* out) {
    if (!out || !InRange(bytes, offset, 2u)) return false;
    *out = static_cast<std::uint16_t>(bytes[offset]) |
           (static_cast<std::uint16_t>(bytes[offset + 1u]) << 8u);
    return true;
}

// 以小端序读取 uint32；越界或指针为空时返回 false
// Read a little-endian uint32; false on out-of-bounds or null pointer
bool ReadU32(const std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t* out) {
    if (!out || !InRange(bytes, offset, 4u)) return false;
    *out = static_cast<std::uint32_t>(bytes[offset]) |
           (static_cast<std::uint32_t>(bytes[offset + 1u]) << 8u) |
           (static_cast<std::uint32_t>(bytes[offset + 2u]) << 16u) |
           (static_cast<std::uint32_t>(bytes[offset + 3u]) << 24u);
    return true;
}

// 读取 uint32 后按位解释为 int32
// Read a uint32 and reinterpret its bits as int32
bool ReadI32(const std::vector<std::uint8_t>& bytes, std::size_t offset, std::int32_t* out) {
    std::uint32_t raw = 0;
    if (!out || !ReadU32(bytes, offset, &raw)) return false;
    std::memcpy(out, &raw, sizeof(raw));
    return true;
}

// 32 位循环左移，供 PAMT 哈希混合步骤使用
// 32-bit rotate-left used by the PAMT hash mixing steps
std::uint32_t RotatePamtHash(std::uint32_t value, unsigned count) {
    return (value << count) | (value >> (32u - count));
}

// 与游戏 .pamt 头部一致的自定义 32 位哈希（Jenkins lookup3 风格的变体）
// Custom 32-bit hash matching the game's .pamt header (Jenkins lookup3-style variant)
std::uint32_t HashPamt(std::string_view data, std::uint32_t init) {
    std::uint32_t a = 0xdeadbeefu + static_cast<std::uint32_t>(data.size()) + init;
    std::uint32_t b = a;
    std::uint32_t c = a;
    std::size_t offset = 0;
    const auto wordAt = [&](std::size_t pos) {
        return static_cast<std::uint32_t>(static_cast<unsigned char>(data[pos])) |
               (static_cast<std::uint32_t>(static_cast<unsigned char>(data[pos + 1u])) << 8u) |
               (static_cast<std::uint32_t>(static_cast<unsigned char>(data[pos + 2u])) << 16u) |
               (static_cast<std::uint32_t>(static_cast<unsigned char>(data[pos + 3u])) << 24u);
    };
    // 每个 12 字节块的混合轮函数（洗牌 a/b/c 三个字）
    // Mixing round applied to each 12-byte block (shuffles the a/b/c triple)
    const auto mix = [&]() {
        a -= c; a ^= RotatePamtHash(c, 4);  c += b;
        b -= a; b ^= RotatePamtHash(a, 6);  a += c;
        c -= b; c ^= RotatePamtHash(b, 8);  b += a;
        a -= c; a ^= RotatePamtHash(c, 16); c += b;
        b -= a; b ^= RotatePamtHash(a, 19); a += c;
        c -= b; c ^= RotatePamtHash(b, 4);  b += a;
    };
    // 主循环：每次消费 12 字节（3 个字）
    // Main loop: consumes 12 bytes (3 words) per iteration
    while (data.size() - offset > 12u) {
        a += wordAt(offset);
        b += wordAt(offset + 4u);
        c += wordAt(offset + 8u);
        mix();
        offset += 12u;
    }
    // 处理不足 12 字节的尾部：按字内偏移累加到 a/b/c
    // Handle the <12-byte tail: accumulate each byte into a/b/c by its word offset
    for (std::size_t i = offset; i < data.size(); ++i) {
        const std::uint32_t val = static_cast<unsigned char>(data[i]);
        const std::size_t tail = i - offset;
        // tail<4 归入 a，4..7 归入 b，8..11 归入 c
        // tail<4 -> a, 4..7 -> b, 8..11 -> c
        if (tail < 4u)      a += val << (tail * 8u);
        else if (tail < 8u) b += val << ((tail - 4u) * 8u);
        else                c += val << ((tail - 8u) * 8u);
    }
    // 最终雪崩混合，结果取 c
    // Final avalanche mixing; the result is c
    c ^= b; c -= RotatePamtHash(b, 14);
    a ^= c; a -= RotatePamtHash(c, 11);
    b ^= a; b -= RotatePamtHash(a, 25);
    c ^= b; c -= RotatePamtHash(b, 16);
    a ^= c; a -= RotatePamtHash(c, 4);
    b ^= a; b -= RotatePamtHash(a, 14);
    c ^= b; c -= RotatePamtHash(b, 24);
    return c;
}

// PAMT 路径表中的一条记录：父记录偏移 + 名称片段
// One record of a PAMT path table: parent record offset + name fragment
struct PamtPathRecord {
    // 父记录在路径表中的偏移；0xffffffff 表示根
    // Offset of the parent record in the path table; 0xffffffff means root
    std::uint32_t parent = 0xffffffffu;
    std::string   name;
};

// 以记录偏移为键的路径表
// Path table keyed by record offset
using PamtPathRecordMap = std::unordered_map<std::uint32_t, PamtPathRecord>;

// 读取 PAMT 路径表中的变长回溯距离：最多 5 字节、每字节 7 位（LEB128 式）
// Read a variable-length back-reference distance from a PAMT path table: up to 5 bytes, 7 bits each (LEB128-style)
bool ReadPamtBackRef(const std::vector<std::uint8_t>& bytes, std::size_t* cursor,
                     std::size_t end, std::uint32_t* distance) {
    std::uint32_t value = 0;
    unsigned shift = 0;
    for (unsigned i = 0; i < 5u; ++i) {
        if (*cursor >= end) return false;
        const std::uint8_t byte = bytes[(*cursor)++];
        if (shift == 28u && (byte & 0x70u) != 0u) return false;
        value |= static_cast<std::uint32_t>(byte & 0x7fu) << shift;
        if ((byte & 0x80u) == 0u) {
            *distance = value;
            return true;
        }
        shift += 7u;
    }
    return false;
}

// 解析一段 PAMT 路径记录，填充 records 映射（键为记录偏移）
// Parse a block of PAMT path records into the records map (keyed by record offset)
bool ParsePamtPathRecords(const std::vector<std::uint8_t>& bytes, std::size_t* cursor,
                          std::size_t byteLength, PamtPathRecordMap* records) {
    if (!InRange(bytes, *cursor, byteLength)) return false;
    const std::size_t start = *cursor;
    const std::size_t end = start + byteLength;
    while (*cursor < end) {
        const std::size_t recOff = *cursor - start;
        std::uint32_t backDist = 0;
        if (!ReadPamtBackRef(bytes, cursor, end, &backDist) || *cursor >= end) return false;
        const std::size_t nameLen = bytes[(*cursor)++];
        if (!InRange(bytes, *cursor, nameLen) || *cursor + nameLen > end) return false;
        PamtPathRecord rec;
        // 回溯距离为 0 表示根记录（无父记录）
        // A back distance of 0 marks a root record (no parent)
        if (backDist == 0u) {
            rec.parent = 0xffffffffu;
        } else {
            if (backDist > recOff) return false;
            rec.parent = static_cast<std::uint32_t>(recOff - backDist);
        }
        rec.name.assign(reinterpret_cast<const char*>(bytes.data() + *cursor), nameLen);
        if (!records->emplace(static_cast<std::uint32_t>(recOff), std::move(rec)).second) return false;
        *cursor += nameLen;
    }
    return *cursor == end;
}

// 沿父链回溯，把各段名称拼成完整路径
// Walk the parent chain and join the name fragments into a full path
std::string RestorePamtPath(const PamtPathRecordMap& records, std::uint32_t ref) {
    std::vector<std::string_view> parts;
    // 最多回溯 4096 段，防止损坏数据中的环导致死循环
    // Cap at 4096 fragments so a cycle in corrupt data cannot hang us
    while (ref != 0xffffffffu && parts.size() < 4096u) {
        const auto it = records.find(ref);
        if (it == records.end()) return {};
        parts.push_back(it->second.name);
        ref = it->second.parent;
    }
    // 超过深度上限仍未到根：判定路径数据损坏
    // Exceeded the depth cap without reaching root: path data is corrupt
    if (ref != 0xffffffffu) return {};
    std::string out;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
        out.append(it->data(), it->size());
    }
    return out;
}

// 解析文件表末尾的扩展名表（NUL 分隔，每项以 '.' 开头）
// Parse the extension table at the end of the file table (NUL-separated, each entry starts with '.')
bool ParsePamtExtensions(const std::vector<std::uint8_t>& bytes, std::size_t offset,
                         std::vector<std::string>* extensions, bool allowEmpty) {
    std::uint32_t byteLength = 0;
    if (!ReadU32(bytes, offset, &byteLength) ||
        !InRange(bytes, offset + 4u, byteLength) ||
        offset + 4u + byteLength != bytes.size()) {
        return false;
    }
    extensions->clear();
    const std::size_t start = offset + 4u;
    const std::size_t end = start + byteLength;
    if (start == end || bytes[start] != 0u) return false;
    if (allowEmpty && byteLength == 1u) return true;
    std::size_t cursor = start + 1u;
    while (cursor < end) {
        const std::size_t begin = cursor;
        while (cursor < end && bytes[cursor] != 0u) ++cursor;
        if (cursor == end || cursor == begin || bytes[begin] != '.') return false;
        extensions->emplace_back(reinterpret_cast<const char*>(bytes.data() + begin), cursor - begin);
        ++cursor;
    }
    return !extensions->empty();
}

// 与游戏归档一致的原始 LZ4 块解压（用于 flags == 2 的 ui/fonts/*.ttf）
// Raw LZ4 block decompression matching the game archive (for ui/fonts/*.ttf entries with flags == 2)
bool Lz4Decompress(const std::vector<std::uint8_t>& input,
                   std::size_t expectedSize,
                   std::vector<std::uint8_t>* output) {
    if (!output || expectedSize == 0 || expectedSize > kMaximumFontBytes) return false;
    output->assign(expectedSize, 0);
    std::size_t source = 0;
    std::size_t target = 0;
    while (source < input.size()) {
        // token 高 4 位 = 字面量长度，低 4 位 = 匹配长度
        // token: high nibble = literal length, low nibble = match length
        const std::uint8_t token = input[source++];
        std::size_t literal = token >> 4u;
        // 长度达到 15 时用附加字节继续扩展（255 表示还有后续字节）
        // When the length hits 15, extra bytes extend it (255 means more bytes follow)
        if (literal == 15u) {
            std::uint8_t ext = 0;
            do {
                if (source >= input.size()) return false;
                ext = input[source++];
                literal += ext;
            } while (ext == 255u);
        }
        if (literal > input.size() - source || literal > expectedSize - target) return false;
        if (literal != 0u) {
            std::memcpy(output->data() + target, input.data() + source, literal);
        }
        source += literal;
        target += literal;
        if (source == input.size()) break;
        if (input.size() - source < 2u) return false;
        const std::uint16_t dist = static_cast<std::uint16_t>(
            input[source] | (static_cast<std::uint16_t>(input[source + 1u]) << 8u));
        source += 2u;
        if (dist == 0u || dist > target) return false;
        // 匹配长度 = 低 4 位 + 4（LZ4 最小匹配长度为 4）
        // match length = low nibble + 4 (LZ4 minimum match is 4)
        std::size_t match = (token & 0x0fu) + 4u;
        if ((token & 0x0fu) == 15u) {
            std::uint8_t ext = 0;
            do {
                if (source >= input.size()) return false;
                ext = input[source++];
                match += ext;
            } while (ext == 255u);
        }
        if (match > expectedSize - target) return false;
        // 逐字节复制，正确处理 dist < match 的重叠区间
        // Byte-by-byte copy so overlapping ranges (dist < match) resolve correctly
        for (std::size_t i = 0; i < match; ++i) {
            (*output)[target + i] = (*output)[target - dist + i];
        }
        target += match;
    }
    if (target != expectedSize) {
        output->clear();
        return false;
    }
    return true;
}

// 以大小上限读取整个文件到字节向量（空文件或超限返回 false）
// Read a whole file into a byte vector with a size cap (empty or oversized -> false)
bool ReadFileBounded(const fs::path& path, std::size_t maxBytes, std::vector<std::uint8_t>* out) {
    if (!out) return false;
    std::error_code ec;
    const auto sz = fs::file_size(path, ec);
    if (ec || sz == 0 || sz > maxBytes) return false;
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;
    out->resize(static_cast<std::size_t>(sz));
    if (!ifs.read(reinterpret_cast<char*>(out->data()), static_cast<std::streamsize>(sz))) {
        out->clear();
        return false;
    }
    return true;
}

// 释放接口指针并置空（COM 安全释放）
// Release an interface pointer and null it out (safe COM release)
template <typename T>
void SafeRelease(T** pp) {
    if (pp && *pp) {
        (*pp)->Release();
        *pp = nullptr;
    }
}

} // namespace 匿名命名空间结束
// anonymous namespace end

// 单例访问
// Singleton access
bool FontLoader::CopyGameFont(wchar_t* family, uint32_t capacity, void** collection) const {
    if (!collection) return false;
    *collection = nullptr;
    if (!family || !capacity) return false;
    family[0] = 0;
    std::unique_lock<std::mutex> lock(m_mutex, std::try_to_lock);
    if (!lock.owns_lock() || !m_fontCollection || m_currentFamily.empty() || m_currentFamily.size() >= capacity) return false;
    UINT32 index = 0;
    BOOL exists = FALSE;
    if (FAILED(m_fontCollection->FindFamilyName(m_currentFamily.c_str(), &index, &exists)) || !exists) return false;
    std::copy(m_currentFamily.begin(), m_currentFamily.end(), family);
    family[m_currentFamily.size()] = 0;
    m_fontCollection->AddRef();
    *collection = static_cast<IDWriteFontCollection*>(m_fontCollection);
    return true;
}

bool FontLoader::CopyGameFontBytes(std::wstring& family, std::vector<std::uint8_t>& bytes) const {
    std::unique_lock lock(m_mutex, std::try_to_lock);
    if (!lock.owns_lock()) return false;
    for (const auto& [key, font] : m_loadedFonts) {
        if (font.familyName != m_currentFamily || font.ttfBytes.empty()) continue;
        family = font.familyName;
        bytes = font.ttfBytes;
        return true;
    }
    return false;
}

FontLoader& FontLoader::Instance() {
    static FontLoader s_instance;
    return s_instance;
}

// 初始化字体加载器：注册 DirectWrite 内存字体加载器，定位游戏根目录并索引字体归档
// Initialize the font loader: register the DirectWrite in-memory font loader, locate the game root, and index the font archives
bool FontLoader::Initialize(HMODULE selfModule, IDWriteFactory* dwriteFactory, const std::filesystem::path& gameRootOverride) {
    (void)selfModule;
    std::lock_guard<std::mutex> lock(m_mutex);

    // 升级到 IDWriteFactory5 并注册内存字体文件加载器（幂等，只执行一次）
    // Upgrade to IDWriteFactory5 and register the in-memory font file loader (idempotent, runs once)
    if (dwriteFactory && !m_dwriteFactory5) {
        if (SUCCEEDED(dwriteFactory->QueryInterface(__uuidof(IDWriteFactory5),
                                                    reinterpret_cast<void**>(&m_dwriteFactory5))) &&
            m_dwriteFactory5) {
            if (SUCCEEDED(m_dwriteFactory5->CreateInMemoryFontFileLoader(&m_memFontLoader)) &&
                m_memFontLoader) {
                if (SUCCEEDED(m_dwriteFactory5->RegisterFontFileLoader(m_memFontLoader))) {
                    m_loaderRegistered = true;
                } else {
                    SafeRelease(&m_memFontLoader);
                }
            }
        }
    }

    // 已初始化且未给定新的游戏根目录：仅在需要时重建字体集合后直接返回
    // Already initialized with no new game root: rebuild the font collection if needed, then return
    if (m_initialized && gameRootOverride.empty()) {
        if (!m_loadedFonts.empty() && !m_fontCollection) {
            RebuildDWriteFontCollection();
        }
        return true;
    }

    // 显式给定游戏根目录时，重置缓存的当前语言/字体族
    // When a game root is explicitly given, reset the cached current language/family
    if (!gameRootOverride.empty()) {
        m_gameRoot = gameRootOverride;
        m_currentLang.clear();
        m_currentFamily.clear();
    } else {
        // 未给定时从自身模块路径推断游戏根目录
        // When not given, infer the game root from our own module path
        wchar_t exePath[MAX_PATH] = {};
        if (GetModuleFileNameW(nullptr, exePath, MAX_PATH)) {
            fs::path p(exePath);
            // 模块位于 <root>/bin64 下时，游戏根目录是其上一级
            // If the module lives under <root>/bin64, the game root is its parent
            if (LowerWide(p.parent_path().filename().wstring()) == L"bin64") {
                m_gameRoot = p.parent_path().parent_path();
            } else {
                m_gameRoot = p.parent_path();
            }
        }
    }

    IndexGameFontArchives();
    m_initialized = true;
    LogInfo("FontLoader initialized: game_root=%ls indexed_fonts=%zu dwrite5=%d",
            m_gameRoot.c_str(), m_archiveEntries.size(), m_loaderRegistered ? 1 : 0);
    return true;
}

// 关闭加载器：注销 DWrite 字体加载器、移除 GDI 内存字体、清空索引与缓存
// Shut down the loader: unregister the DWrite font loader, remove GDI memory fonts, clear the index and caches
void FontLoader::Shutdown() {
    std::lock_guard<std::mutex> lock(m_mutex);
    SafeRelease(&m_fontCollection);
    if (m_loaderRegistered && m_dwriteFactory5 && m_memFontLoader) {
        m_dwriteFactory5->UnregisterFontFileLoader(m_memFontLoader);
    }
    m_loaderRegistered = false;
    SafeRelease(&m_memFontLoader);
    SafeRelease(&m_dwriteFactory5);

    for (auto& [key, font] : m_loadedFonts) {
        if (font.gdiFontHandle) {
            RemoveFontMemResourceEx(font.gdiFontHandle);
            font.gdiFontHandle = nullptr;
        }
    }
    m_loadedFonts.clear();
    m_archiveEntries.clear();
    m_currentLang.clear();
    m_currentFamily.clear();
    m_revision.fetch_add(1, std::memory_order_release);
    m_initialized = false;
}

// 扫描游戏归档目录的 0.pamt 索引，收集 ui/fonts 下 .ttf/.otf 的归档条目
// Scan the 0.pamt index of each game archive directory and collect .ttf/.otf entries under ui/fonts
bool FontLoader::IndexGameFontArchives() {
    m_archiveEntries.clear();
    if (m_gameRoot.empty()) return false;

    // 优先检查 0012，再兜底扫描游戏根目录下的 4 位数字归档目录（仅索引 ui/fonts/*.ttf）
    // Prefer the 0012 directory first, then fall back to scanning 4-digit archive directories under the game root (only ui/fonts/*.ttf are indexed)
    std::vector<fs::path> archiveDirs;
    const fs::path preferred = m_gameRoot / L"0012";
    std::error_code ec;
    if (fs::is_directory(preferred, ec)) {
        archiveDirs.push_back(preferred);
    }
    for (fs::directory_iterator it(m_gameRoot, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code sec;
        if (!it->is_directory(sec)) continue;
        const std::wstring name = it->path().filename().wstring();
        if (name.size() != 4u || name == L"0012") continue;
        if (std::all_of(name.begin(), name.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; })) {
            archiveDirs.push_back(it->path());
        }
    }

    for (const fs::path& dir : archiveDirs) {
        const fs::path pamtPath = dir / L"0.pamt";
        std::vector<std::uint8_t> bytes;
        if (!ReadFileBounded(pamtPath, kMaximumPamtBytes, &bytes) || bytes.size() < 32u) {
            continue;
        }
        // 校验头部校验和（自定义哈希），确认真实的游戏 .pamt 格式
        // Verify the header checksum (custom hash) to confirm a genuine game .pamt
        std::uint32_t storedChecksum = 0;
        if (!ReadU32(bytes, 0u, &storedChecksum) ||
            HashPamt(std::string_view(reinterpret_cast<const char*>(bytes.data() + 12u),
                                      bytes.size() - 12u), 0x000c5edeu) != storedChecksum) {
            continue;
        }
        std::uint16_t chunkCount = 0;
        // chunk 数量上限 4096，防止损坏数据造成超大分配
        // Cap chunk count at 4096 so corrupt data cannot trigger huge allocations
        if (!ReadU16(bytes, 4u, &chunkCount) || chunkCount > 4096u) continue;
        std::size_t cursor = 12u;
        std::unordered_map<std::uint16_t, std::uint32_t> chunkSizes;
        bool ok = true;
        // 读取 chunk 表：cid -> chunk 字节大小，后续用于校验 .paz 内偏移
        // Read the chunk table: cid -> chunk byte size, used later to validate offsets inside the .paz
        for (std::uint16_t i = 0; i < chunkCount; ++i) {
            std::uint32_t cid = 0, cchk = 0, csz = 0;
            if (!ReadU32(bytes, cursor, &cid) || !ReadU32(bytes, cursor + 4u, &cchk) ||
                !ReadU32(bytes, cursor + 8u, &csz) || cid > 0xffffu) {
                ok = false;
                break;
            }
            chunkSizes[static_cast<std::uint16_t>(cid)] = csz;
            cursor += 12u;
        }
        if (!ok) continue;

        std::uint32_t dtrieLen = 0, ftrieLen = 0;
        PamtPathRecordMap dtrie, ftrie;
        if (!ReadU32(bytes, cursor, &dtrieLen)) continue;
        cursor += 4u;
        if (!ParsePamtPathRecords(bytes, &cursor, dtrieLen, &dtrie)) continue;
        if (!ReadU32(bytes, cursor, &ftrieLen)) continue;
        cursor += 4u;
        if (!ParsePamtPathRecords(bytes, &cursor, ftrieLen, &ftrie)) continue;

        std::uint32_t dirCount = 0;
        if (!ReadU32(bytes, cursor, &dirCount)) continue;
        cursor += 4u;
        // 目录区间：路径 + 起始文件下标 + 文件数量
        // Directory range: path + first file index + file count
        struct DirRange { std::string path; std::uint32_t first; std::uint32_t count; };
        std::vector<DirRange> dirs;
        dirs.reserve(dirCount);
        // 目录表：每项含路径引用和文件区间 [first, first+count)
        // Directory table: each entry holds a path reference and a file range [first, first+count)
        for (std::uint32_t i = 0; i < dirCount; ++i) {
            std::uint32_t dh = 0, ff = 0, fc = 0;
            std::int32_t noff = -1;
            if (!ReadU32(bytes, cursor, &dh) || !ReadI32(bytes, cursor + 4u, &noff) ||
                !ReadU32(bytes, cursor + 8u, &ff) || !ReadU32(bytes, cursor + 12u, &fc)) {
                ok = false;
                break;
            }
            DirRange dr{{}, ff, fc};
            if (noff >= 0) dr.path = RestorePamtPath(dtrie, static_cast<std::uint32_t>(noff));
            dirs.push_back(std::move(dr));
            cursor += 16u;
        }
        if (!ok) continue;

        std::uint32_t fileCount = 0;
        // 文件数量上限 400 万（防御性上限）
        // Cap file count at 4,000,000 (defensive limit)
        if (!ReadU32(bytes, cursor, &fileCount) || fileCount > 4000000u) continue;
        cursor += 4u;
        const std::size_t fileTableOff = cursor;
        const std::size_t fileTableBytes = static_cast<std::size_t>(fileCount) * 20u;
        if (!InRange(bytes, fileTableOff, fileTableBytes)) continue;

        // 建立 file -> dir 的反查表
        // Build the file -> directory reverse lookup
        std::vector<std::int32_t> fileDirs(fileCount, -1);
        for (std::size_t di = 0; di < dirs.size(); ++di) {
            const std::uint64_t end = static_cast<std::uint64_t>(dirs[di].first) + dirs[di].count;
            if (end > fileCount) { ok = false; break; }
            for (std::uint32_t fi = dirs[di].first; fi < end; ++fi) {
                fileDirs[fi] = static_cast<std::int32_t>(di);
            }
        }
        if (!ok) continue;

        std::vector<std::string> exts;
        if (!ParsePamtExtensions(bytes, fileTableOff + fileTableBytes, &exts, fileCount == 0u)) continue;

        // 文件表：每项 20 字节（名称引用、数据偏移、压缩/原始大小、chunk id、flags、扩展名索引）
        // File table: 20 bytes per entry (name ref, data offset, compressed/original size, chunk id, flags, extension index)
        for (std::uint32_t fi = 0; fi < fileCount; ++fi) {
            const std::size_t off = fileTableOff + static_cast<std::size_t>(fi) * 20u;
            std::int32_t noff = -1;
            std::uint32_t poff = 0, csz = 0, osz = 0;
            std::uint16_t cid = 0;
            if (!ReadI32(bytes, off, &noff) || !ReadU32(bytes, off + 4u, &poff) ||
                !ReadU32(bytes, off + 8u, &csz) || !ReadU32(bytes, off + 12u, &osz) ||
                !ReadU16(bytes, off + 16u, &cid)) {
                break;
            }
            const std::uint8_t flags = bytes[off + 18u];
            const std::uint8_t eidx = bytes[off + 19u];
            if (noff < 0 || eidx == 0u || eidx > exts.size()) continue;
            const std::int32_t di = fileDirs[fi];
            if (di < 0) continue;
            const std::string& dp = dirs[static_cast<std::size_t>(di)].path;
            // 只保留 ui/fonts 目录下的文件
            // Keep only files under the ui/fonts directory
            if (LowerAscii(dp) != "ui/fonts") continue;
            const std::string ext = LowerAscii(exts[static_cast<std::size_t>(eidx - 1u)]);
            // 只接受 .ttf/.otf 字体扩展名
            // Accept only .ttf/.otf font extensions
            if (ext != ".ttf" && ext != ".otf") continue;

            // 校验数据偏移与长度落在对应 .paz chunk 内
            // Validate that the data offset and size fit inside the referenced .paz chunk
            const auto chunkIt = chunkSizes.find(cid);
            if (chunkIt == chunkSizes.end() || poff > chunkIt->second || csz > chunkIt->second - poff) continue;

            const std::string fn = RestorePamtPath(ftrie, static_cast<std::uint32_t>(noff));
            if (fn.empty()) continue;
            const std::string fullPath = LowerAscii(dp + "/" + fn + ext);
            FontArchiveEntry entry;
            entry.pazIndex = cid;
            entry.offset = poff;
            entry.compressedSize = csz;
            entry.originalSize = osz;
            entry.flags = flags;
            entry.archiveDirectory = dir;
            m_archiveEntries.try_emplace(fullPath, std::move(entry));
        }

        if (!m_archiveEntries.empty()) {
            // 已在当前归档目录定位到 ui/fonts 字体表，无需继续扫描其他目录
            // ui/fonts font table found in this archive directory; no need to scan further directories
            break;
        }
    }

    return !m_archiveEntries.empty();
}

// 从游戏 .paz 归档按资源路径取出字体字节（支持未压缩 flags==0 与 LZ4 压缩 flags==2）
// Load font bytes from the game's .paz archive by resource path (supports raw flags==0 and LZ4 flags==2)
bool FontLoader::LoadFontFromArchive(const std::string& resourcePath,
                                     std::vector<std::uint8_t>* outBytes) const {
    if (!outBytes) return false;
    outBytes->clear();

    const auto it = m_archiveEntries.find(LowerAscii(resourcePath));
    if (it == m_archiveEntries.end()) return false;
    const FontArchiveEntry& e = it->second;
    if (e.originalSize == 0 || e.originalSize > kMaximumFontBytes ||
        e.compressedSize == 0 || e.compressedSize > kMaximumFontBytes) {
        return false;
    }

    // 字体数据位于 <归档目录>/<chunk id>.paz 内
    // The font data lives in <archive dir>/<chunk id>.paz
    const fs::path pazPath = e.archiveDirectory / (std::to_wstring(e.pazIndex) + L".paz");
    std::ifstream ifs(pazPath, std::ios::binary);
    if (!ifs) return false;
    ifs.seekg(static_cast<std::streamoff>(e.offset), std::ios::beg);
    if (!ifs) return false;

    std::vector<std::uint8_t> raw(e.compressedSize);
    if (!ifs.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(raw.size()))) {
        return false;
    }

    // flags==0 且压缩大小等于原始大小：未压缩存储，直接返回
    // flags==0 with equal sizes: stored raw, return as-is
    if (e.flags == 0u && e.compressedSize == e.originalSize) {
        *outBytes = std::move(raw);
        return true;
    }
    // flags==2：LZ4 压缩块，解压后返回
    // flags==2: LZ4-compressed block, decompress before returning
    if (e.flags == 2u) {
        return Lz4Decompress(raw, e.originalSize, outBytes);
    }
    return false;
}

// 把一份 TTF 字节注册为内存字体：DWrite 内存加载器解析字体族名，同时注册 GDI 私有字体
// Register a TTF blob as an in-memory font: the DWrite memory loader resolves the family name and a GDI private font is added too
bool FontLoader::RegisterMemoryFont(const std::string& cacheKey,
                                    std::vector<std::uint8_t>&& ttfBytes,
                                    std::wstring* outFamily) {
    // TTF 头部至少 12 字节（offset table）
    // A TTF header is at least 12 bytes (offset table)
    if (ttfBytes.size() < 12u) return false;

    LoadedMemoryFont font;
    font.ttfBytes = std::move(ttfBytes);

    // 1. 通过 DirectWrite 内存加载器解析真实字体族名，零磁盘写入
    // 1. Resolve the real font family name via the DirectWrite in-memory loader (zero disk writes)
    if (m_dwriteFactory5 && m_memFontLoader && m_loaderRegistered) {
        IDWriteFontFile* fontFile = nullptr;
        HRESULT hr = m_memFontLoader->CreateInMemoryFontFileReference(
            m_dwriteFactory5,
            font.ttfBytes.data(),
            static_cast<UINT32>(font.ttfBytes.size()),
            nullptr,
            &fontFile
        );
        if (SUCCEEDED(hr) && fontFile) {
            BOOL isSupported = FALSE;
            DWRITE_FONT_FILE_TYPE fileType = DWRITE_FONT_FILE_TYPE_UNKNOWN;
            DWRITE_FONT_FACE_TYPE faceType = DWRITE_FONT_FACE_TYPE_UNKNOWN;
            UINT32 faceCount = 0;
            if (SUCCEEDED(fontFile->Analyze(&isSupported, &fileType, &faceType, &faceCount)) &&
                isSupported && faceCount > 0) {
                IDWriteFontFace3* face3 = nullptr;
                IDWriteFontFaceReference* faceRef = nullptr;
                if (SUCCEEDED(m_dwriteFactory5->CreateFontFaceReference(fontFile, 0, DWRITE_FONT_SIMULATIONS_NONE, &faceRef)) &&
                    faceRef) {
                    if (SUCCEEDED(faceRef->CreateFontFace(&face3)) && face3) {
                        IDWriteLocalizedStrings* names = nullptr;
                        if (SUCCEEDED(face3->GetFamilyNames(&names)) && names && names->GetCount() > 0) {
                            UINT32 idx = 0;
                            BOOL exists = FALSE;
                            // 优先取 en-us 语言名；找不到则退回第 0 个
                            // Prefer the en-us locale name; fall back to index 0 if absent
                            if (FAILED(names->FindLocaleName(L"en-us", &idx, &exists)) || !exists) {
                                idx = 0;
                            }
                            UINT32 len = 0;
                            if (SUCCEEDED(names->GetStringLength(idx, &len)) && len > 0) {
                                std::wstring fam(len + 1u, L'\0');
                                if (SUCCEEDED(names->GetString(idx, fam.data(), len + 1u))) {
                                    fam.resize(len);
                                    font.familyName = std::move(fam);
                                }
                            }
                            names->Release();
                        }
                        face3->Release();
                    }
                    faceRef->Release();
                }
            }
            fontFile->Release();
        }
    }

    // 2. 同时通过 AddFontMemResourceEx 注册到进程私有 GDI 字体表，确保旧版调用路径也可用
    // 2. Also register via AddFontMemResourceEx into the process-private GDI font table so legacy call paths work too
    DWORD installedCount = 0;
    font.gdiFontHandle = AddFontMemResourceEx(
        font.ttfBytes.data(),
        static_cast<DWORD>(font.ttfBytes.size()),
        nullptr,
        &installedCount
    );

    // 字体族名与 GDI 句柄都失败时才判定注册失败
    // Registration fails only if both family resolution and the GDI handle failed
    if (font.familyName.empty() && !font.gdiFontHandle) {
        return false;
    }

    if (outFamily) *outFamily = font.familyName;
    m_loadedFonts[cacheKey] = std::move(font);
    RebuildDWriteFontCollection();
    return true;
}

// 用所有已加载的内存字体重建 DirectWrite 字体集合（先释放旧集合）
// Rebuild the DirectWrite font collection from all loaded in-memory fonts (releasing the old one first)
void FontLoader::RebuildDWriteFontCollection() {
    SafeRelease(&m_fontCollection);
    if (!m_dwriteFactory5 || !m_memFontLoader || !m_loaderRegistered || m_loadedFonts.empty()) {
        return;
    }

    IDWriteFontSetBuilder1* builder = nullptr;
    if (FAILED(m_dwriteFactory5->CreateFontSetBuilder(&builder)) || !builder) {
        return;
    }

    bool anyAdded = false;
    for (const auto& [key, font] : m_loadedFonts) {
        IDWriteFontFile* fontFile = nullptr;
        if (SUCCEEDED(m_memFontLoader->CreateInMemoryFontFileReference(
                m_dwriteFactory5,
                font.ttfBytes.data(),
                static_cast<UINT32>(font.ttfBytes.size()),
                nullptr,
                &fontFile)) && fontFile) {
            if (SUCCEEDED(builder->AddFontFile(fontFile))) {
                anyAdded = true;
            }
            fontFile->Release();
        }
    }

    if (anyAdded) {
        IDWriteFontSet* fontSet = nullptr;
        if (SUCCEEDED(builder->CreateFontSet(&fontSet)) && fontSet) {
            m_dwriteFactory5->CreateFontCollectionFromFontSet(fontSet, &m_fontCollection);
            fontSet->Release();
        }
    }
    builder->Release();
}

// 获取当前的 DWrite 字体集合（可能为空）
// Get the current DWrite font collection (may be null)
Microsoft::WRL::ComPtr<IDWriteFontCollection> FontLoader::GetFontCollection() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return Microsoft::WRL::ComPtr<IDWriteFontCollection>(m_fontCollection);
}

// 已注册为内存字体的数量
// Number of fonts registered as in-memory fonts
std::size_t FontLoader::GetLoadedGameFontCount() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_loadedFonts.size();
}

// 按语言代码返回系统回退字体族名（无可用游戏字体时使用）
// Return a system fallback font family for a language code (used when no game font is available)
std::wstring FontLoader::GetFallbackFontFamily(const std::string& langCode) const {
    const std::string code = LowerAscii(langCode);
    if (code == "zho-cn" || code == "zh-cn" || code == "chinese") return L"Microsoft YaHei UI";
    if (code == "zho-tw" || code == "zh-tw") return L"Microsoft JhengHei UI";
    if (code == "kor" || code == "ko") return L"Malgun Gothic";
    if (code == "jpn" || code == "ja") return L"Meiryo";
    return L"Segoe UI";
}

// 解析当前语言对应的字体族名：优先游戏内嵌字体，失败回退系统字体
// Resolve the font family for a language: prefer the embedded game font, fall back to a system font on failure
std::wstring FontLoader::ResolveFontFamilyForLanguage(const std::string& langCode) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::string code = LowerAscii(langCode.empty() ? "zho-cn" : langCode);
    // 语言未变且已有缓存结果，直接返回
    // Language unchanged and a cached family exists: return it directly
    if (code == m_currentLang && !m_currentFamily.empty()) {
        return m_currentFamily;
    }

    // 优先按当前游戏语言加载 ui/fonts/basefont_<lang>.ttf，其次回退 ui/fonts/basefont.ttf
    // Prefer ui/fonts/basefont_<lang>.ttf for the current game language, then fall back to ui/fonts/basefont.ttf
    const std::string primaryKey = "ui/fonts/basefont_" + code + ".ttf";
    const std::string fallbackKey = "ui/fonts/basefont.ttf";

    // 尝试某个归档键：已加载则直接使用，否则从归档读取并注册为内存字体
    // Try one archive key: reuse it if already loaded, otherwise read from the archive and register an in-memory font
    auto tryUseKey = [&](const std::string& resKey) -> bool {
        if (auto it = m_loadedFonts.find(resKey); it != m_loadedFonts.end() && !it->second.familyName.empty()) {
            m_currentFamily = it->second.familyName;
            return true;
        }
        std::vector<std::uint8_t> ttf;
        if (LoadFontFromArchive(resKey, &ttf)) {
            std::wstring family;
            if (RegisterMemoryFont(resKey, std::move(ttf), &family) && !family.empty()) {
                m_currentFamily = family;
                LogInfo("Loaded game font from archive in-memory: %s -> %ls", resKey.c_str(), family.c_str());
                return true;
            }
        }
        return false;
    };

    // 两个游戏字体都不可用时使用系统回退字体
    // Use the system fallback font when neither game font is available
    if (!tryUseKey(primaryKey) && !tryUseKey(fallbackKey)) {
        m_currentFamily = GetFallbackFontFamily(code);
        LogInfo("Using system fallback font for '%s': %ls", code.c_str(), m_currentFamily.c_str());
    }

    m_currentLang = code;
    m_revision.fetch_add(1, std::memory_order_release);
    return m_currentFamily;
}

} // namespace cmm 命名空间结束
// end of namespace cmm
