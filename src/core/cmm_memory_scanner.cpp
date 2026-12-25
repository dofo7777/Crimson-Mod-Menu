// 抽象内存与签名扫描引擎实现：支持 IDA 文本模式（含半字节通配符与 | 备选）、原始字节+掩码、PE 节过滤、.pdata 函数边界、RIP 相对解析与 RTTI vtable 索引
// Abstract memory and signature scanner implementation: supports IDA text patterns (nibble wildcards and | alternatives), raw bytes+mask, PE section filters, .pdata function bounds, RIP-relative resolution, and RTTI vtable indexing
#include "cmm_memory_scanner.h"
#include "cmm_cdal_interop.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace cmm::scanner {
namespace {

// 单个签名模式的最大字节数（支持长指令模板）
// Maximum byte length of a single signature pattern (supports long instruction templates)
constexpr std::size_t kMaxPatternBytes = 4096;

// 解析后的签名模式（支持半字节掩码与 memchr 锚点加速）
// Parsed signature pattern supporting nibble masks and memchr anchor acceleration
struct CompiledPattern {
    std::array<std::uint8_t, kMaxPatternBytes> values{};
    std::array<std::uint8_t, kMaxPatternBytes> masks{};
    std::size_t size = 0;
    std::size_t anchor = 0;
};

// 选择较稀有的精确字节作为 memchr 锚点，减少扫描停顿次数
// Pick a less frequent exact byte as the memchr anchor to minimize scan stalls
void SelectBestAnchor(CompiledPattern& pat) noexcept {
    constexpr std::array<std::uint8_t, 14> kCommon = {
        0x00, 0x48, 0x8b, 0x89, 0xff, 0xcc, 0x4c, 0x8d,
        0x24, 0x0f, 0x44, 0xc5, 0xe8, 0x01
    };
    for (std::size_t pos = 0; pos < pat.size; ++pos) {
        if (pat.masks[pos] == 0xff &&
            std::find(kCommon.begin(), kCommon.end(), pat.values[pos]) == kCommon.end()) {
            pat.anchor = pos;
            return;
        }
    }
}

// 解析单条 IDA 风格模式（如 "48 8B C? E8 ?? ?? ?? ??"）
// Parse a single IDA-style pattern (e.g., "48 8B C? E8 ?? ?? ?? ??")
bool ParseIdaPattern(std::string_view text, CompiledPattern& out) noexcept {
    out = {};
    bool anchored = false;
    std::size_t index = 0;
    const auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return c == '?' ? 16 : -1;
    };
    while (index < text.size()) {
        while (index < text.size() && (text[index] == ' ' || text[index] == '\t')) ++index;
        if (index >= text.size()) break;
        if (out.size >= kMaxPatternBytes) return false;
        // 允许单个 '?' 作为整字节通配符
        // Allow a standalone '?' as a full-byte wildcard
        if (text[index] == '?' &&
            (index + 1 >= text.size() || text[index + 1] == ' ' || text[index + 1] == '\t')) {
            out.values[out.size] = 0;
            out.masks[out.size++] = 0;
            ++index;
            continue;
        }
        if (index + 1 >= text.size()) return false;
        const int h = nibble(text[index]);
        const int l = nibble(text[index + 1]);
        index += 2;
        if (h < 0 || l < 0) return false;
        const std::uint8_t mask = static_cast<std::uint8_t>((h == 16 ? 0x00 : 0xf0) | (l == 16 ? 0x00 : 0x0f));
        const std::uint8_t value = static_cast<std::uint8_t>((((h & 0x0f) << 4) | (l & 0x0f)) & mask);
        if (mask == 0xff && !anchored) {
            out.anchor = out.size;
            anchored = true;
        }
        out.values[out.size] = value;
        out.masks[out.size++] = mask;
    }
    if (!anchored || out.size == 0) return false;
    SelectBestAnchor(out);
    return true;
}

// 从原始字节与掩码数组编译签名模式（mask 为空表示全字节精确匹配）
// Compile a signature pattern from raw bytes and optional mask (null mask means exact match on all bytes)
bool CompileRawPattern(const std::uint8_t* bytes, const std::uint8_t* mask,
                       std::size_t length, CompiledPattern& out) noexcept {
    out = {};
    if (!bytes || length == 0 || length > kMaxPatternBytes) return false;
    bool anchored = false;
    for (std::size_t i = 0; i < length; ++i) {
        const std::uint8_t m = mask ? mask[i] : 0xff;
        const std::uint8_t v = static_cast<std::uint8_t>(bytes[i] & m);
        if (m == 0xff && !anchored) {
            out.anchor = i;
            anchored = true;
        }
        out.values[i] = v;
        out.masks[i] = m;
    }
    out.size = length;
    if (!anchored) return false;
    SelectBestAnchor(out);
    return true;
}

// 逐字节按掩码比对候选位置
// Compare a candidate location byte-by-byte using masks
bool PatternMatchesAt(const std::uint8_t* candidate, const CompiledPattern& pat) noexcept {
    for (std::size_t i = 0; i < pat.size; ++i) {
        if ((candidate[i] & pat.masks[i]) != pat.values[i]) return false;
    }
    return true;
}

// 在 CDAL 已加载时优先读取其保存的原始字节，否则通过 ReadProcessMemory 读取。
// Prefer reading original bytes saved by CDAL when loaded; otherwise read through ReadProcessMemory.
bool ReadOriginalMemory(const void* address, void* out, std::size_t size) noexcept {
    if (!address || !out || size == 0) return false;
    // 持有 cdal.dll 模块引用的会话，保证 read_original 调用期间模块不会被卸载。
    // Session holding a cdal.dll module reference so the module cannot be unloaded during the read_original call.
    const cdal_interop::CdalInspectSession cdal;
    if (cdal.HasReadOriginal()) {
        if (cdal.API().read_original(reinterpret_cast<std::uintptr_t>(address), out, size, nullptr) == 0) {
            return true;
        }
    }
    // 实际读取改用 ReadProcessMemory 并校验完整字节数，消除先检查后直接解引用的 TOCTOU 窗口。
    // Perform the actual read through ReadProcessMemory with full byte-count verification to close the TOCTOU window of dereferencing right after a check.
    SIZE_T copied = 0;
    return ReadProcessMemory(GetCurrentProcess(), address, out, size, &copied) && copied == size;
}

// 在已验证可读的 [begin, end) 内扫描模式，收集最多 max_collect 个命中并统计最多 count_limit 次命中；扫描始终在分块读取的副本上进行。
// Scan [begin, end) (already verified readable) on chunked copies read via ReadProcessMemory with full byte-count verification, collecting up to max_collect hits and counting up to count_limit hits.
std::uint32_t ScanReadableRange(const std::uint8_t* begin, const std::uint8_t* end,
                                const CompiledPattern& pat,
                                void** out_matches, std::uint32_t max_collect,
                                std::uint32_t& collected,
                                std::uint32_t count_limit) noexcept {
    if (!begin || !end || end <= begin || pat.size == 0 ||
        static_cast<std::size_t>(end - begin) < pat.size) {
        return 0;
    }
    // 持有 cdal.dll 模块引用的会话，保证扫描期间读取原始字节的函数指针有效。
    // Session holding a cdal.dll module reference so the original-byte function pointers stay valid during the scan.
    const cdal_interop::CdalInspectSession cdal;
    // CDAL 存在活动钩子时分块读取原始字节，使被挂钩函数的序言签名仍可正常匹配。
    // When CDAL has active hooks, read chunked original bytes so prologue signatures still match hooked functions.
    const bool useCdalOriginal = cdal.HasReadOriginal() &&
        (!cdal.API().hook_count || cdal.API().hook_count() > 0);
    constexpr std::size_t kChunkBytes = 65536;
    std::vector<std::uint8_t> chunk(kChunkBytes + pat.size);
    const std::uint8_t anchorByte = pat.values[pat.anchor];
    std::uint32_t count = 0;
    const std::size_t totalBytes = static_cast<std::size_t>(end - begin);
    std::size_t offset = 0;
    while (offset + pat.size <= totalBytes) {
        const std::size_t windowSize = std::min(kChunkBytes + pat.size - 1, totalBytes - offset);
        const std::size_t stepBytes = std::min(kChunkBytes, totalBytes - offset);
        const std::uint8_t* windowPtr = begin + offset;
        bool loaded = false;
        if (useCdalOriginal) {
            loaded = cdal.API().read_original(reinterpret_cast<std::uintptr_t>(windowPtr), chunk.data(), windowSize, nullptr) == 0;
        }
        if (!loaded) {
            SIZE_T copied = 0;
            loaded = ReadProcessMemory(GetCurrentProcess(), windowPtr, chunk.data(), windowSize, &copied) &&
                     copied == windowSize;
        }
        if (!loaded) {
            // 整块无法读取时跳过该块，绝不直接解引用未经读取验证的内存。
            // Skip the chunk entirely when it cannot be read; never dereference memory that was not verified by an actual read.
            offset += stepBytes;
            continue;
        }
        const std::size_t maxStart = std::min(stepBytes, windowSize - pat.size + 1);
        const std::uint8_t* cursor = chunk.data() + pat.anchor;
        const std::uint8_t* limitPtr = chunk.data() + maxStart - 1 + pat.anchor;
        while (cursor <= limitPtr) {
            const auto* hit = static_cast<const std::uint8_t*>(std::memchr(
                cursor, anchorByte, static_cast<std::size_t>(limitPtr - cursor) + 1));
            if (!hit) break;
            const std::size_t localStart = static_cast<std::size_t>((hit - pat.anchor) - chunk.data());
            if (PatternMatchesAt(chunk.data() + localStart, pat)) {
                if (out_matches && collected < max_collect) {
                    out_matches[collected++] = const_cast<std::uint8_t*>(windowPtr + localStart);
                }
                ++count;
                if (count_limit != 0 && count >= count_limit) return count;
            }
            cursor = hit + 1;
        }
        offset += stepBytes;
    }
    return count;
}

