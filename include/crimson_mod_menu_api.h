// 宿主（CrimsonModMenu.asi）与模组之间的 C ABI 接口定义头文件
// C ABI interface header between the host (CrimsonModMenu.asi) and mods
#pragma once

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Crimson Mod Menu C API（ABI 第 1 版）
// Crimson Mod Menu C API (ABI v1)
// 宿主 CrimsonModMenu.asi 导出接口列表：
// Host export list of CrimsonModMenu.asi:
//   1. CrimsonModMenu_Register            注册或更新模组提供者（按需懒加载 + 动态多语言）
//      Register or update a mod provider (lazy loading + dynamic localization)
//   2. CrimsonModMenu_Unregister          注销已注册模组
//      Unregister a registered mod
//   3. CrimsonModMenu_RefreshTab          立即刷新指定模组与页签（tab_key 为 NULL 时刷新页签列表及当前页签）
//      Immediately refresh the given mod and tab (tab_key == NULL refreshes the tab list and current tab)
//   4. CrimsonModMenu_RefreshModList      立即刷新模组列表信息
//      Immediately refresh the mod list info
//   5. CrimsonModMenu_UpdateItem          实时合并修改设置项的所有数据（彻底修改选项的类型、值、约束、标题、说明、可见性与只读等）
//      Atomically update all data of a setting item at runtime (thoroughly modifies type, value, constraints, title, etc.)
//   6. CrimsonModMenu_RegisterButton      注册按钮触发回调
//      Register a button click callback
//   7. CrimsonModMenu_RegisterItemActivated 注册设置项激活事件回调
//      Register a setting-item activation callback
//   8. CrimsonModMenu_UpdateTabs          实时标记页签列表需要更新（仅在菜单打开且为当前模组时刷新）
//      Mark the tab list as needing an update (applied only while the menu is open for the current mod)
//   9. CrimsonModMenu_UpdateTabContent    实时更新任意页签的配置类别与内容（非当前页或未打开时不触发渲染）
//      Update any tab's sections and content at runtime (no render unless it is the current tab with the menu open)
//  10. CrimsonModMenu_SetSectionVisible   实时设置配置分组可见性
//      Set a section's visibility at runtime
//  11. CrimsonModMenu_OpenCustomPage      打开第三层模组完全自绘页面（完整接管键盘、手柄、鼠标生命周期）
//      Open a third-level fully custom page (takes over the keyboard, gamepad and mouse lifecycle)
//  12. CrimsonModMenu_CloseCustomPage     关闭第三层自定义页面返回设置页
//      Close the third-level custom page and return to the settings page
//  13. CrimsonModMenu_GetVisibleItems     查询当前屏幕上实际可见的配置项列表
//      Query the setting items actually visible on screen right now
//  14. CrimsonModMenu_IsMenuOpen          查询模组菜单当前是否处于打开状态
//      Query whether the mod menu is currently open
//  15. CrimsonModMenu_RegisterOverlayLayer 注册游戏画面自绘叠加层
//      Register a game screen custom-drawn overlay layer
//  16. CrimsonModMenu_UnregisterOverlayLayer 注销游戏画面叠加层
//      Unregister a game screen overlay layer
//  17. CrimsonModMenu_SetOverlayLayerOrder 调整叠加层的绘制层级
//      Set the z-order of an overlay layer
//  18. CrimsonModMenu_SetOverlayLayerEnabled 启用或禁用指定的叠加层
//      Enable or disable an overlay layer
//  19. CrimsonModMenu_DrawTextUtf8        在叠加层使用游戏原生字体绘制 UTF-8 文本（支持开关阴影与自定颜色字号）
//      Draw UTF-8 text on the overlay using the game's native font (supports shadow toggle and custom color/size)
//  20. CrimsonModMenu_DrawTextWide        在叠加层使用游戏原生字体绘制宽字符文本（支持开关阴影与自定颜色字号）
//      Draw wide-character text on the overlay using the game's native font (supports shadow toggle and custom color/size)
//  21. CrimsonModMenu_DrawTextUtf8Ex      通过扩展参数在叠加层绘制 UTF-8 文本（支持对齐方式与自定字体族）
//      Draw UTF-8 text on the overlay via extended params (supports alignment and custom font family)
//  22. CrimsonModMenu_DrawTextWideEx      通过扩展参数在叠加层绘制宽字符文本（支持对齐方式与自定字体族）
//      Draw wide-character text on the overlay via extended params (supports alignment and custom font family)
//  23. CrimsonModMenu_Shutdown            卸载前停止宿主
//      Stop the host before unloading

// 当前 ABI 版本号；注册时 reg->abi_version 必须等于该值
// Current ABI version; reg->abi_version must equal this value at registration
#define CRIMSON_MOD_SETTINGS_ABI_VERSION 1u

