#pragma once

#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

namespace cmm {

// 宿主 UI 内置多语言管理器（仅负责宿主自身界面文案，模组文案由模组按游戏语言动态返回）
class I18nManager {
public:
    static I18nManager& Instance();

    // 由游戏界面自动检测设置当前语言（若用户已手动指定语言则忽略）
    void SetActiveLanguage(std::string_view lang_code);
    // 手动覆盖显示语言；传空或 "Auto" 时恢复自动跟随游戏语言
    void SetManualLanguageOverride(std::string_view lang_code);
    std::string GetActiveLanguage() const;

    // 查询当前激活语言下的宿主内置文本
    std::string GetText(std::string_view key, const char* fallback = "") const;
    const char* FindText(std::string_view key) const;
    const char* FindTextOr(std::string_view key, const char* fallback) const;

private:
    I18nManager();
    void EnsureBuiltinLocked();

    mutable std::mutex m_mutex;
    std::string        m_active_lang = "zho-cn";
    std::string        m_game_lang = "zho-cn";
    bool               m_manual_override = false;
    bool               m_builtin_loaded = false;

    std::unordered_map<std::string, std::unordered_map<std::string, std::string>> m_table;
};

} // namespace cmm
