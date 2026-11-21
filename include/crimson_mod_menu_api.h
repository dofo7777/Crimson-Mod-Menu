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
//  10. CrimsonModMenu_UpdateTabs          实时标记页签列表需要更新（仅在菜单打开且为当前模组时刷新）
//  11. CrimsonModMenu_UpdateTabContent    实时更新任意页签的配置类别与内容（非当前页或未打开时不触发渲染）
//  12. CrimsonModMenu_SetItemVisible      实时设置配置项可见性
//  13. CrimsonModMenu_SetSectionVisible   实时设置配置分组可见性
//  14. CrimsonModMenu_SetCustomRowHeight  实时修改自绘配置行高度（宽度由宿主统一控制）
//  15. CrimsonModMenu_OpenCustomPage      打开第三层模组完全自绘页面（完整接管键盘/手柄/鼠标生命周期）
//  16. CrimsonModMenu_CloseCustomPage     关闭第三层自定义页面返回设置页
//  17. CrimsonModMenu_GetVisibleItems     查询当前屏幕上实际可见的配置项列表
//  18. CrimsonModMenu_IsMenuOpen          查询模组菜单当前是否处于打开状态
//  19. CrimsonModMenu_Shutdown            卸载前停止宿主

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
    CRIMSON_CONTROL_GAMEPAD_BIND   = 13, // 手柄按键绑定（仅接受手柄输入，与键盘绑定互不兼容）
    CRIMSON_CONTROL_CUSTOM_ROW     = 14  // 模组完全自绘配置行（宽度由宿主决定，高度可由模组实时调整）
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

    // 自绘行初始高度（用于 CUSTOM_ROW，虚拟 1080p 像素，<=0 时默认 64）
    float       custom_height;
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
    uint8_t                   hidden;       // 1 为隐藏（不渲染且跳过焦点）
    uint8_t                   reserved[2];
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

// 完整配置保存快照条目（用户请求保存时一次性下发全量配置项）
typedef struct CrimsonModConfigEntry {
    const char*         tab_key;
    const char*         item_key;
    CrimsonSettingValue value;
} CrimsonModConfigEntry;

// 自绘行 / 第三层自定义页面共享绘制上下文（1920x1080 虚拟坐标系）
typedef struct CrimsonCustomRenderContext {
    void*       d2d1_render_target;         // ID2D1RenderTarget*
    void*       dwrite_factory;             // IDWriteFactory*
    float       left;
    float       top;
    float       right;
    float       bottom;
    float       mouse_x;
    float       mouse_y;
    int         focused;
    int         hovered;
    int         input_device;               // 0 = KeyboardMouse, 1 = Gamepad
    const char* lang_code;
} CrimsonCustomRenderContext;

typedef enum CrimsonCustomInputKind {
    CRIMSON_INPUT_ACTION         = 0,
    CRIMSON_INPUT_KEY_DOWN       = 1,
    CRIMSON_INPUT_KEY_UP         = 2,
    CRIMSON_INPUT_CHAR           = 3,
    CRIMSON_INPUT_MOUSE_MOVE     = 4,
    CRIMSON_INPUT_MOUSE_DOWN     = 5,
    CRIMSON_INPUT_MOUSE_UP       = 6,
    CRIMSON_INPUT_MOUSE_WHEEL    = 7,
    CRIMSON_INPUT_GAMEPAD_BUTTON = 8,
    CRIMSON_INPUT_GAMEPAD_AXIS   = 9
} CrimsonCustomInputKind;

typedef enum CrimsonCustomNavAction {
    CRIMSON_NAV_NONE     = 0,
    CRIMSON_NAV_UP       = 1,
    CRIMSON_NAV_DOWN     = 2,
    CRIMSON_NAV_LEFT     = 3,
    CRIMSON_NAV_RIGHT    = 4,
    CRIMSON_NAV_ACTIVATE = 5,
    CRIMSON_NAV_BACK     = 6,
    CRIMSON_NAV_RESET    = 7,
    CRIMSON_NAV_SAVE     = 8,
    CRIMSON_NAV_PREV_TAB = 9,
    CRIMSON_NAV_NEXT_TAB = 10
} CrimsonCustomNavAction;

