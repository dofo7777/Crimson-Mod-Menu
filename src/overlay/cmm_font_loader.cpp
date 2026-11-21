#include "cmm_font_loader.h"
#include "../core/cmm_log.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <limits>
#include <string_view>

namespace fs = std::filesystem;

namespace cmm {
namespace {

constexpr std::size_t kMaximumPamtBytes = 64u * 1024u * 1024u;
constexpr std::size_t kMaximumFontBytes = 32u * 1024u * 1024u;

std::string LowerAscii(std::string_view input) {
    std::string out(input);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return out;
}

std::wstring LowerWide(std::wstring input) {
    for (wchar_t& ch : input) {
        ch = static_cast<wchar_t>(towlower(ch));
    }
    return input;
}

bool InRange(const std::vector<std::uint8_t>& bytes, std::size_t offset, std::size_t length) {
    return offset <= bytes.size() && length <= bytes.size() - offset;
}

bool ReadU16(const std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint16_t* out) {
    if (!out || !InRange(bytes, offset, 2u)) return false;
    *out = static_cast<std::uint16_t>(bytes[offset]) |
           (static_cast<std::uint16_t>(bytes[offset + 1u]) << 8u);
    return true;
}

bool ReadU32(const std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t* out) {
    if (!out || !InRange(bytes, offset, 4u)) return false;
    *out = static_cast<std::uint32_t>(bytes[offset]) |
           (static_cast<std::uint32_t>(bytes[offset + 1u]) << 8u) |
           (static_cast<std::uint32_t>(bytes[offset + 2u]) << 16u) |
           (static_cast<std::uint32_t>(bytes[offset + 3u]) << 24u);
    return true;
}

bool ReadI32(const std::vector<std::uint8_t>& bytes, std::size_t offset, std::int32_t* out) {
    std::uint32_t raw = 0;
    if (!out || !ReadU32(bytes, offset, &raw)) return false;
    std::memcpy(out, &raw, sizeof(raw));
    return true;
}

std::uint32_t RotatePamtHash(std::uint32_t value, unsigned count) {
    return (value << count) | (value >> (32u - count));
}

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
    const auto mix = [&]() {
        a -= c; a ^= RotatePamtHash(c, 4);  c += b;
        b -= a; b ^= RotatePamtHash(a, 6);  a += c;
        c -= b; c ^= RotatePamtHash(b, 8);  b += a;
        a -= c; a ^= RotatePamtHash(c, 16); c += b;
        b -= a; b ^= RotatePamtHash(a, 19); a += c;
        c -= b; c ^= RotatePamtHash(b, 4);  b += a;
    };
    while (data.size() - offset > 12u) {
        a += wordAt(offset);
        b += wordAt(offset + 4u);
        c += wordAt(offset + 8u);
        mix();
        offset += 12u;
    }
    for (std::size_t i = offset; i < data.size(); ++i) {
        const std::uint32_t val = static_cast<unsigned char>(data[i]);
        const std::size_t tail = i - offset;
        if (tail < 4u)      a += val << (tail * 8u);
        else if (tail < 8u) b += val << ((tail - 4u) * 8u);
        else                c += val << ((tail - 8u) * 8u);
    }
    c ^= b; c -= RotatePamtHash(b, 14);
    a ^= c; a -= RotatePamtHash(c, 11);
    b ^= a; b -= RotatePamtHash(a, 25);
    c ^= b; c -= RotatePamtHash(b, 16);
    a ^= c; a -= RotatePamtHash(c, 4);
    b ^= a; b -= RotatePamtHash(a, 14);
    c ^= b; c -= RotatePamtHash(b, 24);
    return c;
}

struct PamtPathRecord {
    std::uint32_t parent = 0xffffffffu;
    std::string   name;
};

using PamtPathRecordMap = std::unordered_map<std::uint32_t, PamtPathRecord>;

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

std::string RestorePamtPath(const PamtPathRecordMap& records, std::uint32_t ref) {
    std::vector<std::string_view> parts;
    while (ref != 0xffffffffu && parts.size() < 4096u) {
        const auto it = records.find(ref);
        if (it == records.end()) return {};
        parts.push_back(it->second.name);
        ref = it->second.parent;
    }
    if (ref != 0xffffffffu) return {};
    std::string out;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
        out.append(it->data(), it->size());
    }
    return out;
}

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
bool Lz4Decompress(const std::vector<std::uint8_t>& input,
                   std::size_t expectedSize,
                   std::vector<std::uint8_t>* output) {
    if (!output || expectedSize == 0 || expectedSize > kMaximumFontBytes) return false;
    output->assign(expectedSize, 0);
    std::size_t source = 0;
    std::size_t target = 0;
    while (source < input.size()) {
        const std::uint8_t token = input[source++];
        std::size_t literal = token >> 4u;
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

template <typename T>
void SafeRelease(T** pp) {
    if (pp && *pp) {
        (*pp)->Release();
        *pp = nullptr;
    }
}

} // namespace

FontLoader& FontLoader::Instance() {
    static FontLoader s_instance;
    return s_instance;
}

bool FontLoader::Initialize(HMODULE selfModule, IDWriteFactory* dwriteFactory, const std::filesystem::path& gameRootOverride) {
    (void)selfModule;
    std::lock_guard<std::mutex> lock(m_mutex);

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

    if (m_initialized && gameRootOverride.empty()) {
        if (!m_loadedFonts.empty() && !m_fontCollection) {
            RebuildDWriteFontCollection();
        }
        return true;
    }

    if (!gameRootOverride.empty()) {
        m_gameRoot = gameRootOverride;
        m_currentLang.clear();
        m_currentFamily.clear();
    } else {
        wchar_t exePath[MAX_PATH] = {};
        if (GetModuleFileNameW(nullptr, exePath, MAX_PATH)) {
            fs::path p(exePath);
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
    m_initialized = false;
}

bool FontLoader::IndexGameFontArchives() {
    m_archiveEntries.clear();
    if (m_gameRoot.empty()) return false;

    // 优先检查 0012，再兜底扫描游戏根目录下的 4 位数字归档目录（仅索引 ui/fonts/*.ttf）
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
        std::uint32_t storedChecksum = 0;
        if (!ReadU32(bytes, 0u, &storedChecksum) ||
            HashPamt(std::string_view(reinterpret_cast<const char*>(bytes.data() + 12u),
                                      bytes.size() - 12u), 0x000c5edeu) != storedChecksum) {
            continue;
        }
        std::uint16_t chunkCount = 0;
        if (!ReadU16(bytes, 4u, &chunkCount) || chunkCount > 4096u) continue;
        std::size_t cursor = 12u;
        std::unordered_map<std::uint16_t, std::uint32_t> chunkSizes;
        bool ok = true;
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
        struct DirRange { std::string path; std::uint32_t first; std::uint32_t count; };
        std::vector<DirRange> dirs;
        dirs.reserve(dirCount);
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
        if (!ReadU32(bytes, cursor, &fileCount) || fileCount > 4000000u) continue;
        cursor += 4u;
        const std::size_t fileTableOff = cursor;
        const std::size_t fileTableBytes = static_cast<std::size_t>(fileCount) * 20u;
        if (!InRange(bytes, fileTableOff, fileTableBytes)) continue;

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
            if (LowerAscii(dp) != "ui/fonts") continue;
            const std::string ext = LowerAscii(exts[static_cast<std::size_t>(eidx - 1u)]);
            if (ext != ".ttf" && ext != ".otf") continue;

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
            break; // 已在当前归档目录定位到 ui/fonts 字体表，无需继续扫描其他目录
        }
    }

    return !m_archiveEntries.empty();
}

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

    const fs::path pazPath = e.archiveDirectory / (std::to_wstring(e.pazIndex) + L".paz");
    std::ifstream ifs(pazPath, std::ios::binary);
    if (!ifs) return false;
    ifs.seekg(static_cast<std::streamoff>(e.offset), std::ios::beg);
    if (!ifs) return false;

    std::vector<std::uint8_t> raw(e.compressedSize);
    if (!ifs.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(raw.size()))) {
        return false;
    }

    if (e.flags == 0u && e.compressedSize == e.originalSize) {
        *outBytes = std::move(raw);
        return true;
    }
    if (e.flags == 2u) {
        return Lz4Decompress(raw, e.originalSize, outBytes);
    }
    return false;
}