// 遍历 PE64 映像的所有可读节
// Iterate over all readable sections in a PE64 image
template <typename Callback>
void ForEachSection(const ImageView& image, Callback&& callback) noexcept {
    if (!image) return;
    const std::uint16_t sectionCount = image.headers->FileHeader.NumberOfSections;
    if (sectionCount == 0 || sectionCount > 96) return;
    const auto* section = IMAGE_FIRST_SECTION(image.headers);
    const auto sectionOffset = static_cast<std::size_t>(
        reinterpret_cast<const std::uint8_t*>(section) - image.base);
    const std::size_t tableBytes = static_cast<std::size_t>(sectionCount) * sizeof(IMAGE_SECTION_HEADER);
    if (sectionOffset > image.size || tableBytes > image.size - sectionOffset ||
        !IsReadableMemory(section, tableBytes)) {
        return;
    }
    for (std::uint16_t index = 0; index < sectionCount; ++index, ++section) {
        const auto size = static_cast<std::size_t>(section->Misc.VirtualSize);
        if (size == 0 || section->VirtualAddress >= image.size ||
            size > image.size - section->VirtualAddress) {
            continue;
        }
        const auto* data = image.base + section->VirtualAddress;
        if (!IsReadableMemory(data, size)) continue;
        callback(*section, data, size);
    }
}

// 判断节名称是否与给定名称匹配（PE 节名最多 8 字节，可能不含结尾零）
// Check whether a PE section name matches the requested name (up to 8 bytes, not guaranteed NUL-terminated)
bool SectionNameEquals(const IMAGE_SECTION_HEADER& section, const char* name) noexcept {
    if (!name || !name[0]) return false;
    char secName[9]{};
    std::memcpy(secName, section.Name, 8);
    return std::strcmp(secName, name) == 0;
}

// UTF-8 模块名转宽字符串
// Convert a UTF-8 module name to wide string
std::wstring Utf8ToWide(const char* utf8) {
    if (!utf8 || !utf8[0]) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
    if (n <= 1) return {};
    // n 含终止 null，必须分配 n 个字符并检查第二次转换的返回值，成功后去掉终止符。
    // n includes the terminating null, so allocate n characters, check the second call's return value, and drop the terminator afterwards.
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    const int written = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out.data(), n);
    if (written <= 0) return {};
    out.resize(static_cast<std::size_t>(written) - 1);
    return out;
}

// 遍历以 '|' 分隔的多备选 IDA 签名字符串
// Iterate over '|'-separated IDA pattern alternatives
template <typename Callback>
void ForEachAlternative(std::string_view alternatives, Callback&& callback) {
    std::size_t begin = 0;
    while (begin <= alternatives.size()) {
        const std::size_t bar = alternatives.find('|', begin);
        const std::size_t end = (bar == std::string_view::npos) ? alternatives.size() : bar;
        CompiledPattern pat;
        if (ParseIdaPattern(alternatives.substr(begin, end - begin), pat)) {
            if (callback(pat)) return;
        }
        if (bar == std::string_view::npos) break;
        begin = bar + 1;
    }
}

// 映像身份戳：PE 头时间戳与基址、大小共同标识一个具体的映射实例，避免卸载后新映像复用旧缓存。
// Image identity stamp: the PE header timestamp together with base and size identifies one concrete mapping so a new image cannot reuse a stale cache after an unload.
std::uint32_t ImageStamp(const ImageView& image) noexcept {
    return image.headers ? image.headers->FileHeader.TimeDateStamp : 0;
}

// MSVC x64 RTTI 索引（按映像缓存，避免多模组重复扫描数据节）
// MSVC x64 RTTI index (cached per image so multiple mods do not rescan data sections)

struct RttiVtableEntry {
    std::string decorated_name;
    const std::uint8_t* vtable = nullptr;
};

struct CachedRttiIndex {
    const std::uint8_t* base = nullptr;
    std::size_t size = 0;
    std::uint32_t stamp = 0;
    std::vector<RttiVtableEntry> entries;
};

std::mutex g_rttiIndexMutex;
std::unordered_map<std::uintptr_t, CachedRttiIndex> g_rttiIndices;

// 校验 MSVC x64 CompleteObjectLocator 结构完整性
// Validate the integrity of an MSVC x64 CompleteObjectLocator structure
bool IsCompleteObjectLocator(const ImageView& image, const std::uint8_t* locator) noexcept {
    if (!image || !locator) return false;
    const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(image.base);
    const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(locator);
    if (address < base || address - base > image.size ||
        image.size - static_cast<std::size_t>(address - base) < 24 ||
        !IsReadableMemory(locator, 24)) {
        return false;
    }
    std::uint32_t signature = 0;
    std::uint32_t typeRva = 0;
    std::uint32_t hierarchyRva = 0;
    std::uint32_t selfRva = 0;
    std::memcpy(&signature, locator, sizeof(signature));
    std::memcpy(&typeRva, locator + 12, sizeof(typeRva));
    std::memcpy(&hierarchyRva, locator + 16, sizeof(hierarchyRva));
    std::memcpy(&selfRva, locator + 20, sizeof(selfRva));
    const std::size_t locatorRva = static_cast<std::size_t>(address - base);
    if (signature != 1 || selfRva != locatorRva ||
        typeRva > image.size || image.size - typeRva < 17 ||
        hierarchyRva > image.size || image.size - hierarchyRva < 16 ||
        !IsReadableMemory(image.base + typeRva + 16, 1)) {
        return false;
    }
    const std::uint8_t* hierarchy = image.base + hierarchyRva;
    if (!IsReadableMemory(hierarchy, 16)) return false;
    std::uint32_t hierarchySig = 0;
    std::uint32_t baseCount = 0;
    std::uint32_t baseArrayRva = 0;
    std::memcpy(&hierarchySig, hierarchy, sizeof(hierarchySig));
    std::memcpy(&baseCount, hierarchy + 8, sizeof(baseCount));
    std::memcpy(&baseArrayRva, hierarchy + 12, sizeof(baseArrayRva));
    return hierarchySig == 0 && baseCount != 0 && baseCount <= 512 &&
           baseArrayRva <= image.size &&
           baseCount <= (image.size - baseArrayRva) / sizeof(std::uint32_t) &&
           IsReadableMemory(image.base + baseArrayRva, baseCount * sizeof(std::uint32_t));
}

