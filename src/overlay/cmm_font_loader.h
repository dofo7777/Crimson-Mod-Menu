#pragma once

#include <dwrite_3.h>
#include <windows.h>
#include <wrl/client.h>

#include <cstdint>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

// 本文件：FontLoader 原生内存字体加载器声明 —— 运行时从游戏 PAMT/PAZ 归档直接解压字体到内存并注册进 DirectWrite
// This file: declares the FontLoader native in-memory font loader — decompresses fonts from the game's PAMT/PAZ archives straight into memory at runtime and registers them with DirectWrite.

namespace cmm {

// 运行时从游戏 PAMT/PAZ 归档直接解压到内存的原生字体加载器（绝不复制字体文件到磁盘）
// Native font loader that decompresses fonts from the game's PAMT/PAZ archives directly into memory at runtime (never writes font files to disk)
class FontLoader {
public:
    // 单例访问器
    // Singleton accessor
    static FontLoader& Instance();

    // 初始化：定位游戏根目录并索引 0012/0.pamt 中的 ui/fonts/*.ttf 条目
    // Initialize: locate the game root and index the ui/fonts/*.ttf entries in 0012/0.pamt
    bool Initialize(HMODULE selfModule, IDWriteFactory* dwriteFactory = nullptr, const std::filesystem::path& gameRootOverride = {});
    // 关闭并释放全部内存字体与 DWrite 资源
    // Shut down and release all in-memory fonts and DWrite resources
    void Shutdown();

    // 针对指定语言代码（如 "zho-cn", "eng"）从游戏归档加载字体并返回字体族名
    // Load the font for the given language code (e.g. "zho-cn", "eng") from the game archive and return its family name
    std::wstring ResolveFontFamilyForLanguage(const std::string& langCode);

    // 返回已注册内存字体的 DirectWrite 自定义字体集（未加载到游戏字体时返回 nullptr，回退系统字体集）
    // Return the DirectWrite custom font collection of registered in-memory fonts (nullptr when no game font is loaded, falls back to the system font collection)
    // 返回持有引用的集合：切换语言时 ResolveFontFamilyForLanguage 会重建并释放旧集合，调用方持有期间仍有效。
    // Returns an owning reference: a language switch in ResolveFontFamilyForLanguage rebuilds and releases the old collection, so it stays valid while the caller holds it.
    Microsoft::WRL::ComPtr<IDWriteFontCollection> GetFontCollection() const;
    // 原子复制当前已加载游戏字体并持有集合引用；不触发解包或系统回退。
    // Atomically copy the loaded game font and retain its collection without extraction or system fallback.
    bool CopyGameFont(wchar_t* family, uint32_t capacity, void** collection) const;
    // 后台预览复制字体字节，避免持有宿主字体集合或依赖宿主关闭后的内存。
    // Background previews copy font bytes without retaining host collections or depending on memory after host shutdown.
    bool CopyGameFontBytes(std::wstring& family, std::vector<std::uint8_t>& bytes) const;
    uint64_t GameFontRevision() const { return m_revision.load(std::memory_order_acquire); }

    // 获取当前活动语言的兜底系统字体族名
    // Get the fallback system font family name for the given language code
    std::wstring GetFallbackFontFamily(const std::string& langCode) const;

    // 诊断信息：已成功从游戏归档加载到内存的字体数量
    // Diagnostics: number of fonts successfully loaded into memory from the game archive
    std::size_t GetLoadedGameFontCount() const;

private:
    FontLoader() = default;
    ~FontLoader() { Shutdown(); }

    // 游戏归档中的单个字体条目索引记录
    // Index record of one font entry inside a game archive
    struct FontArchiveEntry {
        std::uint32_t pazIndex = 0;
        std::uint32_t offset = 0;
        std::uint32_t compressedSize = 0;
        std::uint32_t originalSize = 0;
        std::uint32_t flags = 0;
        std::filesystem::path archiveDirectory;
    };

    // 一份已加载到内存并注册进 GDI/DWrite 的字体
    // One font loaded into memory and registered with GDI/DWrite
    struct LoadedMemoryFont {
        std::vector<std::uint8_t> ttfBytes;
        HANDLE                    gdiFontHandle = nullptr;
        std::wstring              familyName;
    };

    // 扫描游戏根目录，建立 ui/fonts 资源路径 -> 归档条目的索引
    // Scan the game root and build the ui/fonts resource path -> archive entry index
    bool IndexGameFontArchives();
    // 从归档中解压出指定资源路径的原始字节
    // Decompress the raw bytes of the given resource path from an archive
    bool LoadFontFromArchive(const std::string& resourcePath, std::vector<std::uint8_t>* outBytes) const;
    // 注册一份内存字体（AddFontMemResourceEx + DWrite 内存文件加载器）
    // Register one in-memory font (AddFontMemResourceEx + DWrite in-memory file loader)
    bool RegisterMemoryFont(const std::string& cacheKey, std::vector<std::uint8_t>&& ttfBytes, std::wstring* outFamily);
    // 用已加载字体内容重建 DWrite 自定义字体集
    // Rebuild the DWrite custom font collection from the loaded fonts
    void RebuildDWriteFontCollection();

    mutable std::mutex                                     m_mutex;
    std::atomic<uint64_t>                                  m_revision{1};
    // 游戏根目录
    // Game root directory
    std::filesystem::path                                  m_gameRoot;
    // 资源路径 -> 归档条目
    // Resource path -> archive entry
    std::unordered_map<std::string, FontArchiveEntry>      m_archiveEntries;
    // 缓存键 -> 已加载字体
    // Cache key -> loaded font
    std::unordered_map<std::string, LoadedMemoryFont>      m_loadedFonts;
    // 当前语言代码与解析出的字体族名
    // Current language code and resolved font family name
    std::string                                            m_currentLang;
    std::wstring                                           m_currentFamily;

    // DWrite 5 工厂（创建内存字体加载器与字体集）
    // DWrite factory5 (creates the in-memory font loader and font collection)
    IDWriteFactory5*                                       m_dwriteFactory5 = nullptr;
    // DirectWrite 内存字体文件加载器
    // DirectWrite in-memory font file loader
    IDWriteInMemoryFontFileLoader*                         m_memFontLoader = nullptr;
    // 自定义内存字体集
    // Custom in-memory font collection
    IDWriteFontCollection1*                                m_fontCollection = nullptr;
    // 内存加载器是否已向 DWrite 注册
    // Whether the in-memory loader has been registered with DWrite
    bool                                                   m_loaderRegistered = false;
    // 是否已完成初始化
    // Whether initialization has completed
    bool                                                   m_initialized = false;
};

} // namespace cmm