// 控件类型枚举
// Control type enum
typedef enum CrimsonControlType {
    CRIMSON_CONTROL_TOGGLE         = 0,  // 布尔开关（On/Off）
                                       // Boolean toggle (On/Off)
    CRIMSON_CONTROL_SLIDER         = 1,  // 滑动条（整数或浮点步进）
                                       // Slider (integer or float stepping)
    CRIMSON_CONTROL_DROPDOWN       = 2,  // 单选枚举切换
                                       // Single-choice dropdown
    CRIMSON_CONTROL_KEYBIND        = 3,  // 键盘按键绑定（仅接受键盘输入）
                                       // Keyboard keybind (keyboard input only)
    CRIMSON_CONTROL_BUTTON         = 4,  // 动作按钮
                                       // Action button
    CRIMSON_CONTROL_TEXT           = 5,  // 单行文本输入框
                                       // Single-line text input
    CRIMSON_CONTROL_COLOR          = 6,  // RGBA 颜色控件
                                       // RGBA color control
    CRIMSON_CONTROL_LONG_TEXT      = 7,  // 只读多行说明块
                                       // Read-only multi-line text block
    CRIMSON_CONTROL_ENUM_BUTTON    = 8,  // 枚举 + 动作按钮
                                       // Enum plus action button
    CRIMSON_CONTROL_NUMBER         = 9,  // 数字输入与步进控件
                                       // Number input with stepping
    CRIMSON_CONTROL_MULTILINE_TEXT = 10, // 多行文本输入框
                                       // Multi-line text input
    CRIMSON_CONTROL_DATE           = 11, // 日期控件（YYYY-MM-DD）
                                       // Date control (YYYY-MM-DD)
    CRIMSON_CONTROL_TIME           = 12, // 时间控件（HH:MM:SS）
                                       // Time control (HH:MM:SS)
    CRIMSON_CONTROL_GAMEPAD_BIND   = 13, // 手柄按键绑定（仅接受手柄输入，与键盘绑定互不兼容）
                                       // Gamepad button bind (gamepad input only, incompatible with keyboard binds)
    CRIMSON_CONTROL_CUSTOM_ROW     = 14, // 模组完全自绘配置行（宽度由宿主决定，高度可由模组实时调整）
                                       // Fully custom-drawn row (width host-decided, height adjustable by the mod at runtime)
    CRIMSON_CONTROL_EMPTY_ROW      = 15, // 空设置行 / 动作行（右侧无控件，类似空白动作按钮；可用于自定动作或排版间隔）
                                       // Empty setting row / action row (no right-side control, behaves like a blank action button)
    CRIMSON_CONTROL_REORDER_ITEM   = 16, // 排序项控件（原生支持上下移动调整次序与开关启用）
                                       // Reorder item control (native support for up/down ordering and toggle enable)
    CRIMSON_CONTROL_MULTI_SELECT   = 17, // 多选/复选组控件（INT 位掩码，点击展开原生复选子项）
                                       // Multi-select / checkbox group (INT bitmask, expands native checkbox sub-rows)
    CRIMSON_CONTROL_RANGE_SLIDER   = 18, // 范围双滑块控件（STRING "low,high"，使用游戏原生轨道与双游标）
                                       // Dual-thumb range slider (STRING "low,high", uses native gauge track and dual cursors)
    CRIMSON_CONTROL_PROGRESS_BAR   = 19, // 只读进度指示条（FLOAT 值落在 [min_value, max_value]，支持自定义填充文本与语义色调）
                                       // Read-only progress bar (FLOAT value in [min_value, max_value], supports custom overlay text and tone)
    CRIMSON_CONTROL_STATUS_BADGE   = 20, // 只读状态徽章（绿/黄/红/中性语义状态与自定义文本，适合诊断状态展示）
                                       // Read-only status badge (green/yellow/red/neutral semantic tone and custom text, ideal for diagnostics)
    CRIMSON_CONTROL_TABLE          = 21, // 结构化只读表格控件（表头 + 多行多列单元格）
                                       // Structured read-only table control (headers + multi-row multi-column cells)
    CRIMSON_CONTROL_FILE_PATH      = 22  // 文件浏览 / 文件夹选择 / 文件保存控件（游戏设置风格文件浏览器弹窗与覆盖确认）
                                       // File browse / folder select / file save control (game-settings-styled browser modal with overwrite prompt)
} CrimsonControlType;

// 状态徽章与进度条语义色调（对应游戏 cdcommon.css 语义色）
// Semantic tones for status badges and progress bars (matched to game cdcommon.css semantic colors)
typedef enum CrimsonStatusTone {
    CRIMSON_STATUS_NEUTRAL = 0, // 中性灰 (#acacac)
                                // Neutral gray (#acacac)
    CRIMSON_STATUS_OK      = 1, // 正常绿 (#31ba7e)
                                // Normal green (#31ba7e)
    CRIMSON_STATUS_WARNING = 2, // 警告/降级金黄 (#f9d598)
                                // Warning/degraded gold-yellow (#f9d598)
    CRIMSON_STATUS_ERROR   = 3  // 失败/错误红 (#d14d45)
                                // Failure/error red (#d14d45)
} CrimsonStatusTone;

// 文件浏览器模式（用于 CRIMSON_CONTROL_FILE_PATH）
// File browser dialog mode (for CRIMSON_CONTROL_FILE_PATH)
typedef enum CrimsonFileDialogMode {
    CRIMSON_FILE_OPEN          = 0, // 选择已有文件
                                    // Browse and open an existing file
    CRIMSON_FILE_SELECT_FOLDER = 1, // 选择文件夹
                                    // Select a folder
    CRIMSON_FILE_SAVE          = 2  // 保存文件（支持输入文件名及覆盖确认）
                                    // Save file (supports filename input and overwrite confirmation)
} CrimsonFileDialogMode;

// 设置值类型枚举
// Setting value type enum
typedef enum CrimsonSettingValueType {
    // 无值（未设置）
    // No value (unset)
    CRIMSON_VALUE_NONE   = 0,
    // 布尔值
    // Boolean value
    CRIMSON_VALUE_BOOL   = 1,
    // 32 位有符号整数
    // 32-bit signed integer
    CRIMSON_VALUE_INT    = 2,
    // 单精度浮点
    // Single-precision float
    CRIMSON_VALUE_FLOAT  = 3,
    // UTF-8 字符串
    // UTF-8 string
    CRIMSON_VALUE_STRING = 4,
    // RGBA 颜色
    // RGBA color
    CRIMSON_VALUE_COLOR  = 5
} CrimsonSettingValueType;

// RGBA 颜色（各分量取值 0-255）
// RGBA color (each channel 0-255)
typedef struct CrimsonColorRGBA {
    // 红色分量
    // Red channel
    uint8_t r;
    // 绿色分量
    // Green channel
    uint8_t g;
    // 蓝色分量
    // Blue channel
    uint8_t b;
    // 透明度分量
    // Alpha channel
    uint8_t a;
} CrimsonColorRGBA;

// 设置项数值（类型标签 + 联合体载荷）
// Setting item value (type tag + union payload)
typedef struct CrimsonSettingValue {
    // 值类型标签
    // Value type tag
    CrimsonSettingValueType type;
    union {
        uint8_t          bool_val;   // 0 或 1
                                     // 0 or 1
        // 32 位有符号整数
        // 32-bit signed integer
        int32_t          int_val;
        // 单精度浮点
        // Single-precision float
        float            float_val;
        const char*      str_val;    // UTF-8 字符串
                                     // UTF-8 string
        // RGBA 颜色值
        // RGBA color value
        CrimsonColorRGBA color_val;
    };
} CrimsonSettingValue;

// 按键录制类别；KEYBOARD 默认排除鼠标，GAMEPAD_BIND 仍仅接受手柄。
// Binding capture categories; KEYBOARD excludes mouse by default, and GAMEPAD_BIND remains gamepad-only.
typedef enum CrimsonBindingCategory {
    CRIMSON_BIND_LETTERS = 1u << 0,
    CRIMSON_BIND_DIGITS = 1u << 1,
    CRIMSON_BIND_FUNCTION = 1u << 2,
    CRIMSON_BIND_NAVIGATION = 1u << 3,
    CRIMSON_BIND_MODIFIERS = 1u << 4,
    CRIMSON_BIND_OTHER_KEYS = 1u << 5,
    CRIMSON_BIND_MOUSE = 1u << 6,
    CRIMSON_BIND_GAMEPAD = 1u << 7,
    CRIMSON_BIND_KEYBOARD = 0x3f,
    CRIMSON_BIND_ALL = 0xff
} CrimsonBindingCategory;