bool FontLoader::RegisterMemoryFont(const std::string& cacheKey,
                                    std::vector<std::uint8_t>&& ttfBytes,
                                    std::wstring* outFamily) {
    if (ttfBytes.size() < 12u) return false;

    LoadedMemoryFont font;
    font.ttfBytes = std::move(ttfBytes);

    // 1. 通过 DirectWrite 内存加载器解析真实字体族名，零磁盘写入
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
    DWORD installedCount = 0;
    font.gdiFontHandle = AddFontMemResourceEx(
        font.ttfBytes.data(),
        static_cast<DWORD>(font.ttfBytes.size()),
        nullptr,
        &installedCount
    );

    if (font.familyName.empty() && !font.gdiFontHandle) {
        return false;
    }

    if (outFamily) *outFamily = font.familyName;
    m_loadedFonts[cacheKey] = std::move(font);
    RebuildDWriteFontCollection();
    return true;
}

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

IDWriteFontCollection* FontLoader::GetFontCollection() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_fontCollection;
}

std::size_t FontLoader::GetLoadedGameFontCount() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_loadedFonts.size();
}

std::wstring FontLoader::GetFallbackFontFamily(const std::string& langCode) const {
    const std::string code = LowerAscii(langCode);
    if (code == "zho-cn" || code == "zh-cn" || code == "chinese") return L"Microsoft YaHei UI";
    if (code == "zho-tw" || code == "zh-tw") return L"Microsoft JhengHei UI";
    if (code == "kor" || code == "ko") return L"Malgun Gothic";
    if (code == "jpn" || code == "ja") return L"Meiryo";
    return L"Segoe UI";
}

std::wstring FontLoader::ResolveFontFamilyForLanguage(const std::string& langCode) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::string code = LowerAscii(langCode.empty() ? "zho-cn" : langCode);
    if (code == m_currentLang && !m_currentFamily.empty()) {
        return m_currentFamily;
    }

    // 优先按当前游戏语言加载 ui/fonts/basefont_<lang>.ttf，其次回退 ui/fonts/basefont.ttf
    const std::string primaryKey = "ui/fonts/basefont_" + code + ".ttf";
    const std::string fallbackKey = "ui/fonts/basefont.ttf";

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

    if (!tryUseKey(primaryKey) && !tryUseKey(fallbackKey)) {
        m_currentFamily = GetFallbackFontFamily(code);
        LogInfo("Using system fallback font for '%s': %ls", code.c_str(), m_currentFamily.c_str());
    }

    m_currentLang = code;
    return m_currentFamily;
}

} // namespace cmm