typedef struct CrimsonCustomInputEvent {
    CrimsonCustomInputKind kind;
    CrimsonCustomNavAction action;
    uint32_t               key_code;        // 键盘 VK 或手柄 XINPUT_GAMEPAD_* 掩码
    uint32_t               char_code;       // Unicode 字符码点（CRIMSON_INPUT_CHAR）
    int                    mouse_button;    // 0=无, 1=左键, 2=右键, 3=中键
    float                  mouse_x;
    float                  mouse_y;
    float                  wheel_delta;
    float                  axis_lx;         // 手柄左摇杆 X [-1, 1]
    float                  axis_ly;         // 手柄左摇杆 Y [-1, 1]
} CrimsonCustomInputEvent;

// 第三层完全自绘页面回调集合
typedef struct CrimsonModCustomPageCallbacks {
    void (*on_enter)(const char* page_id, void* user_data);
    void (*on_render)(const char* page_id, const CrimsonCustomRenderContext* ctx, void* user_data);
    int  (*on_input)(const char* page_id, const CrimsonCustomInputEvent* ev, void* user_data);
    void (*on_exit)(const char* page_id, void* user_data);
} CrimsonModCustomPageCallbacks;

// 当前屏幕上可见配置项信息（由 CrimsonModMenu_GetVisibleItems 返回）
typedef struct CrimsonVisibleItemInfo {
    const char* tab_key;
    const char* item_key;
    float       top;
    float       bottom;
    uint8_t     is_focused;
    uint8_t     is_hovered;
    uint8_t     reserved[2];
} CrimsonVisibleItemInfo;

// 游戏叠加层绘制上下文（每帧直接绘制到游戏画面，不接管键鼠手柄输入）
typedef struct CrimsonOverlayRenderContext {
    void*   d2d1_render_target;             // ID2D1RenderTarget*
    void*   dwrite_factory;                 // IDWriteFactory*
    float   width;                          // 屏幕宽度（像素）
    float   height;                         // 屏幕高度（像素）
    int     menu_open;                      // 1 表示 Mod Menu 当前处于打开状态（Mod Menu 始终绘制在最顶层）
} CrimsonOverlayRenderContext;

typedef void (*CrimsonModOverlayRenderFn)(const char* layer_id, const CrimsonOverlayRenderContext* ctx, void* user_data);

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
typedef void (*CrimsonModSaveConfigFn)(const CrimsonModConfigEntry* entries, uint32_t entry_count, void* user_data);