// 独立扩展接口保持原设置项 ABI 布局；列表由宿主复制，黑名单优先，空白名单表示不限制。
// A separate extension preserves the setting ABI layout; lists are copied, deny wins, and an empty allow list is unrestricted.
// 键鼠列表使用 Win32 VK；手柄列表使用单个 XInput 位或扳机 bit16/17，组合键的每个成员必须允许。
// Keyboard/mouse lists use Win32 VK; gamepad lists use individual XInput bits or trigger bits 16/17, and every chord member must pass.
// 键盘组合按主键筛选；Esc 取消、Delete/Back 清除仍为录制保留操作。
// Keyboard combinations filter their main key; Esc cancel and Delete/Back clear remain reserved capture operations.
typedef struct CrimsonBindingFilter {
    uint32_t struct_size;
    uint32_t categories;
    const uint32_t* allow_codes;
    uint32_t allow_count;
    const uint32_t* deny_codes;
    uint32_t deny_count;
} CrimsonBindingFilter;

// 控件约束
// Control constraints
typedef struct CrimsonSettingConstraints {
    // 数值范围（用于 SLIDER 与 NUMBER）
    // Numeric range (for SLIDER and NUMBER)
    // 最小值
    // Minimum value
    float       min_value;
    // 最大值
    // Maximum value
    float       max_value;
    // 步进值
    // Step value
    float       step;
    uint8_t     is_integer;         // 1 为整数，0 为浮点
                                    // 1 = integer, 0 = float
    const char* value_format;       // 可选格式，如 "%.2f" 或 "%d%%"
                                    // Optional format, e.g. "%.2f" or "%d%%"

    // 枚举选项（用于 DROPDOWN 与 ENUM_BUTTON）
    // Enum options (for DROPDOWN or ENUM_BUTTON)
    const char* const* options;     // 已按当前 lang_code 本地化的 UTF-8 选项数组
                                    // UTF-8 option array already localized for the current lang_code
    // 选项数量
    // Option count
    uint32_t           option_count;

    // 文本约束（用于 TEXT 与 MULTILINE_TEXT）
    // Text constraints (for TEXT or MULTILINE_TEXT)
    // 最大长度（字符数）
    // Max length in characters
    uint32_t    max_length;
    // 占位提示文本
    // Placeholder text
    const char* placeholder;

    // 按钮文案（用于 BUTTON 与 ENUM_BUTTON）
    // Button text (for BUTTON or ENUM_BUTTON)
    const char* button_text;

    // 自绘行初始高度（用于 CUSTOM_ROW，虚拟 1080p 像素，<=0 时默认 64）
    // Initial custom row height (for CUSTOM_ROW, virtual 1080p pixels, defaults to 64 when <= 0)
    float       custom_height;

    // 排序项约束（用于 REORDER_ITEM）
    // Reorder item constraints (for REORDER_ITEM)
    // 当前排序索引（0 起始）
    // Current order index (0-based)
    int32_t     order_index;
    // 列表总项数（用于显示例如 1/3 并限制上下边界）
    // Total items in list (used to display e.g. 1/3 and clamp bounds)
    int32_t     order_total;

    // 按钮确认弹窗属性（用于 BUTTON：当 confirm_message 非空时，点击先弹出原生风格确认框）
    // Button confirmation modal properties (for BUTTON: when confirm_message is non-empty, clicking opens a native confirm prompt first)
    const char* confirm_title;      // 可选确认框标题（为空时回退使用按钮项标题）
                                    // Optional confirm modal title (falls back to item title when empty)
    const char* confirm_message;    // 确认框提示正文（非空时启用确认弹窗）
                                    // Confirm modal prompt body (enables the confirm modal when non-empty)
    const char* confirm_yes_text;   // 自定义“是/确认”按钮文案（为空时使用本地化 Confirm）
                                    // Custom Yes/Confirm button label (uses localized Confirm when empty)
    const char* confirm_no_text;    // 自定义“否/取消”按钮文案（为空时使用本地化 Cancel）
                                    // Custom No/Cancel button label (uses localized Cancel when empty)

    // 状态徽章与进度条约束（用于 PROGRESS_BAR / STATUS_BADGE）
    // Status badge and progress bar constraints (for PROGRESS_BAR / STATUS_BADGE)
    int32_t     status_tone;        // CrimsonStatusTone（0=中性, 1=绿/正常, 2=黄/降级, 3=红/失败）
                                    // CrimsonStatusTone (0=neutral, 1=green/ok, 2=yellow/warning, 3=red/error)
    const char* overlay_text;       // 可选覆盖/填充文本（为空时进度条默认显示百分比，徽章显示 current_value.str_val）
                                    // Optional overlay/fill text (progress bar defaults to percentage; badge defaults to current_value.str_val)

    // 表格数据约束（用于 TABLE）
    // Table data constraints (for TABLE)
    const char* const* table_headers;      // 列标题数组（UTF-8）
                                           // Column header array (UTF-8)
    uint32_t           table_column_count; // 列数（上限 8）
                                           // Column count (capped at 8)
    const char* const* table_cells;        // 按行优先展开的单元格数组（大小 = table_row_count * table_column_count）
                                           // Row-major flat cell array (size = table_row_count * table_column_count)
    uint32_t           table_row_count;    // 行数（上限 64）
                                           // Row count (capped at 64)

    // 文件浏览/保存约束（用于 FILE_PATH）
    // File browser / save constraints (for FILE_PATH)
    uint8_t     file_dialog_mode;   // CrimsonFileDialogMode（0=打开文件, 1=选择文件夹, 2=保存文件）
                                    // CrimsonFileDialogMode (0=open file, 1=select folder, 2=save file)
    uint8_t     confirm_overwrite;  // 保存模式下覆盖已有文件时是否弹窗确认（0 表示默认在保存模式启用确认；显式 2 表示跳过确认）
                                    // Whether to prompt on overwrite in save mode (0 = prompt by default in save mode; 1 = prompt; 2 = skip prompt)
    uint8_t     file_reserved[2];   // 对齐保留字节
                                    // Alignment padding bytes
    const char* file_filter;        // 分号分隔的扩展名过滤，如 ".ini;.json"（为空则显示全部文件）
                                    // Semicolon-separated extension filter, e.g. ".ini;.json" (empty shows all files)
    const char* initial_directory;  // 可选初始浏览目录（UTF-8）
                                    // Optional initial browse directory (UTF-8)
} CrimsonSettingConstraints;

