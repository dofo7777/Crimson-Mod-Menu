#pragma once

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Crimson Mod Menu C API (ABI v1)
// 宿主 CrimsonModMenu.asi 导出接口：
//   1. CrimsonModMenu_Register            注册或更新模组提供者（按需懒加载 + 动态多语言）
//   2. CrimsonModMenu_Unregister          注销已注册模组
//   3. CrimsonModMenu_RefreshTab          立即刷新指定模组与页签（tab_key 为 NULL 时刷新页签列表及当前页签）
//   4. CrimsonModMenu_RefreshModList      立即刷新模组列表信息
//   5. CrimsonModMenu_SetItemTitle        实时修改设置项标题
//   6. CrimsonModMenu_SetItemDescription  实时修改设置项说明
//   7. CrimsonModMenu_SetItemValue        实时更新设置项当前值
//   8. CrimsonModMenu_RegisterButton      注册按钮触发回调
//   9. CrimsonModMenu_RegisterItemActivated 注册设置项激活事件回调
//  10. CrimsonModMenu_Shutdown            卸载前停止宿主

#define CRIMSON_MOD_SETTINGS_ABI_VERSION 1u

// 控件类型
typedef enum CrimsonControlType {
    CRIMSON_CONTROL_TOGGLE         = 0,  // 布尔开关（On/Off）
    CRIMSON_CONTROL_SLIDER         = 1,  // 滑动条（整数或浮点步进）
    CRIMSON_CONTROL_DROPDOWN       = 2,  // 单选枚举切换
    CRIMSON_CONTROL_KEYBIND        = 3,  // 键盘按键绑定（仅接受键盘输入）
    CRIMSON_CONTROL_BUTTON         = 4,  // 动作按钮
    CRIMSON_CONTROL_TEXT           = 5,  // 单行文本输入框
    CRIMSON_CONTROL_COLOR          = 6,  // RGBA 颜色控件
    CRIMSON_CONTROL_LONG_TEXT      = 7,  // 只读多行说明块
    CRIMSON_CONTROL_ENUM_BUTTON    = 8,  // 枚举 + 动作按钮
    CRIMSON_CONTROL_NUMBER         = 9,  // 数字输入与步进控件
    CRIMSON_CONTROL_MULTILINE_TEXT = 10, // 多行文本输入框
    CRIMSON_CONTROL_DATE           = 11, // 日期控件（YYYY-MM-DD）
    CRIMSON_CONTROL_TIME           = 12, // 时间控件（HH:MM:SS）
    CRIMSON_CONTROL_GAMEPAD_BIND   = 13  // 手柄按键绑定（仅接受手柄输入，与键盘绑定互不兼容）
} CrimsonControlType;

// 值类型
typedef enum CrimsonSettingValueType {
    CRIMSON_VALUE_NONE   = 0,
    CRIMSON_VALUE_BOOL   = 1,
    CRIMSON_VALUE_INT    = 2,
    CRIMSON_VALUE_FLOAT  = 3,
    CRIMSON_VALUE_STRING = 4,
    CRIMSON_VALUE_COLOR  = 5
} CrimsonSettingValueType;

// RGBA 颜色
typedef struct CrimsonColorRGBA {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
} CrimsonColorRGBA;

// 设置项数值
typedef struct CrimsonSettingValue {
    CrimsonSettingValueType type;
    union {
        uint8_t          bool_val;   // 0 或 1
        int32_t          int_val;
        float            float_val;
        const char*      str_val;    // UTF-8 字符串
        CrimsonColorRGBA color_val;
    };
} CrimsonSettingValue;

// 控件约束
typedef struct CrimsonSettingConstraints {
    // 数值范围（用于 SLIDER / NUMBER）
    float       min_value;
    float       max_value;
    float       step;
    uint8_t     is_integer;         // 1 为整数，0 为浮点
    const char* value_format;       // 可选格式，如 "%.2f" 或 "%d%%"

    // 枚举选项（用于 DROPDOWN / ENUM_BUTTON）
    const char* const* options;     // 已按当前 lang_code 本地化的 UTF-8 选项数组
    uint32_t           option_count;

    // 文本约束（用于 TEXT / MULTILINE_TEXT）
    uint32_t    max_length;
    const char* placeholder;

    // 按钮文案（用于 BUTTON / ENUM_BUTTON）
    const char* button_text;
} CrimsonSettingConstraints;

