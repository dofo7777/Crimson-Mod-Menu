#pragma once

#include "crimson_mod_menu_api.h"

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace cmm {

// 拥有字符串所有权的设置值
struct OwnedSettingValue {
    CrimsonSettingValueType type = CRIMSON_VALUE_NONE;
    bool                    bool_val = false;
    std::int32_t            int_val = 0;
    float                   float_val = 0.0f;
    std::string             str_val;
    CrimsonColorRGBA        color_val{255, 255, 255, 255};

    static OwnedSettingValue FromC(const CrimsonSettingValue& v);
    CrimsonSettingValue ToC() const;
};

struct RegisteredItem {
    std::string              key;
    std::string              title;
    std::string              description;
    CrimsonControlType       control_type = CRIMSON_CONTROL_TOGGLE;
    OwnedSettingValue        default_value;
    OwnedSettingValue        current_value;

    // 控件约束
    float                    min_value = 0.0f;
    float                    max_value = 1.0f;
    float                    step = 1.0f;
    bool                     is_integer = false;
    std::string              value_format;
    std::vector<std::string> options;
    std::uint32_t            max_length = 64;
    std::string              placeholder;
    std::string              button_text;
    bool                     read_only = false;
};

struct RegisteredSection {
    std::string                 key;
    std::string                 title;
    std::vector<RegisteredItem> items;
};

struct RegisteredTab {
    std::string                    key;
    std::string                    title;
    bool                           is_homepage = false;
    bool                           content_loaded = false;
    std::string                    loaded_lang_code;
    std::vector<RegisteredSection> sections;
};

struct RegisteredHomepage {
    bool        loaded = false;
    std::string loaded_lang_code;
    std::string title;
    std::string summary;
    std::string author;
    std::string version;
};

struct ButtonHandler {
    CrimsonModButtonCallbackFn fn = nullptr;
    void*                      user_data = nullptr;
};

struct ItemActivatedHandler {
    CrimsonModItemActivatedFn fn = nullptr;
    void*                     user_data = nullptr;
};

struct RegisteredMod {
    std::string                  mod_id;
    std::string                  fallback_name;
    std::string                  mod_name;
    std::string                  mod_version;
    std::string                  mod_author;
    std::string                  mod_description;
    bool                         has_homepage = false;
    void*                        user_data = nullptr;

    bool                         info_loaded = false;
    std::string                  info_lang_code;
    bool                         tabs_loaded = false;
    std::string                  tabs_lang_code;
    RegisteredHomepage           homepage;

    std::vector<RegisteredTab>   tabs;

    CrimsonModGetInfoFn          get_mod_info = nullptr;
    CrimsonModGetTabsFn          get_tabs = nullptr;
    CrimsonModGetTabContentFn    get_tab_content = nullptr;
    CrimsonModGetHomepageFn      get_homepage = nullptr;
    CrimsonModOnSettingChangedFn on_setting_changed = nullptr;
    CrimsonModOnItemActivatedFn  on_item_activated = nullptr;
    CrimsonModOnButtonClickedFn  on_button_clicked = nullptr;
    CrimsonModResetDefaultsFn    reset_defaults = nullptr;
    CrimsonModSaveSettingsFn     save_settings = nullptr;

    std::unordered_map<std::string, ButtonHandler>        button_handlers;
    std::unordered_map<std::string, ItemActivatedHandler> activated_handlers;
};

// 线程安全的模组注册与按需懒加载中心
class ModRegistry {
public:
    static ModRegistry& Instance();

    void Clear();

    bool RegisterMod(const CrimsonModRegistration* reg);
    bool UnregisterMod(const std::string& mod_id);

    // 按需懒加载接口（在 UI 打开/切换页签/切换语言时调用）
    void EnsureModListInfoLoaded(const std::string& lang_code);
    void EnsureModTabsLoaded(std::size_t mod_index, const std::string& lang_code);
    void EnsureTabContentLoaded(std::size_t mod_index, std::size_t tab_index, const std::string& lang_code);

    // 动态刷新与实时修改 API
    bool RefreshTab(const std::string& mod_id, const std::string& tab_key);
    void RefreshModList();
    bool SetItemTitle(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, const std::string& new_title);
    bool SetItemDescription(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, const std::string& new_desc);
    bool SetItemValue(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, const OwnedSettingValue& new_value);
    bool RegisterButtonHandler(const std::string& mod_id, const std::string& item_key, CrimsonModButtonCallbackFn fn, void* user_data);
    bool RegisterItemActivatedHandler(const std::string& mod_id, const std::string& item_key, CrimsonModItemActivatedFn fn, void* user_data);

    std::vector<RegisteredMod> GetModsSnapshot() const;
    std::size_t GetModCount() const;
    std::uint64_t GetRevision() const;

    bool ApplySettingChange(const std::string& mod_id,
                            const std::string& tab_key,
                            const std::string& item_key,
                            const OwnedSettingValue& new_value);

    // 交互（delta_direction: 0 激活/确认, -1 减少/上一项, +1 增加/下一项）
    bool InteractWithItem(std::size_t mod_index,
                          std::size_t tab_index,
                          std::size_t section_index,
                          std::size_t item_index,
                          int delta_direction,
                          OwnedSettingValue* out_new_value = nullptr);

    // 触发设置项激活事件（F / Enter / 点击设置项）
    bool NotifyItemActivated(std::size_t mod_index,
                             std::size_t tab_index,
                             std::size_t section_index,
                             std::size_t item_index);

    bool SetItemTextValue(std::size_t mod_index,
                          std::size_t tab_index,
                          std::size_t section_index,
                          std::size_t item_index,
                          const std::string& new_text);

    bool ResetToDefaults(std::size_t mod_index, int tab_index = -1);
    bool SaveMod(std::size_t mod_index);

    static std::string FormatItemValue(const RegisteredItem& item);

private:
    ModRegistry() = default;

    mutable std::mutex         m_mutex;
    std::vector<RegisteredMod> m_mods;
    std::uint64_t              m_revision = 1;
};

} // namespace cmm