// 单个设置项定义（由模组按宿主传入的 lang_code 动态返回本地化文本）
// Single setting item definition (the mod returns localized text based on the host-provided lang_code)
typedef struct CrimsonModSettingItem {
    const char*               key;          // 唯一键，如 "RouteEnabled"
                                          // Unique key, e.g. "RouteEnabled"
    const char*               title;        // 已本地化的 UTF-8 标题
                                          // Localized UTF-8 title
    const char*               description;  // 已本地化的 UTF-8 说明或 LONG_TEXT 正文
                                          // Localized UTF-8 description, or LONG_TEXT body
    // 控件类型
    // Control type
    CrimsonControlType        control_type;
    // 默认值（恢复默认时使用）
    // Default value (used when resetting to defaults)
    CrimsonSettingValue       default_value;
    // 当前值
    // Current value
    CrimsonSettingValue       current_value;
    // 控件约束
    // Control constraints
    CrimsonSettingConstraints constraints;
    uint8_t                   read_only;    // 1 为只读，不参与恢复默认
                                          // 1 = read-only, excluded from reset-to-default
    uint8_t                   hidden;       // 1 为隐藏（不渲染且跳过焦点）
                                          // 1 = hidden (not rendered, skipped for focus)
    // 保留字节，用于结构体对齐
    // Reserved bytes for struct alignment
    uint8_t                   reserved[2];
} CrimsonModSettingItem;

// 设置分组
// Setting section (group)
typedef struct CrimsonModSection {
    // 分组唯一键
    // Section unique key
    const char*                  key;
    const char*                  title;      // 已本地化的 UTF-8 分组标题
                                            // Localized UTF-8 section title
    // 分组内的设置项数组
    // Setting item array in this section
    const CrimsonModSettingItem* items;
    // 设置项数量
    // Setting item count
    uint32_t                     item_count;
    // 是否允许折叠/展开该分组（0 = 固定展开，1 = 可折叠）
    // Whether this section can be collapsed/expanded (0 = always expanded, 1 = collapsible)
    uint8_t                      collapsible;
    // 初始是否默认折叠（仅 collapsible = 1 时生效）
    // Whether collapsed by default (effective only when collapsible = 1)
    uint8_t                      default_collapsed;
    // 对齐保留字节
    // Alignment padding bytes
    uint8_t                      sec_reserved[2];
} CrimsonModSection;

// 页签描述符（打开模组时按需请求）
// Tab descriptor (requested on demand when a mod is opened)
typedef struct CrimsonModTabDescriptor {
    // 页签唯一键
    // Tab unique key
    const char* key;
    const char* title;                      // 已本地化的 UTF-8 页签标题
                                            // Localized UTF-8 tab title
} CrimsonModTabDescriptor;

// 页签列表
// Tab list
typedef struct CrimsonModTabList {
    // 页签描述符数组
    // Tab descriptor array
    const CrimsonModTabDescriptor* tabs;
    // 页签数量
    // Tab count
    uint32_t                       tab_count;
} CrimsonModTabList;

// 单个页签的设置内容（切换页签或刷新时按需请求）
// Single tab's setting content (requested on demand when switching tabs or refreshing)
typedef struct CrimsonModTabContent {
    // 分组数组
    // Section array
    const CrimsonModSection* sections;
    // 分组数量
    // Section count
    uint32_t                 section_count;
} CrimsonModTabContent;

// 模组基础信息（打开主菜单或切换语言时请求）
// Mod basic info (requested when opening the main menu or switching language)
typedef struct CrimsonModInfo {
    const char* mod_name;                   // 已本地化的模组名称
                                            // Localized mod name
    const char* mod_description;            // 已本地化的模组简介
                                            // Localized mod description
} CrimsonModInfo;

// 可选的模组主页信息
// Optional mod homepage info
typedef struct CrimsonModHomepage {
    const char* title;                      // 主页标题
                                            // Homepage title
    const char* summary;                    // 主页正文说明
                                            // Homepage body text
    const char* author;                     // 可选覆盖作者
                                            // Optional author override
    const char* version;                    // 可选覆盖版本
                                            // Optional version override
} CrimsonModHomepage;

// 完整配置保存快照条目（用户请求保存时一次性下发全量配置项）
// Full config snapshot entry (all setting items are sent at once when the user requests a save)
typedef struct CrimsonModConfigEntry {
    // 所属页签键
    // Owning tab key
    const char*         tab_key;
    // 所属设置项键
    // Owning item key
    const char*         item_key;
    // 保存的值
    // Saved value
    CrimsonSettingValue value;
} CrimsonModConfigEntry;

// 自绘行与第三层自定义页面共享的绘制上下文（1920x1080 虚拟坐标系）
// Shared render context for custom rows and third-level custom pages (1920x1080 virtual coordinate system)
typedef struct CrimsonCustomRenderContext {
    void*       d2d1_render_target;         // ID2D1RenderTarget*
                                            // ID2D1RenderTarget*
    void*       dwrite_factory;             // IDWriteFactory*
                                            // IDWriteFactory*
    // 裁剪/绘制区域左边界
    // Left edge of the draw region
    float       left;
    // 上边界
    // Top edge
    float       top;
    // 右边界
    // Right edge
    float       right;
    // 下边界
    // Bottom edge
    float       bottom;
    // 鼠标 X 坐标
    // Mouse X position
    float       mouse_x;
    // 鼠标 Y 坐标
    // Mouse Y position
    float       mouse_y;
    // 当前是否获得焦点
    // Whether currently focused
    int         focused;
    // 当前是否被悬停
    // Whether currently hovered
    int         hovered;
    int         input_device;               // 0 = KeyboardMouse, 1 = Gamepad
                                            // 0 = KeyboardMouse, 1 = Gamepad
    // 当前语言代码（如 "zh-CN"）
    // Current language code (e.g. "zh-CN")
    const char* lang_code;
} CrimsonCustomRenderContext;

// 自定义页面收到的原始输入事件类型
// Raw input event kinds delivered to custom pages
typedef enum CrimsonCustomInputKind {
    // 导航动作（由手柄摇杆/方向键合成）
    // Navigation action (synthesized from gamepad stick/dpad)
    CRIMSON_INPUT_ACTION         = 0,
    // 键盘按键按下
    // Keyboard key down
    CRIMSON_INPUT_KEY_DOWN       = 1,
    // 键盘按键抬起
    // Keyboard key up
    CRIMSON_INPUT_KEY_UP         = 2,
    // Unicode 字符输入
    // Unicode character input
    CRIMSON_INPUT_CHAR           = 3,
    // 鼠标移动
    // Mouse move
    CRIMSON_INPUT_MOUSE_MOVE     = 4,
    // 鼠标按键按下
    // Mouse button down
    CRIMSON_INPUT_MOUSE_DOWN     = 5,
    // 鼠标按键抬起
    // Mouse button up
    CRIMSON_INPUT_MOUSE_UP       = 6,
    // 鼠标滚轮滚动
    // Mouse wheel scroll
    CRIMSON_INPUT_MOUSE_WHEEL    = 7,
    // 手柄数字按钮按下
    // Gamepad digital button press
    CRIMSON_INPUT_GAMEPAD_BUTTON = 8,
    // 手柄摇杆轴变化
    // Gamepad axis movement
    CRIMSON_INPUT_GAMEPAD_AXIS   = 9
} CrimsonCustomInputKind;