// 单个设置项定义（由模组按宿主传入的 lang_code 动态返回本地化文本）
typedef struct CrimsonModSettingItem {
    const char*               key;          // 唯一键，如 "RouteEnabled"
    const char*               title;        // 已本地化的 UTF-8 标题
    const char*               description;  // 已本地化的 UTF-8 说明或 LONG_TEXT 正文
    CrimsonControlType        control_type;
    CrimsonSettingValue       default_value;
    CrimsonSettingValue       current_value;
    CrimsonSettingConstraints constraints;
    uint8_t                   read_only;    // 1 为只读，不参与恢复默认
    uint8_t                   reserved[3];
} CrimsonModSettingItem;

// 设置分组
typedef struct CrimsonModSection {
    const char*                  key;
    const char*                  title;      // 已本地化的 UTF-8 分组标题
    const CrimsonModSettingItem* items;
    uint32_t                     item_count;
} CrimsonModSection;

// 页签描述符（打开模组时按需请求）
typedef struct CrimsonModTabDescriptor {
    const char* key;
    const char* title;                      // 已本地化的 UTF-8 页签标题
} CrimsonModTabDescriptor;

typedef struct CrimsonModTabList {
    const CrimsonModTabDescriptor* tabs;
    uint32_t                       tab_count;
} CrimsonModTabList;

// 单个页签的设置内容（切换页签或刷新时按需请求）
typedef struct CrimsonModTabContent {
    const CrimsonModSection* sections;
    uint32_t                 section_count;
} CrimsonModTabContent;

// 模组基础信息（打开主菜单或切换语言时请求）
typedef struct CrimsonModInfo {
    const char* mod_name;                   // 已本地化的模组名称
    const char* mod_description;            // 已本地化的模组简介
} CrimsonModInfo;

// 可选的模组主页信息
typedef struct CrimsonModHomepage {
    const char* title;                      // 主页标题
    const char* summary;                    // 主页正文说明
    const char* author;                     // 可选覆盖作者
    const char* version;                    // 可选覆盖版本
} CrimsonModHomepage;

// 模组 -> 宿主 按需查询与事件回调（宿主会在回调返回前深拷贝所有字符串与结构体）
typedef int  (*CrimsonModGetInfoFn)(const char* lang_code, CrimsonModInfo* out_info, void* user_data);
typedef int  (*CrimsonModGetTabsFn)(const char* lang_code, CrimsonModTabList* out_tabs, void* user_data);
typedef int  (*CrimsonModGetTabContentFn)(const char* tab_key, const char* lang_code, CrimsonModTabContent* out_content, void* user_data);
typedef int  (*CrimsonModGetHomepageFn)(const char* lang_code, CrimsonModHomepage* out_homepage, void* user_data);

typedef void (*CrimsonModOnSettingChangedFn)(const char* tab_key, const char* item_key, const CrimsonSettingValue* new_value, void* user_data);
typedef void (*CrimsonModOnItemActivatedFn)(const char* tab_key, const char* item_key, void* user_data);
typedef void (*CrimsonModOnButtonClickedFn)(const char* tab_key, const char* item_key, void* user_data);
typedef void (*CrimsonModResetDefaultsFn)(const char* tab_key, void* user_data);
typedef void (*CrimsonModSaveSettingsFn)(void* user_data);

// 独立注册按钮 / 激活事件的回调函数签名
typedef void (*CrimsonModButtonCallbackFn)(const char* mod_id, const char* item_key, void* user_data);
typedef void (*CrimsonModItemActivatedFn)(const char* mod_id, const char* tab_key, const char* item_key, void* user_data);