// 自绘配置行生命周期回调
typedef void (*CrimsonModCustomRowEnterFn)(const char* tab_key, const char* item_key, void* user_data);
typedef void (*CrimsonModCustomRowExitFn)(const char* tab_key, const char* item_key, void* user_data);
typedef void (*CrimsonModCustomRowRenderFn)(const char* tab_key, const char* item_key, const CrimsonCustomRenderContext* ctx, void* user_data);
typedef int  (*CrimsonModCustomRowInputFn)(const char* tab_key, const char* item_key, const CrimsonCustomInputEvent* ev, void* user_data);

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
    CrimsonModOnSettingChangedFn on_setting_changed; // 可选：单项配置 x 被修改时通知
    CrimsonModOnItemActivatedFn  on_item_activated;  // 配置项激活事件
    CrimsonModOnButtonClickedFn  on_button_clicked;  // 按钮触发回调
    CrimsonModResetDefaultsFn    reset_defaults;
    CrimsonModSaveSettingsFn     save_settings;      // 兼容旧版保存通知
    CrimsonModSaveConfigFn       on_save_config;     // 完整配置列表保存回调（用户请求保存时下发全量配置）
    CrimsonModCustomRowEnterFn   on_custom_row_enter;
    CrimsonModCustomRowExitFn    on_custom_row_exit;
    CrimsonModCustomRowRenderFn  on_custom_row_render;
    CrimsonModCustomRowInputFn   on_custom_row_input;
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
CRIMSON_HOST_API int  CrimsonModMenu_UpdateTabs(const char* mod_id);
CRIMSON_HOST_API int  CrimsonModMenu_UpdateTabContent(const char* mod_id, const char* tab_key, const CrimsonModTabContent* new_content);
CRIMSON_HOST_API int  CrimsonModMenu_SetItemVisible(const char* mod_id, const char* tab_key, const char* item_key, int visible);
CRIMSON_HOST_API int  CrimsonModMenu_SetSectionVisible(const char* mod_id, const char* tab_key, const char* section_key, int visible);
CRIMSON_HOST_API int  CrimsonModMenu_SetCustomRowHeight(const char* mod_id, const char* tab_key, const char* item_key, float height);
CRIMSON_HOST_API int  CrimsonModMenu_OpenCustomPage(const char* mod_id, const char* page_id, const CrimsonModCustomPageCallbacks* callbacks, void* user_data);
CRIMSON_HOST_API int  CrimsonModMenu_CloseCustomPage(const char* mod_id);
CRIMSON_HOST_API int  CrimsonModMenu_GetVisibleItems(const char* mod_id, CrimsonVisibleItemInfo* out_items, uint32_t max_count, uint32_t* out_total_count);
CRIMSON_HOST_API int  CrimsonModMenu_IsMenuOpen(void);
CRIMSON_HOST_API int  CrimsonModMenu_RegisterOverlayLayer(const char* mod_id, const char* layer_id, const char* display_name, int32_t z_order, CrimsonModOverlayRenderFn render_fn, void* user_data);
CRIMSON_HOST_API int  CrimsonModMenu_UnregisterOverlayLayer(const char* mod_id, const char* layer_id);
CRIMSON_HOST_API int  CrimsonModMenu_SetOverlayLayerOrder(const char* mod_id, const char* layer_id, int32_t z_order);
CRIMSON_HOST_API int  CrimsonModMenu_SetOverlayLayerEnabled(const char* mod_id, const char* layer_id, int enabled);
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
typedef int  (*CrimsonModMenuUpdateTabsFn)(const char* mod_id);
typedef int  (*CrimsonModMenuUpdateTabContentFn)(const char* mod_id, const char* tab_key, const CrimsonModTabContent* new_content);
typedef int  (*CrimsonModMenuSetItemVisibleFn)(const char* mod_id, const char* tab_key, const char* item_key, int visible);
typedef int  (*CrimsonModMenuSetSectionVisibleFn)(const char* mod_id, const char* tab_key, const char* section_key, int visible);
typedef int  (*CrimsonModMenuSetCustomRowHeightFn)(const char* mod_id, const char* tab_key, const char* item_key, float height);
typedef int  (*CrimsonModMenuOpenCustomPageFn)(const char* mod_id, const char* page_id, const CrimsonModCustomPageCallbacks* callbacks, void* user_data);
typedef int  (*CrimsonModMenuCloseCustomPageFn)(const char* mod_id);
typedef int  (*CrimsonModMenuGetVisibleItemsFn)(const char* mod_id, CrimsonVisibleItemInfo* out_items, uint32_t max_count, uint32_t* out_total_count);
typedef int  (*CrimsonModMenuIsMenuOpenFn)(void);
typedef int  (*CrimsonModMenuRegisterOverlayLayerFn)(const char* mod_id, const char* layer_id, const char* display_name, int32_t z_order, CrimsonModOverlayRenderFn render_fn, void* user_data);
typedef int  (*CrimsonModMenuUnregisterOverlayLayerFn)(const char* mod_id, const char* layer_id);
typedef int  (*CrimsonModMenuSetOverlayLayerOrderFn)(const char* mod_id, const char* layer_id, int32_t z_order);
typedef int  (*CrimsonModMenuSetOverlayLayerEnabledFn)(const char* mod_id, const char* layer_id, int enabled);

#ifdef __cplusplus
}
#endif