// 归一化导航动作（键盘与手柄统一映射到该枚举）
// Normalized navigation actions (keyboard and gamepad both map onto this enum)
typedef enum CrimsonCustomNavAction {
    // 无动作
    // No action
    CRIMSON_NAV_NONE     = 0,
    // 上
    // Up
    CRIMSON_NAV_UP       = 1,
    // 下
    // Down
    CRIMSON_NAV_DOWN     = 2,
    // 左
    // Left
    CRIMSON_NAV_LEFT     = 3,
    // 右
    // Right
    CRIMSON_NAV_RIGHT    = 4,
    // 激活/确认
    // Activate or confirm
    CRIMSON_NAV_ACTIVATE = 5,
    // 返回
    // Back
    CRIMSON_NAV_BACK     = 6,
    // 恢复默认
    // Reset to defaults
    CRIMSON_NAV_RESET    = 7,
    // 保存
    // Save
    CRIMSON_NAV_SAVE     = 8,
    // 上一个页签
    // Previous tab
    CRIMSON_NAV_PREV_TAB = 9,
    // 下一个页签
    // Next tab
    CRIMSON_NAV_NEXT_TAB = 10
} CrimsonCustomNavAction;

// 自定义页面输入事件
// Custom page input event
typedef struct CrimsonCustomInputEvent {
    // 事件类型
    // Event kind
    CrimsonCustomInputKind kind;
    // 归一化导航动作（kind == CRIMSON_INPUT_ACTION 时有效）
    // Normalized nav action (valid when kind == CRIMSON_INPUT_ACTION)
    CrimsonCustomNavAction action;
    uint32_t               key_code;        // 键盘 VK 或手柄 XINPUT_GAMEPAD_* 掩码
                                           // Keyboard VK or gamepad XINPUT_GAMEPAD_* mask
    uint32_t               char_code;       // Unicode 字符码点（CRIMSON_INPUT_CHAR）
                                           // Unicode code point (CRIMSON_INPUT_CHAR)
    int                    mouse_button;    // 0=无, 1=左键, 2=右键, 3=中键
                                           // 0=none, 1=left, 2=right, 3=middle
    // 鼠标 X 坐标
    // Mouse X position
    float                  mouse_x;
    // 鼠标 Y 坐标
    // Mouse Y position
    float                  mouse_y;
    // 滚轮滚动量
    // Wheel delta
    float                  wheel_delta;
    float                  axis_lx;         // 手柄左摇杆 X [-1, 1]
                                           // Gamepad left stick X [-1, 1]
    float                  axis_ly;         // 手柄左摇杆 Y [-1, 1]
                                           // Gamepad left stick Y [-1, 1]
} CrimsonCustomInputEvent;

// 第三层完全自绘页面回调集合
// Callback set for a third-level fully custom-drawn page
typedef struct CrimsonModCustomPageCallbacks {
    // 页面进入时调用
    // Called when the page is entered
    void (*on_enter)(const char* page_id, void* user_data);
    // 每帧渲染时调用
    // Called every frame to render
    void (*on_render)(const char* page_id, const CrimsonCustomRenderContext* ctx, void* user_data);
    // 输入事件分发，返回非 0 表示事件已被消费
    // Input dispatch; return non-zero if the event was consumed
    int  (*on_input)(const char* page_id, const CrimsonCustomInputEvent* ev, void* user_data);
    // 页面退出时调用
    // Called when the page is exited
    void (*on_exit)(const char* page_id, void* user_data);
} CrimsonModCustomPageCallbacks;

// 当前屏幕上可见配置项信息（由 CrimsonModMenu_GetVisibleItems 返回）
// Info about a setting item currently visible on screen (returned by CrimsonModMenu_GetVisibleItems)
typedef struct CrimsonVisibleItemInfo {
    // 所属页签键
    // Owning tab key
    const char* tab_key;
    // 设置项键
    // Item key
    const char* item_key;
    // 屏幕顶部坐标（虚拟 1080p）
    // Top edge on screen (virtual 1080p)
    float       top;
    // 屏幕底部坐标（虚拟 1080p）
    // Bottom edge on screen (virtual 1080p)
    float       bottom;
    // 是否为当前焦点项
    // Whether it is the focused item
    uint8_t     is_focused;
    // 是否被鼠标悬停
    // Whether it is hovered by the mouse
    uint8_t     is_hovered;
    // 保留字节，用于结构体对齐
    // Reserved bytes for struct alignment
    uint8_t     reserved[2];
} CrimsonVisibleItemInfo;

// 游戏叠加层绘制上下文（每帧直接绘制到游戏画面，不接管键鼠手柄输入）
// Game overlay render context (drawn onto the game frame every frame; no keyboard/mouse/gamepad capture)
typedef struct CrimsonOverlayRenderContext {
    void*          d2d1_render_target;             // ID2D1RenderTarget*
                                                   // ID2D1RenderTarget*
    void*          dwrite_factory;                 // IDWriteFactory*
                                                   // IDWriteFactory*
    float          width;                          // 屏幕宽度（像素）
                                                   // Screen width in pixels
    float          height;                         // 屏幕高度（像素）
                                                   // Screen height in pixels
    int            menu_open;                      // 1 表示 Mod Menu 当前处于打开状态（Mod Menu 始终绘制在最顶层）
                                                   // 1 = the Mod Menu is currently open (the Mod Menu always draws on the topmost layer)
    int            hdr_mode;                       // 色彩模式：0=SDR, 1=scRGB (FP16), 2=HDR10 PQ (10-bit)
                                                   // Color mode: 0=SDR, 1=scRGB (FP16), 2=HDR10 PQ (10-bit)
    float          paper_white_nits;               // HDR 参考白电平亮度（nits，如 200.0f - 500.0f）
                                                   // HDR reference paper white luminance (nits, e.g. 200.0f - 500.0f)
    void*          font_collection;                // IDWriteFontCollection* 游戏原生字体集（若已加载）
                                                   // IDWriteFontCollection* game native font collection (if loaded)
    const wchar_t* font_family_name;               // 当前激活语言推荐的游戏字体族名称
                                                   // Recommended game font family name for the current active language
} CrimsonOverlayRenderContext;