// 为指定映像构建或复用 RTTI vtable 索引（调用方需持有 g_rttiIndexMutex）
// Build or reuse the RTTI vtable index for an image (caller must hold g_rttiIndexMutex)
const CachedRttiIndex* GetOrBuildRttiIndexLocked(const ImageView& image) {
    if (!image) return nullptr;
    const auto key = reinterpret_cast<std::uintptr_t>(image.base);
    auto it = g_rttiIndices.find(key);
    if (it != g_rttiIndices.end() && it->second.base == image.base && it->second.size == image.size &&
        it->second.stamp == ImageStamp(image)) {
        return &it->second;
    }

    CachedRttiIndex idx;
    idx.base = image.base;
    idx.size = image.size;
    idx.stamp = ImageStamp(image);

    struct DataRange {
        const std::uint8_t* begin;
        const std::uint8_t* end;
    };
    std::vector<DataRange> dataRanges;
    ForEachSection(image, [&](const IMAGE_SECTION_HEADER& section, const std::uint8_t* data, std::size_t size) {
        if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0) {
            dataRanges.push_back({data, data + size});
        }
    });
    if (dataRanges.empty()) return nullptr;

    // 第一遍：收集所有合法的 CompleteObjectLocator -> 类型名
    // Pass 1: collect all valid CompleteObjectLocator -> decorated type name entries
    std::unordered_map<std::uintptr_t, std::string> locators;
    locators.reserve(2048);
    for (const DataRange& range : dataRanges) {
        const std::size_t size = static_cast<std::size_t>(range.end - range.begin);
        if (size < 24) continue;
        for (std::size_t offset = 0; offset <= size - 24; offset += 4) {
            const std::uint8_t* locator = range.begin + offset;
            std::uint32_t signature = 0;
            std::memcpy(&signature, locator, sizeof(signature));
            if (signature != 1) continue;
            std::uint32_t typeRva = 0;
            std::uint32_t selfRva = 0;
            std::memcpy(&typeRva, locator + 12, sizeof(typeRva));
            std::memcpy(&selfRva, locator + 20, sizeof(selfRva));
            if (selfRva != static_cast<std::size_t>(locator - image.base) ||
                !IsCompleteObjectLocator(image, locator)) {
                continue;
            }
            const char* name = reinterpret_cast<const char*>(image.base + static_cast<std::size_t>(typeRva) + 16);
            for (const DataRange& nr : dataRanges) {
                const auto addr = reinterpret_cast<std::uintptr_t>(name);
                const auto rb = reinterpret_cast<std::uintptr_t>(nr.begin);
                const auto re = reinterpret_cast<std::uintptr_t>(nr.end);
                if (addr < rb || addr >= re) continue;
                const std::size_t limit = std::min<std::size_t>(re - addr, 512);
                const auto* nul = static_cast<const char*>(std::memchr(name, 0, limit));
                if (nul && nul != name) {
                    locators.emplace(reinterpret_cast<std::uintptr_t>(locator),
                                     std::string(name, static_cast<std::size_t>(nul - name)));
                }
                break;
            }
        }
    }

    // 第二遍：在非可执行节中查找指向 locator 且紧随可执行槽指针的 vtable 起点
    // Pass 2: locate vtable starts in non-executable sections preceded by a locator pointer and starting with an executable slot
    for (const DataRange& range : dataRanges) {
        const std::size_t size = static_cast<std::size_t>(range.end - range.begin);
        if (size < 2 * sizeof(void*)) continue;
        for (std::size_t offset = 0; offset <= size - 2 * sizeof(void*); offset += alignof(void*)) {
            const void* locator = nullptr;
            std::memcpy(&locator, range.begin + offset, sizeof(locator));
            auto owner = locators.find(reinterpret_cast<std::uintptr_t>(locator));
            if (owner == locators.end()) continue;
            const void* firstSlot = nullptr;
            std::memcpy(&firstSlot, range.begin + offset + sizeof(void*), sizeof(firstSlot));
            if (!IsExecutableImageAddress(image, firstSlot) && !IsExecutableMemory(firstSlot)) continue;
            idx.entries.push_back({owner->second, range.begin + offset + sizeof(void*)});
        }
    }

    auto [inserted, _] = g_rttiIndices.insert_or_assign(key, std::move(idx));
    return &inserted->second;
}

// 统计 vtable 从起点开始的连续可执行函数槽数量（上限 512）
// Count contiguous executable function slots from the vtable start (capped at 512)
std::uint32_t CountVtableSlots(const ImageView& image, const std::uint8_t* vtable) noexcept {
    if (!image || !vtable) return 0;
    std::uint32_t count = 0;
    for (; count < 512; ++count) {
        const std::uint8_t* slotPtr = vtable + static_cast<std::size_t>(count) * sizeof(void*);
        if (slotPtr < image.base || static_cast<std::size_t>(slotPtr - image.base) > image.size - sizeof(void*) ||
            !IsReadableMemory(slotPtr, sizeof(void*))) {
            break;
        }
        if (count > 0 && IsReadableMemory(slotPtr - sizeof(void*), sizeof(void*))) {
            const std::uint8_t* locator = nullptr;
            std::memcpy(&locator, slotPtr - sizeof(void*), sizeof(locator));
            if (IsCompleteObjectLocator(image, locator)) break;
        }
        const void* fn = nullptr;
        std::memcpy(&fn, slotPtr, sizeof(fn));
        if (!fn || (!IsExecutableImageAddress(image, fn) && !IsExecutableMemory(fn))) {
            break;
        }
    }
    return count;
}

#include "cmm_memory_scanner_indices.inc"

} // namespace

bool QueryMemoryRegion(const void* address, CrimsonMemoryRegion* out_region) noexcept {
    if (!out_region || out_region->struct_size != sizeof(CrimsonMemoryRegion)) return false;
    *out_region = {};
    out_region->struct_size = sizeof(CrimsonMemoryRegion);
    MEMORY_BASIC_INFORMATION info{};
    if (!address || VirtualQuery(address, &info, sizeof(info)) != sizeof(info) ||
        info.State != MEM_COMMIT || (info.Protect & (PAGE_GUARD | PAGE_NOACCESS))) return false;
    const auto begin = reinterpret_cast<std::uintptr_t>(info.BaseAddress);
    if (!info.RegionSize || info.RegionSize > std::numeric_limits<std::uintptr_t>::max() - begin) return false;
    const DWORD protection = info.Protect & 0xffu;
    const bool readable = protection == PAGE_READONLY || protection == PAGE_READWRITE ||
        protection == PAGE_WRITECOPY || protection == PAGE_EXECUTE_READ ||
        protection == PAGE_EXECUTE_READWRITE || protection == PAGE_EXECUTE_WRITECOPY;
    const bool writable = protection == PAGE_READWRITE || protection == PAGE_WRITECOPY ||
        protection == PAGE_EXECUTE_READWRITE || protection == PAGE_EXECUTE_WRITECOPY;
    const bool executable = protection == PAGE_EXECUTE || protection == PAGE_EXECUTE_READ ||
        protection == PAGE_EXECUTE_READWRITE || protection == PAGE_EXECUTE_WRITECOPY;
    out_region->begin = begin;
    out_region->end = begin + info.RegionSize;
    out_region->flags = (readable ? 1u : 0u) | (writable ? 2u : 0u) | (executable ? 4u : 0u);
    return true;
}

bool ReadMemory(const void* address, void* output, std::size_t bytes) noexcept {
    if (!address || !output || !bytes) return false;
    SIZE_T copied = 0;
    return ReadProcessMemory(GetCurrentProcess(), address, output, bytes, &copied) && copied == bytes;
}

bool IsReadableMemory(const void* pointer, std::size_t size) noexcept {
    if (!pointer || size == 0) return false;
    const std::uintptr_t begin = reinterpret_cast<std::uintptr_t>(pointer);
    if (size > std::numeric_limits<std::uintptr_t>::max() - begin) return false;
    const std::uintptr_t end = begin + size;
    std::uintptr_t cursor = begin;
    while (cursor < end) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(reinterpret_cast<const void*>(cursor), &info, sizeof(info)) != sizeof(info) ||
            info.State != MEM_COMMIT ||
            (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) {
            return false;
        }
        // 显式要求读保护白名单（与 QueryMemoryRegion 一致）：PAGE_EXECUTE 等只执行页面不得被误判为可读。
        // Require an explicit read-protection allowlist (same list as QueryMemoryRegion) so execute-only pages such as PAGE_EXECUTE are never misjudged as readable.
        switch (info.Protect & 0xffu) {
            case PAGE_READONLY:
            case PAGE_READWRITE:
            case PAGE_WRITECOPY:
            case PAGE_EXECUTE_READ:
            case PAGE_EXECUTE_READWRITE:
            case PAGE_EXECUTE_WRITECOPY:
                break;
            default:
                return false;
        }
        const std::uintptr_t regionBegin = reinterpret_cast<std::uintptr_t>(info.BaseAddress);
        if (info.RegionSize == 0 || info.RegionSize > std::numeric_limits<std::uintptr_t>::max() - regionBegin) {
            return false;
        }
        const std::uintptr_t regionEnd = regionBegin + info.RegionSize;
        if (cursor < regionBegin || regionEnd <= cursor) return false;
        cursor = std::min(end, regionEnd);
    }
    return true;
}

bool IsExecutableMemory(const void* address) noexcept {
    if (!address) return false;
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(address, &info, sizeof(info)) != sizeof(info) ||
        info.State != MEM_COMMIT ||
        (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) {
        return false;
    }
    switch (info.Protect & 0xffu) {
        case PAGE_EXECUTE:
        case PAGE_EXECUTE_READ:
        case PAGE_EXECUTE_READWRITE:
        case PAGE_EXECUTE_WRITECOPY:
            return true;
        default:
            return false;
    }
}

ImageView OpenMemoryImage(const std::uint8_t* base, std::size_t size) noexcept {
    if (!base || size < sizeof(IMAGE_DOS_HEADER) || !IsReadableMemory(base, sizeof(IMAGE_DOS_HEADER))) {
        return {};
    }
    IMAGE_DOS_HEADER dos{};
    std::memcpy(&dos, base, sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < static_cast<LONG>(sizeof(IMAGE_DOS_HEADER))) {
        return {};
    }
    const auto ntOffset = static_cast<std::size_t>(dos.e_lfanew);
    if (ntOffset > 16u * 1024u * 1024u || ntOffset > size ||
        sizeof(IMAGE_NT_HEADERS64) > size - ntOffset) {
        return {};
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + ntOffset);
    if (!IsReadableMemory(nt, sizeof(*nt)) ||
        nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt->FileHeader.SizeOfOptionalHeader != sizeof(IMAGE_OPTIONAL_HEADER64) ||
        nt->FileHeader.NumberOfSections == 0 ||
        nt->FileHeader.NumberOfSections > 96) {
        return {};
    }
    const std::size_t imageSize = nt->OptionalHeader.SizeOfImage;
    if (imageSize < ntOffset + sizeof(*nt) || imageSize > size ||
        imageSize > 8ull * 1024ull * 1024ull * 1024ull) {
        return {};
    }
    return {base, nt, imageSize};
}