// 模组注册描述（调用 CrimsonModMenu_Register 传入，不预先加载所有设置项）
typedef struct CrimsonModRegistration {
    uint32_t    abi_version;                // 必须等于 CRIMSON_MOD_SETTINGS_ABI_VERSION (1)
    const char* mod_id;                     // 唯一模组 ID
    const char* fallback_name;              // 兜底名称（当 get_mod_info 未提供时使用）
    const char* mod_version;                // 版本号
    const char* mod_author;                 // 作者
    uint8_t     has_homepage;               // 1 表示提供可选模组主页
    uint8_t     reserved[3];
    void*       user_data;                  // 透传给所有回调的用户指针

    CrimsonModGetInfoFn          get_mod_info;
    CrimsonModGetTabsFn          get_tabs;
    CrimsonModGetTabContentFn    get_tab_content;
    CrimsonModGetHomepageFn      get_homepage;       // has_homepage == 1 时有效
    CrimsonModOnSettingChangedFn on_setting_changed;
    CrimsonModOnItemActivatedFn  on_item_activated;  // 设置项激活事件
    CrimsonModOnButtonClickedFn  on_button_clicked;  // 按钮触发回调
    CrimsonModResetDefaultsFn    reset_defaults;
    CrimsonModSaveSettingsFn     save_settings;
} CrimsonModRegistration;

// 宿主导出接口
#ifdef CRIMSON_MOD_MENU_HOST_EXPORTS
#define CRIMSON_HOST_API __declspec(dllexport)
#else
#define CRIMSON_HOST_API
#endif

CRIMSON_HOST_API int  CrimsonModMenu_Register(const CrimsonModRegistration* reg);
CRIMSON_HOST_API int  CrimsonModMenu_Unregister(const char* mod_id);
CRIMSON_HOST_API int  CrimsonModMenu_RefreshTab(const char* mod_id, const char* tab_key);
CRIMSON_HOST_API void CrimsonModMenu_RefreshModList(void);
CRIMSON_HOST_API int  CrimsonModMenu_SetItemTitle(const char* mod_id, const char* tab_key, const char* item_key, const char* new_title);
CRIMSON_HOST_API int  CrimsonModMenu_SetItemDescription(const char* mod_id, const char* tab_key, const char* item_key, const char* new_description);
CRIMSON_HOST_API int  CrimsonModMenu_SetItemValue(const char* mod_id, const char* tab_key, const char* item_key, const CrimsonSettingValue* new_value);
CRIMSON_HOST_API int  CrimsonModMenu_RegisterButton(const char* mod_id, const char* item_key, CrimsonModButtonCallbackFn fn, void* user_data);
CRIMSON_HOST_API int  CrimsonModMenu_RegisterItemActivated(const char* mod_id, const char* item_key, CrimsonModItemActivatedFn fn, void* user_data);
CRIMSON_HOST_API void CrimsonModMenu_Shutdown(void);

typedef int  (*CrimsonModMenuRegisterFn)(const CrimsonModRegistration* reg);
typedef int  (*CrimsonModMenuUnregisterFn)(const char* mod_id);
typedef int  (*CrimsonModMenuRefreshTabFn)(const char* mod_id, const char* tab_key);
typedef void (*CrimsonModMenuRefreshModListFn)(void);
typedef int  (*CrimsonModMenuSetItemTitleFn)(const char* mod_id, const char* tab_key, const char* item_key, const char* new_title);
typedef int  (*CrimsonModMenuSetItemDescriptionFn)(const char* mod_id, const char* tab_key, const char* item_key, const char* new_description);
typedef int  (*CrimsonModMenuSetItemValueFn)(const char* mod_id, const char* tab_key, const char* item_key, const CrimsonSettingValue* new_value);
typedef int  (*CrimsonModMenuRegisterButtonFn)(const char* mod_id, const char* item_key, CrimsonModButtonCallbackFn fn, void* user_data);
typedef int  (*CrimsonModMenuRegisterItemActivatedFn)(const char* mod_id, const char* item_key, CrimsonModItemActivatedFn fn, void* user_data);

#ifdef __cplusplus
}
#endif