// 文本绘制可选扩展参数（全零初始化时使用默认配置）
// Optional extended text drawing parameters (zero-initialization uses default styling)
typedef struct CrimsonDrawTextParams {
    // 字号（<=0 时默认 18.0f，对齐 tabbar/keyguide 原生字号）
    // Font size (<=0 defaults to 18.0f, aligned with tabbar/keyguide native size)
    float                   font_size;
    // 文字颜色（NULL 时默认纯白 #ffffff）
    // Text color (NULL defaults to pure white #ffffff)
    const CrimsonColorRGBA* color;
    // 是否开启投影（1=开启 2px #181818 原生阴影，0=关闭阴影）
    // Whether to enable shadow (1=enable 2px #181818 native shadow, 0=disable shadow)
    int                     shadowed;
    // 水平对齐：0=左对齐 (Leading), 1=居中 (Center), 2=右对齐 (Trailing)
    // Horizontal alignment: 0=Leading/Left, 1=Center, 2=Trailing/Right
    int                     text_alignment;
    // 垂直对齐：0=顶对齐 (Near), 1=居中 (Center), 2=底对齐 (Far)
    // Vertical alignment: 0=Near/Top, 1=Center, 2=Far/Bottom
    int                     paragraph_alignment;
    // 可选自定义字体族名称（NULL 时自动绑定游戏原生提取字体）
    // Optional custom font family name (NULL auto-binds extracted game font)
    const wchar_t*          custom_font_family;
} CrimsonDrawTextParams;

// 叠加层每帧绘制回调签名
// Per-frame overlay layer render callback signature
typedef void (*CrimsonModOverlayRenderFn)(const char* layer_id, const CrimsonOverlayRenderContext* ctx, void* user_data);

// 模组 -> 宿主 按需查询与事件回调（宿主会在回调返回前深拷贝所有字符串与结构体）
// Mod -> host on-demand query and event callbacks (the host deep-copies all strings and structs before a callback returns)
// 查询模组基础信息，返回非 0 表示成功
// Query mod basic info; return non-zero on success
typedef int  (*CrimsonModGetInfoFn)(const char* lang_code, CrimsonModInfo* out_info, void* user_data);
// 查询页签列表，返回非 0 表示成功
// Query the tab list; return non-zero on success
typedef int  (*CrimsonModGetTabsFn)(const char* lang_code, CrimsonModTabList* out_tabs, void* user_data);
// 查询指定页签的内容，返回非 0 表示成功
// Query the given tab's content; return non-zero on success
typedef int  (*CrimsonModGetTabContentFn)(const char* tab_key, const char* lang_code, CrimsonModTabContent* out_content, void* user_data);
// 查询模组主页信息，返回非 0 表示成功
// Query the mod homepage info; return non-zero on success
typedef int  (*CrimsonModGetHomepageFn)(const char* lang_code, CrimsonModHomepage* out_homepage, void* user_data);

// 单项配置被修改时通知模组
// Notify the mod when a single setting changes
typedef void (*CrimsonModOnSettingChangedFn)(const char* tab_key, const char* item_key, const CrimsonSettingValue* new_value, void* user_data);
// 设置项被激活（如按下确认键）时通知模组
// Notify the mod when a setting item is activated (e.g. confirm key pressed)
typedef void (*CrimsonModOnItemActivatedFn)(const char* tab_key, const char* item_key, void* user_data);
// 按钮被点击时通知模组
// Notify the mod when a button is clicked
typedef void (*CrimsonModOnButtonClickedFn)(const char* tab_key, const char* item_key, void* user_data);
// 恢复默认设置时通知模组
// Notify the mod when defaults are restored
typedef void (*CrimsonModResetDefaultsFn)(const char* tab_key, void* user_data);
// 兼容旧版的保存通知（用户请求保存时调用）
// Legacy save notification kept for compatibility (called when the user requests a save)
typedef void (*CrimsonModSaveSettingsFn)(void* user_data);
// 完整配置保存回调（用户请求保存时下发全量配置条目）
// Full config save callback (all config entries are sent when the user requests a save)
typedef void (*CrimsonModSaveConfigFn)(const CrimsonModConfigEntry* entries, uint32_t entry_count, void* user_data);

// 自绘配置行生命周期回调
// Custom-drawn row lifecycle callbacks
// 自绘行获得焦点进入时调用
// Called when the custom row gains focus and is entered
typedef void (*CrimsonModCustomRowEnterFn)(const char* tab_key, const char* item_key, void* user_data);
// 自绘行失去焦点退出时调用
// Called when the custom row loses focus and is exited
typedef void (*CrimsonModCustomRowExitFn)(const char* tab_key, const char* item_key, void* user_data);
// 自绘行每帧渲染
// Per-frame render of the custom row
typedef void (*CrimsonModCustomRowRenderFn)(const char* tab_key, const char* item_key, const CrimsonCustomRenderContext* ctx, void* user_data);
// 自绘行输入分发，返回非 0 表示事件已被消费
// Custom row input dispatch; return non-zero if the event was consumed
typedef int  (*CrimsonModCustomRowInputFn)(const char* tab_key, const char* item_key, const CrimsonCustomInputEvent* ev, void* user_data);

// 独立注册按钮与激活事件的回调函数签名
// Callback signatures for independently registered button and activation events
// 按钮触发回调（由 CrimsonModMenu_RegisterButton 注册）
// Button click callback (registered via CrimsonModMenu_RegisterButton)
typedef void (*CrimsonModButtonCallbackFn)(const char* mod_id, const char* item_key, void* user_data);
// 设置项激活回调（由 CrimsonModMenu_RegisterItemActivated 注册）
// Item activation callback (registered via CrimsonModMenu_RegisterItemActivated)
typedef void (*CrimsonModItemActivatedFn)(const char* mod_id, const char* tab_key, const char* item_key, void* user_data);

