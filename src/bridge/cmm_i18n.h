#pragma once

// 文件用途：宿主 UI 内置多语言（i18n）管理器的接口声明
// File purpose: interface declarations for the host UI's built-in internationalization (i18n) manager

#include <array>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

namespace cmm {

// 语言描述符：语言代码 + 该语言的母语名称
// Language descriptor: language code plus the language's own native name
struct LanguageDescriptor {
    const char* code;         // 游戏语言代码（如 "zho-cn", "eng", "Auto"）
                             // Game language code (e.g. "zho-cn", "eng", "Auto")
    const char* native_name;  // 该语言自身的名称（如 "简体中文", "English", "日本語"）
                             // The language's own name (e.g. "简体中文", "English", "日本語")
};

// 宿主 UI 内置多语言管理器（仅负责宿主自身界面文案，模组文案由模组按游戏语言动态返回）
// Built-in i18n manager for the host UI (handles only the host's own UI strings; mod strings are returned dynamically by mods per game language)
class I18nManager {
public:
    static I18nManager& Instance();

    // 语言表（0 为 Auto，1..15 为游戏支持的 15 种语言）
    // Language table (index 0 is Auto, 1..15 are the 15 languages supported by the game)
    static const std::array<LanguageDescriptor, 16>& GetSupportedLanguages();
    // 按代码或名称查找语言在选项表中的下标
    // Find a language's option index by code or name
    static int FindLanguageOptionIndex(std::string_view codeOrName);
    // 按代码或名称查找语言描述符
    // Find a language descriptor by code or name
    static const LanguageDescriptor& FindLanguageDescriptor(std::string_view codeOrName);
    // 将代码或名称规范化为标准语言代码
    // Canonicalize a code or name into a standard language code
    static std::string CanonicalizeLanguageCode(std::string_view codeOrName);
    // 解析当前系统区域语言代码（作为游戏语言检测失败时的回退）
    // Resolve the current system locale language code (fallback when game-language detection fails)
    static std::string ResolveSystemLanguageCode();
    // 从游戏 user_engine_option_save.xml 中解析 <OptionStringVector Name="_textLanguage" _value="..."/>
    // Parse <OptionStringVector Name="_textLanguage" _value="..."/> from the game's user_engine_option_save.xml
    static std::string ParseGameLanguageFromOptionXml(std::string_view xmlText);
    // 从游戏 user_engine_option_save.xml 中解析 <OptionInt Name="_uiMinFontSize" _value="..."/>
    // 未设置时返回游戏默认值 15；有效范围 15-24。
    // Parse <OptionInt Name="_uiMinFontSize" _value="..."/> from the game's user_engine_option_save.xml.
    // Returns the game default 15 when absent; valid range is 15-24.
    static int ParseGameUiMinFontSizeFromOptionXml(std::string_view xmlText);
    // 检测游戏当前的最小字体大小设置：读取 user_engine_option_save.xml 的 _uiMinFontSize，缺失时返回默认值 15
    // Detect the game's current minimum font size: read _uiMinFontSize from user_engine_option_save.xml,
    // falling back to the default 15 when missing
    static int DetectGameUiMinFontSize();
    // 解析游戏选项文件（user_engine_option_save.xml）所在目录，供文件系统变更监听使用
    // Resolve the directory containing user_engine_option_save.xml for OS file-change notifications
    static std::wstring ResolveGameOptionDirectory();
    // 检测游戏当前语言：读取 user_engine_option_save.xml 的 _textLanguage，缺失时回退 Windows 系统区域
    // Detect the game's active language: read _textLanguage from user_engine_option_save.xml, falling back to Windows locale
    static std::string DetectGameLanguageCode();
    // 重新检测游戏语言并在变化时同步到 m_game_lang；返回当前生效语言是否发生变化
    // Re-detect the game language and sync m_game_lang on change; returns true if the active language changed
    bool RefreshDetectedGameLanguage();

    // 由游戏界面自动检测设置当前语言（若用户已手动指定语言则忽略）
    // Set the current language from game-side auto detection (ignored if the user manually set a language)
    void SetActiveLanguage(std::string_view lang_code);
    // 手动覆盖显示语言；传空或 "Auto" 时恢复优先跟随游戏语言，无法读取时使用系统语言
    // Manually override the display language; empty or "Auto" follows the game language first, falling back to the system language if detection fails
    void SetManualLanguageOverride(std::string_view lang_code);
    // 获取当前激活语言代码
    // Get the currently active language code
    std::string GetActiveLanguage() const;

    // 查询当前激活语言或指定语言下的宿主内置文本
    // Look up host built-in text for the active language or a specified language
    std::string GetText(std::string_view key, const char* fallback = "") const;
    std::string GetTextForLanguage(std::string_view lang_code, std::string_view key, const char* fallback = "") const;
    // 按 key 查找当前语言文本，找不到时返回空指针
    // Find text by key for the active language; returns nullptr if missing
    const char* FindText(std::string_view key) const;
    // 按 key 查找文本，找不到时返回 fallback
    // Find text by key, returning fallback if missing
    const char* FindTextOr(std::string_view key, const char* fallback) const;

private:
    I18nManager();
    // 在持锁状态下确保内置语言表已加载
    // Ensure the built-in language table is loaded while holding the lock
    void EnsureBuiltinLocked();

    mutable std::mutex m_mutex;               // 保护上述所有成员的互斥锁
                                              // Mutex guarding all members above
    std::string        m_active_lang;         // 当前激活语言
                                              // Currently active language
    std::string        m_game_lang;           // 游戏自动检测到的语言
                                              // Language auto-detected from the game
    bool               m_manual_override = false; // 是否存在手动覆盖
                                              // Whether a manual override is present
    bool               m_builtin_loaded = false;  // 内置语言表是否已加载
                                              // Whether the built-in table has been loaded

    // 双层映射：语言代码 -> (键 -> 文本)
    // Two-level map: language code -> (key -> text)
    std::unordered_map<std::string, std::unordered_map<std::string, std::string>> m_table;
};

} // namespace cmm