namespace {

// 从已解析的模块句柄校验并打开 PE64 映像。
// Validate and open a PE64 image from an already-resolved module handle.
ImageView OpenModuleImageFromHandle(HMODULE mod) noexcept {
    if (!mod) return {};
    const auto* base = reinterpret_cast<const std::uint8_t*>(mod);
    if (!IsReadableMemory(base, sizeof(IMAGE_DOS_HEADER))) return {};
    IMAGE_DOS_HEADER dos{};
    std::memcpy(&dos, base, sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < static_cast<LONG>(sizeof(IMAGE_DOS_HEADER))) {
        return {};
    }
    const auto ntOffset = static_cast<std::size_t>(dos.e_lfanew);
    if (ntOffset > 16u * 1024u * 1024u ||
        ntOffset > std::numeric_limits<std::uintptr_t>::max() - reinterpret_cast<std::uintptr_t>(base)) {
        return {};
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + ntOffset);
    if (!IsReadableMemory(nt, sizeof(*nt)) ||
        nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return {};
    }
    return OpenMemoryImage(base, nt->OptionalHeader.SizeOfImage);
}

// 打开模块映像并在整个使用期间持有模块引用，析构时释放，避免扫描期间其他线程 FreeLibrary 该模块导致野指针。
// Open a module image and hold a module reference for its entire lifetime, released on destruction, so another thread cannot FreeLibrary the module mid-scan and leave dangling pointers.
class HeldModuleImage {
public:
    explicit HeldModuleImage(const char* module_name_utf8) noexcept {
        if (!module_name_utf8 || !module_name_utf8[0]) {
            // 主可执行映像随进程共存亡，无需增加引用计数。
            // The main executable lives as long as the process, so no reference count is needed.
            image_ = OpenModuleImageFromHandle(GetModuleHandleW(nullptr));
            return;
        }
        const std::wstring wide = Utf8ToWide(module_name_utf8);
        if (wide.empty()) return;
        HMODULE mod = nullptr;
        // GetModuleHandleExW 成功时增加引用计数，与析构中的 FreeLibrary 配对。
        // GetModuleHandleExW increments the reference count on success, paired with FreeLibrary in the destructor.
        if (!GetModuleHandleExW(0, wide.c_str(), &mod)) return;
        module_ = mod;
        image_ = OpenModuleImageFromHandle(mod);
    }
    ~HeldModuleImage() noexcept {
        if (module_) FreeLibrary(module_);
    }
    HeldModuleImage(const HeldModuleImage&) = delete;
    HeldModuleImage& operator=(const HeldModuleImage&) = delete;

    ImageView View() const noexcept { return image_; }

private:
    HMODULE module_ = nullptr;
    ImageView image_{};
};

} // namespace

ImageView OpenModuleImage(const char* module_name_utf8) noexcept {
    HMODULE mod = nullptr;
    if (!module_name_utf8 || !module_name_utf8[0]) {
        mod = GetModuleHandleW(nullptr);
    } else {
        const std::wstring wide = Utf8ToWide(module_name_utf8);
        if (wide.empty()) return {};
        mod = GetModuleHandleW(wide.c_str());
    }
    return OpenModuleImageFromHandle(mod);
}

bool HasExceptionDirectory(const ImageView& image) noexcept {
    if (!image || image.headers->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXCEPTION) {
        return false;
    }
    const IMAGE_DATA_DIRECTORY& dir = image.headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    return dir.VirtualAddress != 0 &&
           dir.Size >= sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY) &&
           (dir.Size % sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY)) == 0 &&
           dir.VirtualAddress < image.size &&
           dir.Size <= image.size - dir.VirtualAddress &&
           IsReadableMemory(image.base + dir.VirtualAddress, dir.Size);
}

CodeRange FindContainingFunction(const ImageView& image, const std::uint8_t* address) noexcept {
    if (!HasExceptionDirectory(image) || !address || address < image.base ||
        static_cast<std::size_t>(address - image.base) >= image.size) {
        return {};
    }
    const IMAGE_DATA_DIRECTORY& dir = image.headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    const auto* entries = reinterpret_cast<const IMAGE_RUNTIME_FUNCTION_ENTRY*>(image.base + dir.VirtualAddress);
    const std::size_t count = dir.Size / sizeof(*entries);
    const DWORD rva = static_cast<DWORD>(address - image.base);
    std::size_t low = 0;
    std::size_t high = count;
    while (low < high) {
        const std::size_t mid = low + (high - low) / 2;
        if (entries[mid].BeginAddress <= rva) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    if (low == 0) return {};
    const IMAGE_RUNTIME_FUNCTION_ENTRY& entry = entries[low - 1];
    if (rva < entry.BeginAddress || rva >= entry.EndAddress || entry.EndAddress > image.size) {
        return {};
    }
    CodeRange range{image.base + entry.BeginAddress, image.base + entry.EndAddress};
    if (!IsReadableMemory(range.begin, static_cast<std::size_t>(range.end - range.begin))) {
        return {};
    }
    return range;
}

CodeRange FunctionRangeAt(const ImageView& image, const std::uint8_t* entry) noexcept {
    const CodeRange range = FindContainingFunction(image, entry);
    return (range && range.begin == entry) ? range : CodeRange{};
}

// 只检查节表与请求范围，避免为每个函数指针重新检查整个映像的页面。
// Check only section metadata and the requested range, avoiding whole-image page queries for every function pointer.
bool ImageRangeHasCharacteristics(const ImageView& image, const void* address, std::size_t bytes,
    DWORD required, DWORD excluded) noexcept {
    if (!image || !address || !bytes || !IsReadableMemory(address, bytes)) return false;
    const auto target = reinterpret_cast<std::uintptr_t>(address);
    const auto base = reinterpret_cast<std::uintptr_t>(image.base);
    if (target < base || bytes > image.size || target - base > image.size - bytes) return false;
    const auto count = image.headers->FileHeader.NumberOfSections;
    if (!count || count > 96) return false;
    const auto* sections = IMAGE_FIRST_SECTION(image.headers);
    const auto table = reinterpret_cast<std::uintptr_t>(sections);
    const auto tableBytes = static_cast<std::size_t>(count) * sizeof(IMAGE_SECTION_HEADER);
    if (table < base || tableBytes > image.size || table - base > image.size - tableBytes ||
        !IsReadableMemory(sections, tableBytes)) return false;
    const auto offset = static_cast<std::size_t>(target - base);
    for (std::uint16_t index = 0; index < count; ++index) {
        const auto& section = sections[index];
        if ((section.Characteristics & required) != required || (section.Characteristics & excluded)) continue;
        const std::size_t start = section.VirtualAddress;
        const std::size_t size = section.Misc.VirtualSize;
        if (start >= image.size || size > image.size - start || bytes > size || offset < start) continue;
        if (offset - start <= size - bytes) return true;
    }
    return false;
}

bool IsWritableImageDataRange(const ImageView& image, const std::uint8_t* address, std::size_t size) noexcept {
    return ImageRangeHasCharacteristics(image, address, size, IMAGE_SCN_MEM_WRITE, IMAGE_SCN_MEM_EXECUTE);
}

bool IsExecutableImageAddress(const ImageView& image, const void* address) noexcept {
    return ImageRangeHasCharacteristics(image, address, 1, IMAGE_SCN_MEM_EXECUTE, 0);
}
const std::uint8_t* ResolveRipRelative(const std::uint8_t* instruction,
                                       std::size_t disp_offset,
                                       std::size_t instruction_size) noexcept {
    if (!instruction || disp_offset + sizeof(std::int32_t) > instruction_size) return nullptr;
    if (!IsReadableMemory(instruction, instruction_size)) return nullptr;
    std::int32_t disp = 0;
    if (!ReadOriginalMemory(instruction + disp_offset, &disp, sizeof(disp))) return nullptr;
    const auto base = reinterpret_cast<std::uintptr_t>(instruction);
    if (instruction_size > std::numeric_limits<std::uintptr_t>::max() - base) return nullptr;
    const std::uintptr_t next = base + instruction_size;
    if (disp < 0) {
        const auto mag = static_cast<std::uintptr_t>(-static_cast<std::int64_t>(disp));
        if (mag > next) return nullptr;
        return reinterpret_cast<const std::uint8_t*>(next - mag);
    }
    const auto pos = static_cast<std::uintptr_t>(disp);
    if (pos > std::numeric_limits<std::uintptr_t>::max() - next) return nullptr;
    return reinterpret_cast<const std::uint8_t*>(next + pos);
}

const std::uint8_t* FollowRelativeBranch(const std::uint8_t* instruction, std::uint8_t opcode) noexcept {
    if (!instruction || !IsReadableMemory(instruction, 5)) return nullptr;
    std::uint8_t firstByte = 0;
    if (!ReadOriginalMemory(instruction, &firstByte, sizeof(firstByte))) return nullptr;
    if (opcode != 0 && firstByte != opcode) return nullptr;
    return ResolveRipRelative(instruction, 1, 5);
}

bool CallsFunction(const ImageView& image, const std::uint8_t* function_start, const std::uint8_t* callee) noexcept {
    const CodeRange range = FunctionRangeAt(image, function_start);
    if (!range || !callee) return false;
    for (const std::uint8_t* p = range.begin; p + 5 <= range.end; ++p) {
        if (*p != 0xe8) continue;
        if (ResolveRipRelative(p, 1, 5) == callee) return true;
    }
    return false;
}

const std::uint8_t* FindUniqueCodePattern(const ImageView& image,
                                          std::string_view alternatives,
                                          std::uint32_t* out_match_count) noexcept {
    if (out_match_count) *out_match_count = 0;
    if (!image || alternatives.empty()) return nullptr;
    const std::uint8_t* winner = nullptr;
    std::uint32_t lastCount = 0;
    ForEachAlternative(alternatives, [&](const CompiledPattern& pat) {
        void* firstHit = nullptr;
        std::uint32_t collected = 0;
        std::uint32_t count = 0;
        ForEachSection(image, [&](const IMAGE_SECTION_HEADER& section, const std::uint8_t* data, std::size_t size) {
            if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0 || count >= 2) return;
            count += ScanReadableRange(data, data + size, pat, &firstHit, 1, collected, 2 - count);
        });
        lastCount = count;
        if (count == 1 && firstHit) {
            winner = static_cast<const std::uint8_t*>(firstHit);
            return true;
        }
        return false;
    });
    if (out_match_count) *out_match_count = winner ? 1u : lastCount;
    return winner;
}