// 模组注册描述（调用 CrimsonModMenu_Register 传入，不预先加载所有设置项）
// Mod registration descriptor (passed to CrimsonModMenu_Register; setting items are not all preloaded)
typedef struct CrimsonModRegistration {
    uint32_t    abi_version;                // 必须等于 CRIMSON_MOD_SETTINGS_ABI_VERSION (1)
                                            // Must equal CRIMSON_MOD_SETTINGS_ABI_VERSION (1)
    const char* mod_id;                     // 唯一模组 ID
                                            // Unique mod ID
    const char* fallback_name;              // 兜底名称（当 get_mod_info 未提供时使用）
                                            // Fallback name (used when get_mod_info is not provided)
    const char* mod_version;                // 版本号
                                            // Version string
    const char* mod_author;                 // 作者
                                            // Author
    uint8_t     has_homepage;               // 1 表示提供可选模组主页
                                            // 1 = an optional mod homepage is provided
    // 保留字节，用于结构体对齐
    // Reserved bytes for struct alignment
    uint8_t     reserved[3];
    void*       user_data;                  // 透传给所有回调的用户指针
                                            // User pointer passed through to all callbacks

    // 查询模组基础信息的回调
    // Callback to query mod basic info
    CrimsonModGetInfoFn          get_mod_info;
    // 查询页签列表的回调
    // Callback to query the tab list
    CrimsonModGetTabsFn          get_tabs;
    // 查询页签内容的回调
    // Callback to query tab content
    CrimsonModGetTabContentFn    get_tab_content;
    CrimsonModGetHomepageFn      get_homepage;       // has_homepage == 1 时有效
                                                      // Valid only when has_homepage == 1
    CrimsonModOnSettingChangedFn on_setting_changed; // 可选：单项配置 x 被修改时通知
                                                      // Optional: notified when a single setting changes
    CrimsonModOnItemActivatedFn  on_item_activated;  // 配置项激活事件
                                                      // Item activation event
    CrimsonModOnButtonClickedFn  on_button_clicked;  // 按钮触发回调
                                                      // Button click callback
    // 恢复默认的回调
    // Reset-to-defaults callback
    CrimsonModResetDefaultsFn    reset_defaults;
    CrimsonModSaveSettingsFn     save_settings;      // 兼容旧版保存通知
                                                      // Legacy save notification kept for compatibility
    CrimsonModSaveConfigFn       on_save_config;     // 完整配置列表保存回调（用户请求保存时下发全量配置）
                                                      // Full config save callback (all entries sent when the user requests a save)
    // 自绘行进入回调
    // Custom row enter callback
    CrimsonModCustomRowEnterFn   on_custom_row_enter;
    // 自绘行退出回调
    // Custom row exit callback
    CrimsonModCustomRowExitFn    on_custom_row_exit;
    // 自绘行渲染回调
    // Custom row render callback
    CrimsonModCustomRowRenderFn  on_custom_row_render;
    // 自绘行输入回调
    // Custom row input callback
    CrimsonModCustomRowInputFn   on_custom_row_input;
} CrimsonModRegistration;

// 宿主导出接口
// Host export interface
// 编译宿主（CrimsonModMenu.asi）时定义 CRIMSON_MOD_MENU_HOST_EXPORTS，这些函数将以 dllexport 导出
// Define CRIMSON_MOD_MENU_HOST_EXPORTS when building the host (CrimsonModMenu.asi) so these functions are exported via dllexport
#ifdef CRIMSON_MOD_MENU_HOST_EXPORTS
#define CRIMSON_HOST_API __declspec(dllexport)
#else
#define CRIMSON_HOST_API
#endif

// 宿主导出函数声明；模组端通过 GetProcAddress 解析这些符号（各函数用途见文件顶部列表）
// Host export function declarations; the mod side resolves these symbols via GetProcAddress (see the file-top list for each function's purpose)
CRIMSON_HOST_API int  CrimsonModMenu_Register(const CrimsonModRegistration* reg);
CRIMSON_HOST_API int  CrimsonModMenu_Unregister(const char* mod_id);
CRIMSON_HOST_API int  CrimsonModMenu_RefreshTab(const char* mod_id, const char* tab_key);
CRIMSON_HOST_API void CrimsonModMenu_RefreshModList(void);
// 注册后可在页签加载前配置；tab_key 为空匹配所有页签，精确页签优先；filter 为空移除对应策略。
// Configure after registration before tabs load; empty tab_key matches all tabs, exact tabs win, and null filter removes that policy.
CRIMSON_HOST_API int CrimsonModMenu_SetBindingFilter(const char* mod_id, const char* tab_key, const char* item_key, const CrimsonBindingFilter* filter);
typedef int (*CrimsonModMenuSetBindingFilterFn)(const char*, const char*, const char*, const CrimsonBindingFilter*);

CRIMSON_HOST_API int  CrimsonModMenu_UpdateItem(const char* mod_id, const char* tab_key, const char* item_key, const CrimsonModSettingItem* new_item);
// 文本编辑器句柄与外观。使用默认初始化函数后可覆盖颜色、字号、字体族及内边距；空字体族跟随游戏当前语言。
// Text editor handles and appearance. Initialize defaults then override colors, font size/family and padding; an empty family follows the current game language.
typedef uint64_t CrimsonTextEditorHandle;
typedef struct CrimsonTextEditorStyle {
    const wchar_t* font_family;
    float font_size;
    float padding;
    float border_width;
    CrimsonColorRGBA text_color;
    CrimsonColorRGBA background_color;
    CrimsonColorRGBA border_color;
    CrimsonColorRGBA selection_color;
    CrimsonColorRGBA caret_color;
} CrimsonTextEditorStyle;

enum CrimsonTextEditorResult {
    CRIMSON_EDITOR_CHANGED = 1,
    CRIMSON_EDITOR_COMMITTED = 2,
    CRIMSON_EDITOR_CANCELLED = 4,
    CRIMSON_EDITOR_FOCUSED = 8
};

// 创建与销毁持久编辑状态；这些接口及 Draw/Get/Set 在宿主渲染回调线程调用。
// Create/destroy persistent editor state; call these APIs and Draw/Get/Set on the host render callback thread.
CRIMSON_HOST_API CrimsonTextEditorHandle CrimsonModMenu_CreateTextEditor(const char* initial_utf8, uint32_t max_bytes, int multiline);
CRIMSON_HOST_API void CrimsonModMenu_DestroyTextEditor(CrimsonTextEditorHandle editor);
CRIMSON_HOST_API void CrimsonModMenu_DefaultTextEditorStyle(CrimsonTextEditorStyle* style);
// 在第三层页面或自绘行回调中绘制并自动处理输入、滚动和 IME；坐标与回调相同，返回本次状态标记。
// Draw inside a custom page or custom row callback with automatic input, scrolling and IME; coordinates match the callback, and the return value contains status flags.
CRIMSON_HOST_API uint32_t CrimsonModMenu_DrawTextEditor(CrimsonTextEditorHandle editor, void* d2d1_render_target, float x, float y, float width, float height, const CrimsonTextEditorStyle* style);
// 返回含终止符的所需字节数；缓冲区不足时不截断 UTF-8。SetText 会重置选区与撤销历史。
// Return required bytes including the terminator; insufficient buffers never truncate UTF-8. SetText resets selection and undo history.
CRIMSON_HOST_API uint32_t CrimsonModMenu_GetTextEditorText(CrimsonTextEditorHandle editor, char* buffer, uint32_t capacity);
CRIMSON_HOST_API int CrimsonModMenu_SetTextEditorText(CrimsonTextEditorHandle editor, const char* text_utf8);
CRIMSON_HOST_API int CrimsonModMenu_FocusTextEditor(CrimsonTextEditorHandle editor);

