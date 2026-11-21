#pragma once

#include <dwrite_3.h>
#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace cmm {

// 运行时从游戏 PAMT/PAZ 归档直接解压到内存的原生字体加载器（绝不复制字体文件到磁盘）
class FontLoader {
public:
    static FontLoader& Instance();

    // 初始化：定位游戏根目录并索引 0012/0.pamt 中的 ui/fonts/*.ttf 条目
    bool Initialize(HMODULE selfModule, IDWriteFactory* dwriteFactory = nullptr, const std::filesystem::path& gameRootOverride = {});
    void Shutdown();

    // 针对指定语言代码（如 "zho-cn", "eng"）从游戏归档加载字体并返回字体族名
    std::wstring ResolveFontFamilyForLanguage(const std::string& langCode);

    // 返回已注册内存字体的 DirectWrite 自定义字体集（未加载到游戏字体时返回 nullptr，回退系统字体集）
    IDWriteFontCollection* GetFontCollection() const;

    // 获取当前活动语言的兜底系统字体族名
    std::wstring GetFallbackFontFamily(const std::string& langCode) const;

    // 诊断信息：已成功从游戏归档加载到内存的字体数量
    std::size_t GetLoadedGameFontCount() const;

private:
    FontLoader() = default;
    ~FontLoader() { Shutdown(); }

    struct FontArchiveEntry {
        std::uint32_t pazIndex = 0;
        std::uint32_t offset = 0;
        std::uint32_t compressedSize = 0;
        std::uint32_t originalSize = 0;
        std::uint32_t flags = 0;
        std::filesystem::path archiveDirectory;
    };

    struct LoadedMemoryFont {
        std::vector<std::uint8_t> ttfBytes;
        HANDLE                    gdiFontHandle = nullptr;
        std::wstring              familyName;
    };

    bool IndexGameFontArchives();
    bool LoadFontFromArchive(const std::string& resourcePath, std::vector<std::uint8_t>* outBytes) const;
    bool RegisterMemoryFont(const std::string& cacheKey, std::vector<std::uint8_t>&& ttfBytes, std::wstring* outFamily);
    void RebuildDWriteFontCollection();

    mutable std::mutex                                     m_mutex;
    std::filesystem::path                                  m_gameRoot;
    std::unordered_map<std::string, FontArchiveEntry>      m_archiveEntries;
    std::unordered_map<std::string, LoadedMemoryFont>      m_loadedFonts;
    std::string                                            m_currentLang;
    std::wstring                                           m_currentFamily;

    IDWriteFactory5*                                       m_dwriteFactory5 = nullptr;
    IDWriteInMemoryFontFileLoader*                         m_memFontLoader = nullptr;
    IDWriteFontCollection1*                                m_fontCollection = nullptr;
    bool                                                   m_loaderRegistered = false;
    bool                                                   m_initialized = false;
};

} // namespace cmm