bool QueryModuleInfo(const char* module_name_utf8, CrimsonModuleInfo* out_info) {
    if (!out_info || out_info->struct_size != sizeof(CrimsonModuleInfo)) return false;
    const std::uint32_t savedSize = out_info->struct_size;
    *out_info = {};
    out_info->struct_size = savedSize;

    // 查询期间持有模块引用，防止模块被中途卸载。
    // Hold a module reference for the duration of the query so the module cannot be unloaded mid-way.
    const HeldModuleImage held(module_name_utf8);
    const ImageView image = held.View();
    if (!image) return false;
    out_info->base_address = const_cast<std::uint8_t*>(image.base);
    out_info->image_size = image.size;
    out_info->section_count = image.headers->FileHeader.NumberOfSections;
    out_info->has_exception_directory = HasExceptionDirectory(image) ? 1 : 0;
    return true;
}

bool VisitImports(const char* module_name_utf8, CrimsonImportVisitFn visitor, void* context) {
    if (!visitor) return false;
    // 枚举期间持有模块引用，防止模块被中途卸载。
    // Hold a module reference for the duration of the enumeration so the module cannot be unloaded mid-way.
    const HeldModuleImage held(module_name_utf8);
    const ImageView image = held.View();
    if (!image || image.headers->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_IMPORT) return false;
    const auto range = [&](std::uint64_t offset, std::size_t bytes) {
        return offset <= image.size && bytes <= image.size - static_cast<std::size_t>(offset) &&
            IsReadableMemory(image.base + static_cast<std::size_t>(offset), bytes);
    };
    const auto stringAt = [&](std::uint64_t offset) -> const char* {
        if (offset >= image.size) return nullptr;
        const char* text = reinterpret_cast<const char*>(image.base + static_cast<std::size_t>(offset));
        const auto maximum = std::min<std::size_t>(4096, image.size - static_cast<std::size_t>(offset));
        std::size_t checked = 0;
        while (checked < maximum) {
            CrimsonMemoryRegion region{};
            region.struct_size = sizeof(region);
            if (!QueryMemoryRegion(text + checked, &region) || !(region.flags & 1u)) return nullptr;
            const auto cursor = reinterpret_cast<std::uintptr_t>(text + checked);
            if (cursor >= region.end) return nullptr;
            const auto bytes = std::min<std::size_t>(maximum - checked, region.end - cursor);
            if (std::memchr(text + checked, '\0', bytes)) return text;
            checked += bytes;
        }
        return nullptr;
    };
    const auto& directory = image.headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!directory.VirtualAddress) return true;
    if (directory.Size < sizeof(IMAGE_IMPORT_DESCRIPTOR) || !range(directory.VirtualAddress, directory.Size)) return false;
    const auto* descriptors = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(image.base + directory.VirtualAddress);
    const auto count = directory.Size / sizeof(IMAGE_IMPORT_DESCRIPTOR);
    for (std::size_t index = 0; index < count; ++index) {
        const auto& descriptor = descriptors[index];
        if (!descriptor.Name) return true;
        const char* importedModule = stringAt(descriptor.Name);
        if (!importedModule || !descriptor.OriginalFirstThunk || !descriptor.FirstThunk ||
            !range(descriptor.OriginalFirstThunk, sizeof(IMAGE_THUNK_DATA64)) ||
            !range(descriptor.FirstThunk, sizeof(IMAGE_THUNK_DATA64))) continue;
        const auto maximum = std::min((image.size - descriptor.OriginalFirstThunk) / sizeof(IMAGE_THUNK_DATA64),
                                     (image.size - descriptor.FirstThunk) / sizeof(IMAGE_THUNK_DATA64));
        for (std::size_t thunk = 0; thunk < maximum; ++thunk) {
            const auto nameOffset = descriptor.OriginalFirstThunk + thunk * sizeof(IMAGE_THUNK_DATA64);
            const auto slotOffset = descriptor.FirstThunk + thunk * sizeof(IMAGE_THUNK_DATA64);
            if (!range(nameOffset, sizeof(IMAGE_THUNK_DATA64)) || !range(slotOffset, sizeof(void*))) return false;
            const auto* name = reinterpret_cast<const IMAGE_THUNK_DATA64*>(image.base + nameOffset);
            if (!name->u1.AddressOfData) break;
            auto** slot = reinterpret_cast<void**>(const_cast<std::uint8_t*>(image.base + slotOffset));
            const bool byOrdinal = IMAGE_SNAP_BY_ORDINAL64(name->u1.Ordinal) != 0;
            const char* symbol = nullptr;
            std::uint16_t ordinal = 0;
            if (byOrdinal) {
                ordinal = static_cast<std::uint16_t>(IMAGE_ORDINAL64(name->u1.Ordinal));
            } else {
                if (!range(name->u1.AddressOfData, sizeof(WORD) + 1)) continue;
                symbol = stringAt(name->u1.AddressOfData + offsetof(IMAGE_IMPORT_BY_NAME, Name));
                if (!symbol) continue;
            }
            if (!visitor(importedModule, symbol, ordinal, slot, context)) return true;
        }
    }
    return true;
}
bool ScanPattern(const ImageView& suppliedImage, const CrimsonScanRequest* request, CrimsonScanResult* out_result) {
    if (!out_result || out_result->struct_size != sizeof(CrimsonScanResult)) return false;
    const std::uint32_t savedSize = out_result->struct_size;
    void** savedMatches = out_result->out_matches;
    const std::uint32_t savedMax = out_result->max_matches;
    *out_result = {};
    out_result->struct_size = savedSize;
    out_result->out_matches = savedMatches;
    out_result->max_matches = savedMax;

    if (!request || request->struct_size != sizeof(CrimsonScanRequest)) {
        out_result->status = CRIMSON_SCAN_STATUS_INVALID_ARGUMENT;
        return false;
    }

    const bool hasIda = request->pattern_ida && request->pattern_ida[0] != '\0';
    const bool hasRaw = request->pattern_bytes && request->pattern_length > 0;
    if (hasIda == hasRaw) {
        out_result->status = CRIMSON_SCAN_STATUS_INVALID_ARGUMENT;
        return false;
    }

    // 确定扫描范围：显式地址区间或模块 PE 节
    // Determine scan ranges: explicit address range or PE sections of a module
    struct ScanRange {
        const std::uint8_t* begin;
        const std::uint8_t* end;
    };
    std::vector<ScanRange> ranges;
    ImageView image{};

    if (request->scope == CRIMSON_SCAN_SCOPE_ADDRESS_RANGE) {
        const auto* begin = static_cast<const std::uint8_t*>(request->range_start);
        const auto* end = static_cast<const std::uint8_t*>(request->range_end);
        if (!begin || !end || end <= begin ||
            !IsReadableMemory(begin, static_cast<std::size_t>(end - begin))) {
            out_result->status = CRIMSON_SCAN_STATUS_INVALID_RANGE;
            return false;
        }
        ranges.push_back({begin, end});
        // 如果也提供了模块名（或主映像），打开映像以便支持函数边界检查
        // Open image if available so function-boundary flags can still be verified
        image = suppliedImage;
    } else {
        image = suppliedImage;
        if (!image) {
            out_result->status = CRIMSON_SCAN_STATUS_MODULE_NOT_FOUND;
            return false;
        }
        ForEachSection(image, [&](const IMAGE_SECTION_HEADER& sec, const std::uint8_t* data, std::size_t size) {
            const bool isExec = (sec.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
            const bool isWrite = (sec.Characteristics & IMAGE_SCN_MEM_WRITE) != 0;
            bool include = false;
            switch (request->scope) {
                case CRIMSON_SCAN_SCOPE_EXECUTABLE:
                    include = isExec;
                    break;
                case CRIMSON_SCAN_SCOPE_READONLY_DATA:
                    include = !isExec && !isWrite;
                    break;
                case CRIMSON_SCAN_SCOPE_WRITABLE_DATA:
                    include = !isExec && isWrite;
                    break;
                case CRIMSON_SCAN_SCOPE_ALL_SECTIONS:
                    include = true;
                    break;
                case CRIMSON_SCAN_SCOPE_SECTION_NAME:
                    include = SectionNameEquals(sec, request->section_name);
                    break;
                default:
                    include = false;
                    break;
            }
            if (include) ranges.push_back({data, data + size});
        });
        if (ranges.empty()) {
            out_result->status = CRIMSON_SCAN_STATUS_SECTION_NOT_FOUND;
            return false;
        }
    }

    const bool requireUnique = (request->flags & CRIMSON_SCAN_REQUIRE_UNIQUE) != 0;
    const bool requireFuncStart = (request->flags & CRIMSON_SCAN_REQUIRE_FUNCTION_START) != 0;
    const bool resolveContaining = (request->flags & CRIMSON_SCAN_CONTAINING_FUNCTION) != 0;
    const bool entryFallback = (request->flags & CRIMSON_SCAN_FUNCTION_ENTRY_FALLBACK) != 0;

    // 针对单个已编译模式执行全部范围扫描
    // Run a compiled pattern across all selected ranges
    const auto runPattern = [&](const CompiledPattern& pat,
                                void*& firstMatch,
                                std::uint32_t& totalMatches,
                                std::uint32_t& collectedCount) {
        firstMatch = nullptr;
        totalMatches = 0;
        collectedCount = 0;
        // 如果不要求收集多条且要求唯一，计数到 2 即可提前停止
        // If not collecting multiple hits and uniqueness is required, stop early once count hits 2
        const std::uint32_t limit = (requireUnique && (!savedMatches || savedMax <= 1)) ? 2u : 0u;
        // out_matches 非空但容量为零时退化为本地首命中槽位，避免越界读取 savedMatches[0]。
        // When out_matches is non-null but has zero capacity, fall back to a local first-hit slot instead of reading savedMatches[0] out of bounds.
        const bool collectToSaved = (savedMatches != nullptr) && (savedMax > 0);
        for (const ScanRange& r : ranges) {
            void* localFirst = nullptr;
            std::uint32_t localCollected = 0;
            const std::uint32_t remLimit = (limit != 0) ? (limit - totalMatches) : 0u;
            const std::uint32_t hits = ScanReadableRange(
                r.begin, r.end, pat,
                collectToSaved ? savedMatches : &localFirst,
                collectToSaved ? savedMax : 1u,
                collectToSaved ? collectedCount : localCollected,
                remLimit);
            if (totalMatches == 0 && hits > 0) {
                firstMatch = collectToSaved ? savedMatches[0] : localFirst;
            }
            totalMatches += hits;
            if (limit != 0 && totalMatches >= limit) break;
        }
        if (!entryFallback || (totalMatches == 1 &&
            FunctionRangeAt(image, static_cast<const std::uint8_t*>(firstMatch)))) return;
        firstMatch = nullptr;
        totalMatches = 0;
        collectedCount = 0;
        std::lock_guard<std::mutex> lock(g_functionEntryIndexMutex);
        if (!EnsureFunctionEntryIndex(image)) return;
        const auto constrained = static_cast<std::size_t>(std::count_if(
            pat.masks.begin(), pat.masks.begin() + pat.size,
            [](std::uint8_t mask) { return mask != 0; }));
        for (const auto& fn : g_functionEntryIndex) {
            if (static_cast<std::size_t>(fn.end - fn.begin) < pat.size) continue;
            if (std::none_of(ranges.begin(), ranges.end(), [&](const ScanRange& r) {
                return fn.begin >= r.begin && fn.begin < r.end &&
                    static_cast<std::size_t>(r.end - fn.begin) >= pat.size;
            })) continue;
            bool matches = PatternMatchesAt(fn.begin, pat);
            if (!matches && fn.detourBytes && fn.detourBytes < pat.size) {
                std::size_t checked = 0;
                matches = true;
                for (std::size_t offset = fn.detourBytes; offset < pat.size; ++offset) {
                    if (!pat.masks[offset]) continue;
                    if ((fn.begin[offset] & pat.masks[offset]) != pat.values[offset]) {
                        matches = false;
                        break;
                    }
                    ++checked;
                }
                matches = matches && checked >= std::max<std::size_t>(4, (constrained + 1) / 2);
            }
            if (!matches) continue;
            if (!totalMatches) firstMatch = const_cast<std::uint8_t*>(fn.begin);
            if (savedMatches && collectedCount < savedMax)
                savedMatches[collectedCount++] = const_cast<std::uint8_t*>(fn.begin);
            ++totalMatches;
        }
    };

    void* bestMatch = nullptr;
    std::uint32_t bestTotal = 0;
    std::uint32_t bestCollected = 0;
    bool parsedAny = false;

    if (hasRaw) {
        CompiledPattern pat;
        if (!CompileRawPattern(request->pattern_bytes, request->pattern_mask, request->pattern_length, pat)) {
            out_result->status = CRIMSON_SCAN_STATUS_INVALID_PATTERN;
            return false;
        }
        parsedAny = true;
        runPattern(pat, bestMatch, bestTotal, bestCollected);
    } else {
        ForEachAlternative(request->pattern_ida, [&](const CompiledPattern& pat) {
            parsedAny = true;
            void* match = nullptr;
            std::uint32_t total = 0;
            std::uint32_t collected = 0;
            runPattern(pat, match, total, collected);
            bestTotal = total;
            bestCollected = collected;
            bestMatch = match;
            if (requireUnique) {
                return total == 1;
            }
            return total > 0;
        });
    }

    if (!parsedAny) {
        out_result->status = CRIMSON_SCAN_STATUS_INVALID_PATTERN;
        return false;
    }

    out_result->total_matches = bestTotal;
    out_result->returned_matches = bestCollected;

    if (bestTotal == 0 || !bestMatch) {
        out_result->status = CRIMSON_SCAN_STATUS_NOT_FOUND;
        return false;
    }
    if (requireUnique && bestTotal != 1) {
        out_result->status = CRIMSON_SCAN_STATUS_NOT_UNIQUE;
        return false;
    }

    // 应用请求偏移（带溢出检查）
    // Apply requested result offset (with overflow check)
    const auto rawAddr = reinterpret_cast<std::uintptr_t>(bestMatch);
    std::uintptr_t adjusted = rawAddr;
    if (request->result_offset < 0) {
        const auto mag = static_cast<std::uintptr_t>(-static_cast<std::int64_t>(request->result_offset));
        if (mag > adjusted) {
            out_result->status = CRIMSON_SCAN_STATUS_INVALID_RANGE;
            return false;
        }
        adjusted -= mag;
    } else if (request->result_offset > 0) {
        const auto pos = static_cast<std::uintptr_t>(request->result_offset);
        if (pos > std::numeric_limits<std::uintptr_t>::max() - adjusted) {
            out_result->status = CRIMSON_SCAN_STATUS_INVALID_RANGE;
            return false;
        }
        adjusted += pos;
    }

    auto* resolved = reinterpret_cast<const std::uint8_t*>(adjusted);

    // 可选：通过 .pdata 解析包含该函数或校验为函数入口
    // Optional: resolve containing function or verify exact function start via .pdata
    if (resolveContaining) {
        const CodeRange fn = FindContainingFunction(image, resolved);
        if (!fn) {
            out_result->status = CRIMSON_SCAN_STATUS_CONTRACT_FAILED;
            return false;
        }
        resolved = fn.begin;
        out_result->function_start = const_cast<std::uint8_t*>(fn.begin);
        out_result->function_end = const_cast<std::uint8_t*>(fn.end);
    } else if (requireFuncStart) {
        const CodeRange fn = FunctionRangeAt(image, resolved);
        if (!fn) {
            out_result->status = CRIMSON_SCAN_STATUS_CONTRACT_FAILED;
            return false;
        }
        out_result->function_start = const_cast<std::uint8_t*>(fn.begin);
        out_result->function_end = const_cast<std::uint8_t*>(fn.end);
    }

    out_result->match_address = const_cast<std::uint8_t*>(resolved);
    out_result->status = CRIMSON_SCAN_STATUS_OK;
    return true;
}

bool ResolveAddress(const ImageView& suppliedImage, const CrimsonScanResolveRequest* request, CrimsonScanResolveResult* out_result) {
    if (!out_result || out_result->struct_size != sizeof(CrimsonScanResolveResult)) return false;
    const std::uint32_t savedSize = out_result->struct_size;
    *out_result = {};
    out_result->struct_size = savedSize;

    if (!request || request->struct_size != sizeof(CrimsonScanResolveRequest) || !request->address) {
        out_result->status = CRIMSON_SCAN_STATUS_INVALID_ARGUMENT;
        return false;
    }

    const auto* addr = static_cast<const std::uint8_t*>(request->address);
    switch (request->kind) {
        case CRIMSON_RESOLVE_RIP_RELATIVE: {
            const auto* target = ResolveRipRelative(addr, request->disp_offset, request->instruction_size);
            if (!target) {
                out_result->status = CRIMSON_SCAN_STATUS_CONTRACT_FAILED;
                return false;
            }
            out_result->resolved_address = const_cast<std::uint8_t*>(target);
            out_result->status = CRIMSON_SCAN_STATUS_OK;
            return true;
        }
        case CRIMSON_RESOLVE_REL32_BRANCH: {
            const auto* target = FollowRelativeBranch(addr, request->expected_opcode);
            if (!target) {
                out_result->status = CRIMSON_SCAN_STATUS_CONTRACT_FAILED;
                return false;
            }
            out_result->resolved_address = const_cast<std::uint8_t*>(target);
            out_result->status = CRIMSON_SCAN_STATUS_OK;
            return true;
        }
        case CRIMSON_RESOLVE_CONTAINING_FUNCTION: {
            const ImageView image = suppliedImage;
            const CodeRange fn = FindContainingFunction(image, addr);
            if (!fn) {
                out_result->status = CRIMSON_SCAN_STATUS_NOT_FOUND;
                return false;
            }
            out_result->resolved_address = const_cast<std::uint8_t*>(fn.begin);
            out_result->range_end = const_cast<std::uint8_t*>(fn.end);
            out_result->status = CRIMSON_SCAN_STATUS_OK;
            return true;
        }
        case CRIMSON_RESOLVE_FUNCTION_RANGE: {
            const ImageView image = suppliedImage;
            const CodeRange fn = FunctionRangeAt(image, addr);
            if (!fn) {
                out_result->status = CRIMSON_SCAN_STATUS_CONTRACT_FAILED;
                return false;
            }
            out_result->resolved_address = const_cast<std::uint8_t*>(fn.begin);
            out_result->range_end = const_cast<std::uint8_t*>(fn.end);
            out_result->status = CRIMSON_SCAN_STATUS_OK;
            return true;
        }
        case CRIMSON_RESOLVE_CALLS_FUNCTION: {
            const ImageView image = suppliedImage;
            const auto* callee = static_cast<const std::uint8_t*>(request->secondary_address);
            if (!CallsFunction(image, addr, callee)) {
                out_result->status = CRIMSON_SCAN_STATUS_CONTRACT_FAILED;
                return false;
            }
            out_result->resolved_address = const_cast<std::uint8_t*>(callee);
            out_result->status = CRIMSON_SCAN_STATUS_OK;
            return true;
        }
        case CRIMSON_RESOLVE_CAPTURE_U8:
        case CRIMSON_RESOLVE_CAPTURE_U16:
        case CRIMSON_RESOLVE_CAPTURE_U32:
        case CRIMSON_RESOLVE_CAPTURE_I32:
        case CRIMSON_RESOLVE_CAPTURE_U64: {
            const std::size_t width =
                (request->kind == CRIMSON_RESOLVE_CAPTURE_U8) ? 1u :
                (request->kind == CRIMSON_RESOLVE_CAPTURE_U16) ? 2u :
                (request->kind == CRIMSON_RESOLVE_CAPTURE_U64) ? 8u : 4u;
            const std::uint8_t* ptr = addr + request->disp_offset;
            std::array<std::uint8_t, 8> raw{};
            if (!ReadOriginalMemory(ptr, raw.data(), width)) {
                out_result->status = CRIMSON_SCAN_STATUS_INVALID_RANGE;
                return false;
            }
            if (request->kind == CRIMSON_RESOLVE_CAPTURE_U8) {
                out_result->captured_value = raw[0];
            } else if (request->kind == CRIMSON_RESOLVE_CAPTURE_U16) {
                std::uint16_t v = 0;
                std::memcpy(&v, raw.data(), sizeof(v));
                out_result->captured_value = v;
            } else if (request->kind == CRIMSON_RESOLVE_CAPTURE_U32) {
                std::uint32_t v = 0;
                std::memcpy(&v, raw.data(), sizeof(v));
                out_result->captured_value = v;
            } else if (request->kind == CRIMSON_RESOLVE_CAPTURE_I32) {
                std::int32_t v = 0;
                std::memcpy(&v, raw.data(), sizeof(v));
                out_result->captured_value = static_cast<std::uint64_t>(static_cast<std::int64_t>(v));
            } else {
                std::uint64_t v = 0;
                std::memcpy(&v, raw.data(), sizeof(v));
                out_result->captured_value = v;
            }
            out_result->resolved_address = const_cast<std::uint8_t*>(ptr);
            out_result->status = CRIMSON_SCAN_STATUS_OK;
            return true;
        }
        case CRIMSON_RESOLVE_IS_WRITABLE_DATA: {
            const ImageView image = suppliedImage;
            const std::size_t checkSize = request->instruction_size ? request->instruction_size : sizeof(void*);
            if (!IsWritableImageDataRange(image, addr, checkSize)) {
                out_result->status = CRIMSON_SCAN_STATUS_CONTRACT_FAILED;
                return false;
            }
            out_result->resolved_address = const_cast<std::uint8_t*>(addr);
            out_result->status = CRIMSON_SCAN_STATUS_OK;
            return true;
        }
        case CRIMSON_RESOLVE_IS_EXECUTABLE: {
            const ImageView image = suppliedImage;
            if (!IsExecutableImageAddress(image, addr)) {
                out_result->status = CRIMSON_SCAN_STATUS_CONTRACT_FAILED;
                return false;
            }
            out_result->resolved_address = const_cast<std::uint8_t*>(addr);
            out_result->status = CRIMSON_SCAN_STATUS_OK;
            return true;
        }
        case CRIMSON_RESOLVE_IS_READABLE_DATA:
        case CRIMSON_RESOLVE_POINTER_INDEX: {
            std::lock_guard<std::mutex> lock(g_pointerSlotIndexMutex);
            const bool ready = BuildPointerSlotIndexLocked(suppliedImage);
            const auto bytes = request->instruction_size ? request->instruction_size : 1;
            const bool ok = ready && (request->kind == CRIMSON_RESOLVE_POINTER_INDEX ||
                IsReadableImageDataRange(suppliedImage, addr, bytes));
            out_result->status = ok ? CRIMSON_SCAN_STATUS_OK : CRIMSON_SCAN_STATUS_CONTRACT_FAILED;
            return ok;
        }
        case CRIMSON_RESOLVE_IS_RTTI_LOCATOR: {
            const bool ok = IsCompleteObjectLocator(suppliedImage, addr);
            out_result->status = ok ? CRIMSON_SCAN_STATUS_OK : CRIMSON_SCAN_STATUS_CONTRACT_FAILED;
            return ok;
        }
        case CRIMSON_RESOLVE_UNIQUE_POINTER_SLOT: {
            std::uint32_t count = 0;
            out_result->resolved_address = FindUniquePointerSlot(suppliedImage, addr, &count);
            out_result->captured_value = count;
            out_result->status = count == 1 ? CRIMSON_SCAN_STATUS_OK :
                (count ? CRIMSON_SCAN_STATUS_NOT_UNIQUE : CRIMSON_SCAN_STATUS_NOT_FOUND);
            return out_result->resolved_address != nullptr;
        }
        case CRIMSON_RESOLVE_NEXT_FUNCTION: {
            std::lock_guard<std::mutex> lock(g_functionEntryIndexMutex);
            if (!EnsureFunctionEntryIndex(suppliedImage)) {
                out_result->status = CRIMSON_SCAN_STATUS_NOT_FOUND;
                return false;
            }
            const auto found = std::lower_bound(g_functionEntryIndex.begin(), g_functionEntryIndex.end(), addr,
                [](const CachedImageFunctionEntry& fn, const std::uint8_t* value) { return fn.begin < value; });
            if (found == g_functionEntryIndex.end()) {
                out_result->status = CRIMSON_SCAN_STATUS_NOT_FOUND;
                return false;
            }
            out_result->resolved_address = const_cast<std::uint8_t*>(found->begin);
            out_result->range_end = const_cast<std::uint8_t*>(found->end);
            out_result->captured_value = found->detourBytes;
            out_result->status = CRIMSON_SCAN_STATUS_OK;
            return true;
        }
        case CRIMSON_RESOLVE_SECTION_RANGE: {
            std::uint32_t index = 0;
            bool found = false;
            ForEachSection(suppliedImage, [&](const IMAGE_SECTION_HEADER& section,
                const std::uint8_t* data, std::size_t bytes) {
                const auto* first = IMAGE_FIRST_SECTION(suppliedImage.headers);
                index = static_cast<std::uint32_t>(&section - first);
                if (index != request->disp_offset) return;
                out_result->resolved_address = const_cast<std::uint8_t*>(data);
                out_result->range_end = const_cast<std::uint8_t*>(data + bytes);
                out_result->captured_value = section.Characteristics;
                found = true;
            });
            out_result->status = found ? CRIMSON_SCAN_STATUS_OK : CRIMSON_SCAN_STATUS_INVALID_RANGE;
            return found;
        }
        case CRIMSON_RESOLVE_RELATIVE_CALLS: {
            // 直接在可执行节中统计指向目标函数入口的 E8 rel32 调用点，避免全映像通配符扫描命中数百万条指令。
            // Scan executable sections directly for E8 rel32 call sites targeting addr so wildcard scans do not collect millions of matches.
            if (!IsExecutableImageAddress(suppliedImage, addr) ||
                !FunctionRangeAt(suppliedImage, addr)) {
                out_result->status = CRIMSON_SCAN_STATUS_INVALID_ARGUMENT;
                return false;
            }
            std::uint32_t count = 0;
            const std::uint8_t* found = nullptr;
            ForEachSection(suppliedImage, [&](const IMAGE_SECTION_HEADER& section,
                const std::uint8_t* data, std::size_t bytes) {
                if ((section.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0 || !data || bytes < 5) return;
                const std::size_t limit = bytes - 4;
                for (std::size_t offset = 0; offset < limit; ++offset) {
                    const std::uint8_t* call = data + offset;
                    if (call[0] != 0xe8) continue;
                    std::int32_t rel = 0;
                    std::memcpy(&rel, call + 1, sizeof(rel));
                    if (call + 5 + rel != addr) continue;
                    if (!FindContainingFunction(suppliedImage, call)) continue;
                    found = call;
                    ++count;
                }
            });
            out_result->captured_value = count;
            out_result->resolved_address = count == 1 ? const_cast<std::uint8_t*>(found) : nullptr;
            out_result->status = count ? (count == 1 ? CRIMSON_SCAN_STATUS_OK : CRIMSON_SCAN_STATUS_NOT_UNIQUE)
                                       : CRIMSON_SCAN_STATUS_NOT_FOUND;
            return count != 0;
        }
        default:
            out_result->status = CRIMSON_SCAN_STATUS_INVALID_ARGUMENT;
            return false;
    }
}

bool FindRttiVtable(const ImageView& suppliedImage, const CrimsonRttiVtableRequest* request, CrimsonRttiVtableResult* out_result) {
    if (!out_result || out_result->struct_size != sizeof(CrimsonRttiVtableResult)) return false;
    const std::uint32_t savedSize = out_result->struct_size;
    *out_result = {};
    out_result->struct_size = savedSize;

    if (!request || request->struct_size != sizeof(CrimsonRttiVtableRequest) ||
        !request->decorated_name || !request->decorated_name[0]) {
        out_result->status = CRIMSON_SCAN_STATUS_INVALID_ARGUMENT;
        return false;
    }

    const ImageView image = suppliedImage;
    if (!image) {
        out_result->status = CRIMSON_SCAN_STATUS_MODULE_NOT_FOUND;
        return false;
    }

    const std::string_view wanted(request->decorated_name);
    const std::uint8_t* matchedVtable = nullptr;
    std::vector<const std::uint8_t*> matchedVtables;
    std::uint32_t matches = 0;
    {
        std::lock_guard<std::mutex> lock(g_rttiIndexMutex);
        const CachedRttiIndex* idx = GetOrBuildRttiIndexLocked(image);
        if (!idx) {
            out_result->status = CRIMSON_SCAN_STATUS_NOT_FOUND;
            return false;
        }
        for (const RttiVtableEntry& entry : idx->entries) {
            if (entry.decorated_name == wanted) {
                matchedVtable = entry.vtable;
                matchedVtables.push_back(entry.vtable);
                ++matches;
            }
        }
    }

    out_result->vtable_matches = matches;
    if (matches == 0 || !matchedVtable) {
        out_result->status = CRIMSON_SCAN_STATUS_NOT_FOUND;
        return false;
    }
    // 多继承可产生同名虚表；给定函数目标时按全部候选中的唯一槽消歧。
    // Multiple inheritance may produce same-owner tables; a target function selects its unique slot across all candidates.
    if (request->slot_target) {
        std::uint32_t slotMatches = 0;
        for (const auto* table : matchedVtables) {
            const auto count = CountVtableSlots(image, table);
            for (std::uint32_t index = 0; index < count; ++index) {
                const auto* slot = table + static_cast<std::size_t>(index) * sizeof(void*);
                void* function = nullptr;
                std::memcpy(&function, slot, sizeof(function));
                if (function != request->slot_target) continue;
                ++slotMatches;
                out_result->vtable_address = const_cast<std::uint8_t*>(table);
                out_result->slot_count = count;
                out_result->resolved_slot_index = index;
                out_result->slot_address = const_cast<std::uint8_t*>(slot);
                out_result->slot_function = function;
            }
        }
        out_result->status = slotMatches == 1 ? CRIMSON_SCAN_STATUS_OK :
            (slotMatches ? CRIMSON_SCAN_STATUS_NOT_UNIQUE : CRIMSON_SCAN_STATUS_NOT_FOUND);
        if (slotMatches != 1) {
            out_result->slot_address = nullptr;
            out_result->slot_function = nullptr;
        }
        return slotMatches == 1;
    }
    if (matches != 1) {
        out_result->status = CRIMSON_SCAN_STATUS_NOT_UNIQUE;
        return false;
    }

    const std::uint32_t slotCount = CountVtableSlots(image, matchedVtable);
    out_result->vtable_address = const_cast<std::uint8_t*>(matchedVtable);
    out_result->slot_count = slotCount;

    // 否则若指定了 slot_index（!= UINT32_MAX），直接读取该槽位
    // Otherwise if slot_index (!= UINT32_MAX) is specified, read that slot directly
    if (request->slot_index != UINT32_MAX) {
        if (request->slot_index >= slotCount) {
            out_result->status = CRIMSON_SCAN_STATUS_INVALID_RANGE;
            return false;
        }
        const std::uint8_t* slotPtr = matchedVtable + static_cast<std::size_t>(request->slot_index) * sizeof(void*);
        void* fn = nullptr;
        std::memcpy(&fn, slotPtr, sizeof(fn));
        out_result->resolved_slot_index = request->slot_index;
        out_result->slot_address = const_cast<std::uint8_t*>(slotPtr);
        out_result->slot_function = fn;
    }

    out_result->status = CRIMSON_SCAN_STATUS_OK;
    return true;
}

bool ScanPattern(const CrimsonScanRequest* request, CrimsonScanResult* out_result) {
    // 整个公开扫描调用期间持有模块引用，退出时自动释放。
    // Hold the module reference for the entire public scan call; released automatically on exit.
    const HeldModuleImage image(request ? request->module_name : nullptr);
    return ScanPattern(image.View(), request, out_result);
}

bool ResolveAddress(const CrimsonScanResolveRequest* request, CrimsonScanResolveResult* out_result) {
    // 整个公开解析调用期间持有模块引用，退出时自动释放。
    // Hold the module reference for the entire public resolve call; released automatically on exit.
    const HeldModuleImage image(request ? request->module_name : nullptr);
    return ResolveAddress(image.View(), request, out_result);
}

bool FindRttiVtable(const CrimsonRttiVtableRequest* request, CrimsonRttiVtableResult* out_result) {
    // 整个公开 RTTI 查询期间持有模块引用，退出时自动释放。
    // Hold the module reference for the entire public RTTI query; released automatically on exit.
    const HeldModuleImage image(request ? request->module_name : nullptr);
    return FindRttiVtable(image.View(), request, out_result);
}
bool InspectDetour(const void* entry, CrimsonDetourInfo* out_info) {
    if (!out_info || out_info->struct_size != sizeof(CrimsonDetourInfo)) return false;
    *out_info = {};
    out_info->struct_size = sizeof(CrimsonDetourInfo);
    FunctionEntryDetour detour{};
    if (!DecodeFunctionEntryDetour(static_cast<const std::uint8_t*>(entry), &detour)) return true;
    out_info->has_detour = 1;
    out_info->destination = const_cast<std::uint8_t*>(detour.destination);
    out_info->overwritten_bytes = static_cast<std::uint32_t>(detour.overwrittenBytes);
    if (detour.encoding)
        std::strncpy(out_info->encoding, detour.encoding, sizeof(out_info->encoding) - 1);
    // 解析跳转目标所属模块并把模块名以有界 UTF-8 复制进公开结构，避免 destination_module 恒空。
    // Resolve the module owning the jump target and copy its name into the public struct as bounded UTF-8 so destination_module is no longer always empty.
    if (detour.destination) {
        HMODULE owner = nullptr;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(detour.destination), &owner) && owner) {
            wchar_t path[MAX_PATH]{};
            const DWORD length = GetModuleFileNameW(owner, path, MAX_PATH);
            if (length > 0 && length < MAX_PATH) {
                path[length] = L'\0';
                const wchar_t* base = path;
                for (const wchar_t* p = path; *p; ++p) {
                    if (*p == L'\\' || *p == L'/') base = p + 1;
                }
                char utf8[MAX_PATH * 3]{};
                if (WideCharToMultiByte(CP_UTF8, 0, base, -1, utf8, static_cast<int>(sizeof(utf8)), nullptr, nullptr) > 0) {
                    std::strncpy(out_info->destination_module, utf8, sizeof(out_info->destination_module) - 1);
                }
            }
        }
    }
    return true;
}

void ResetScannerCaches() {
    {
        std::lock_guard<std::mutex> lock(g_pointerSlotIndexMutex);
        g_pointerSlotIndexAttempted = false;
        g_pointerSlotIndexReady.store(false, std::memory_order_release);
        g_pointerSlotIndex.clear();
        g_pointerSlotDataRanges.clear();
    }
    {
        std::lock_guard<std::mutex> lock(g_functionEntryIndexMutex);
        g_functionEntryIndexAttempted = false;
        g_functionEntryIndex.clear();
    }
    std::lock_guard<std::mutex> lock(g_rttiIndexMutex);
    g_rttiIndices.clear();
}

} // namespace cmm::scanner