CRIMSON_HOST_API int  CrimsonModMenu_RegisterButton(const char* mod_id, const char* item_key, CrimsonModButtonCallbackFn fn, void* user_data);
CRIMSON_HOST_API int  CrimsonModMenu_RegisterItemActivated(const char* mod_id, const char* item_key, CrimsonModItemActivatedFn fn, void* user_data);
CRIMSON_HOST_API int  CrimsonModMenu_UpdateTabs(const char* mod_id);
CRIMSON_HOST_API int  CrimsonModMenu_UpdateTabContent(const char* mod_id, const char* tab_key, const CrimsonModTabContent* new_content);
CRIMSON_HOST_API int  CrimsonModMenu_SetSectionVisible(const char* mod_id, const char* tab_key, const char* section_key, int visible);
CRIMSON_HOST_API int  CrimsonModMenu_OpenCustomPage(const char* mod_id, const char* page_id, const CrimsonModCustomPageCallbacks* callbacks, void* user_data);
CRIMSON_HOST_API int  CrimsonModMenu_CloseCustomPage(const char* mod_id);
CRIMSON_HOST_API int  CrimsonModMenu_GetVisibleItems(const char* mod_id, CrimsonVisibleItemInfo* out_items, uint32_t max_count, uint32_t* out_total_count);
CRIMSON_HOST_API int  CrimsonModMenu_IsMenuOpen(void);
CRIMSON_HOST_API int  CrimsonModMenu_RegisterOverlayLayer(const char* mod_id, const char* layer_id, const char* display_name, int32_t z_order, CrimsonModOverlayRenderFn render_fn, void* user_data);
CRIMSON_HOST_API int  CrimsonModMenu_UnregisterOverlayLayer(const char* mod_id, const char* layer_id);
CRIMSON_HOST_API int  CrimsonModMenu_SetOverlayLayerOrder(const char* mod_id, const char* layer_id, int32_t z_order);
CRIMSON_HOST_API int  CrimsonModMenu_SetOverlayLayerEnabled(const char* mod_id, const char* layer_id, int enabled);
CRIMSON_HOST_API int  CrimsonModMenu_DrawTextUtf8(void* d2d1_render_target, const char* text_utf8, float x, float y, float width, float height, float font_size, const CrimsonColorRGBA* color, int shadowed);
CRIMSON_HOST_API int  CrimsonModMenu_DrawTextWide(void* d2d1_render_target, const wchar_t* text_wide, float x, float y, float width, float height, float font_size, const CrimsonColorRGBA* color, int shadowed);
CRIMSON_HOST_API int  CrimsonModMenu_DrawTextUtf8Ex(void* d2d1_render_target, const char* text_utf8, float x, float y, float width, float height, const CrimsonDrawTextParams* params);
CRIMSON_HOST_API int  CrimsonModMenu_DrawTextWideEx(void* d2d1_render_target, const wchar_t* text_wide, float x, float y, float width, float height, const CrimsonDrawTextParams* params);
CRIMSON_HOST_API void CrimsonModMenu_Shutdown(void);

// 与上面各宿主导出函数一一对应的函数指针类型，供客户端封装层使用
// Function pointer types mirroring each host export above, for use by the client wrapper layer
typedef int  (*CrimsonModMenuRegisterFn)(const CrimsonModRegistration* reg);
typedef int  (*CrimsonModMenuUnregisterFn)(const char* mod_id);
typedef int  (*CrimsonModMenuRefreshTabFn)(const char* mod_id, const char* tab_key);
typedef void (*CrimsonModMenuRefreshModListFn)(void);
typedef int  (*CrimsonModMenuUpdateItemFn)(const char* mod_id, const char* tab_key, const char* item_key, const CrimsonModSettingItem* new_item);
typedef int  (*CrimsonModMenuRegisterButtonFn)(const char* mod_id, const char* item_key, CrimsonModButtonCallbackFn fn, void* user_data);
typedef int  (*CrimsonModMenuRegisterItemActivatedFn)(const char* mod_id, const char* item_key, CrimsonModItemActivatedFn fn, void* user_data);
typedef int  (*CrimsonModMenuUpdateTabsFn)(const char* mod_id);
typedef int  (*CrimsonModMenuUpdateTabContentFn)(const char* mod_id, const char* tab_key, const CrimsonModTabContent* new_content);
typedef int  (*CrimsonModMenuSetSectionVisibleFn)(const char* mod_id, const char* tab_key, const char* section_key, int visible);
typedef int  (*CrimsonModMenuOpenCustomPageFn)(const char* mod_id, const char* page_id, const CrimsonModCustomPageCallbacks* callbacks, void* user_data);
typedef int  (*CrimsonModMenuCloseCustomPageFn)(const char* mod_id);
typedef int  (*CrimsonModMenuGetVisibleItemsFn)(const char* mod_id, CrimsonVisibleItemInfo* out_items, uint32_t max_count, uint32_t* out_total_count);
typedef int  (*CrimsonModMenuIsMenuOpenFn)(void);
typedef int  (*CrimsonModMenuRegisterOverlayLayerFn)(const char* mod_id, const char* layer_id, const char* display_name, int32_t z_order, CrimsonModOverlayRenderFn render_fn, void* user_data);
typedef int  (*CrimsonModMenuUnregisterOverlayLayerFn)(const char* mod_id, const char* layer_id);
typedef int  (*CrimsonModMenuSetOverlayLayerOrderFn)(const char* mod_id, const char* layer_id, int32_t z_order);
typedef int  (*CrimsonModMenuSetOverlayLayerEnabledFn)(const char* mod_id, const char* layer_id, int enabled);
typedef int  (*CrimsonModMenuDrawTextUtf8Fn)(void* d2d1_render_target, const char* text_utf8, float x, float y, float width, float height, float font_size, const CrimsonColorRGBA* color, int shadowed);
typedef int  (*CrimsonModMenuDrawTextWideFn)(void* d2d1_render_target, const wchar_t* text_wide, float x, float y, float width, float height, float font_size, const CrimsonColorRGBA* color, int shadowed);
typedef int  (*CrimsonModMenuDrawTextUtf8ExFn)(void* d2d1_render_target, const char* text_utf8, float x, float y, float width, float height, const CrimsonDrawTextParams* params);
typedef int  (*CrimsonModMenuDrawTextWideExFn)(void* d2d1_render_target, const wchar_t* text_wide, float x, float y, float width, float height, const CrimsonDrawTextParams* params);

#ifdef __cplusplus
}
#endif
