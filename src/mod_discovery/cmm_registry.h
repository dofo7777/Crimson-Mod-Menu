// 模组注册中心的内部数据结构与线程安全注册表（ModRegistry 单例）声明
// Internal data structures and the thread-safe mod registry (ModRegistry singleton) declarations
#pragma once

#include "crimson_mod_menu_api.h"
#include "crimson_mod_menu_table_api.h"
#include "crimson_mod_menu_ui_api.h"
#include "crimson_mod_menu_enable_api.h"
#include "cmm_hotkeys.h"
#include "../overlay/cmm_binding_filter.h"

#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace cmm {

// 弹窗拥有提交文本；队列只共享不可变请求，结果在渲染线程分发。
// Dialogs own submitted text; queues share immutable requests and dispatch results on the render thread.
struct DialogRequest {
    CrimsonDialogHandle handle = 0;
    std::string mod_id, title, message, yes_text, no_text;
    std::uint32_t yes_hold_ms = 0, no_hold_ms = 0;
    CrimsonDialogResultFn on_result = nullptr;
    void* user_data = nullptr;
    // 宿主重启通知仅提供关闭操作，不调用模组结果回调。
    // Host restart notices offer only dismissal and never invoke mod result callbacks.
    bool restart_notice = false;
};

struct TabAction {
    std::string key, label;
    std::uint32_t keyboard_vk = 0, gamepad_button = 0;
    bool enabled = false;
};

// 拥有字符串所有权的设置值（C ABI 值结构的宿主侧持久化副本）
// Owned setting value: host-side persistent copy of the C ABI value struct (owns its strings)
struct OwnedSettingValue {
    // 值类型标签
    // Value type tag
    CrimsonSettingValueType type = CRIMSON_VALUE_NONE;
    // 布尔值
    // Boolean value
    bool                    bool_val = false;
    // 32 位整数值
    // 32-bit integer value
    std::int32_t            int_val = 0;
    // 浮点值
    // Float value
    float                   float_val = 0.0f;
    // 字符串值（宿主持有所有权）
    // String value (owned on the host side)
    std::string             str_val;
    // RGBA 颜色值，默认不透明白
    // RGBA color, opaque white by default
    CrimsonColorRGBA        color_val{255, 255, 255, 255};

    // 从 C ABI 值深拷贝构造
    // Deep-copy construct from a C ABI value
    static OwnedSettingValue FromC(const CrimsonSettingValue& v);
    // 转换回 C ABI 值（str_val 指向内部字符串）
    // Convert back to a C ABI value (str_val points at the internal string)
    CrimsonSettingValue ToC() const;
};

// 编辑序号用于区分保存快照与保存回调期间发生的新修改。
// Edit revisions distinguish a save snapshot from new edits made during its callback.
struct RestartSettingChange {
    OwnedSettingValue baseline;
    std::uint64_t revision = 0;
};

// 不可变图标像素由宿主持有；左右两块分别为预乘 BGRA8 原图和阴影。
// The host owns immutable icon pixels; the two horizontal tiles contain premultiplied BGRA8 color and shadow.
struct ItemIcon {
    std::uint32_t width = 0, height = 0;
    std::vector<std::uint8_t> bgra_with_shadow;
};

// 已注册的单个设置项（宿主侧持久化副本，含约束与可见性状态）
// A registered setting item (host-side persistent copy, including constraints and visibility state)
struct RegisteredItem {
    std::uint32_t presentation = 0;
    std::shared_ptr<const ItemIcon> icon;
    // 唯一键
    // Unique key
    std::string              key;
    // 标题
    // Title
    std::string              title;
    // 说明
    // Description
    std::string              description;
    // 控件类型，默认开关
    // Control type, toggle by default
    CrimsonControlType       control_type = CRIMSON_CONTROL_TOGGLE;
    // 默认值
    // Default value
    OwnedSettingValue        default_value;
    // 当前值
    // Current value
    OwnedSettingValue        current_value;

    // 控件约束
    // Control constraints
    // 最小值
    // Minimum value
    float                    min_value = 0.0f;
    // 最大值
    // Maximum value
    float                    max_value = 1.0f;
    // 步进
    // Step
    float                    step = 1.0f;
    // 是否整数模式
    // Whether integer mode is on
    bool                     is_integer = false;
    // 显示格式串，如 "%.2f"
    // Display format string, e.g. "%.2f"
    std::string              value_format;
    // 枚举选项
    // Enum options
    std::vector<std::string> options;
    // 文本最大长度，默认 64
    // Max text length, default 64
    std::uint32_t            max_length = 64;
    // 占位提示
    // Placeholder text
    std::string              placeholder;
    // 按钮文案
    // Button text
    std::string              button_text;
    // 自绘行高度，默认 64
    // Custom row height, default 64
    float                    custom_height = 64.0f;
    // 排序项次序与总数
    // Reorder item order index and total count
    std::int32_t             order_index = 0;
    std::int32_t             order_total = 0;
    // 按钮确认弹窗属性（当 confirm_message 非空时生效）
    // Button confirmation modal properties (active when confirm_message is non-empty)
    std::string              confirm_title;
    std::string              confirm_message;
    std::string              confirm_yes_text;
    std::string              confirm_no_text;
    // 状态徽章 / 进度条色调与自定义填充文本
    // Status badge / progress bar tone and custom fill text
    std::int32_t             status_tone = CRIMSON_STATUS_NEUTRAL;
    std::string              overlay_text;
    // 表格列头与按行优先存储的单元格数据
    // Table column headers and row-major cell data
    std::vector<std::string> table_headers;
    std::vector<std::string> table_cells;
    std::vector<CrimsonColorRGBA> table_text_colors;
    std::uint32_t            table_column_count = 0;
    std::uint32_t            table_row_count = 0;
    // 文件浏览/保存模式约束
    // File browser / save constraints
    std::uint8_t             file_dialog_mode = CRIMSON_FILE_OPEN;
    std::uint8_t             confirm_overwrite = 1;
    std::string              file_filter;
    std::string              initial_directory;
    // 是否只读
    // Whether read-only
    bool                     read_only = false;
    // 是否隐藏
    // Whether hidden
    bool                     hidden = false;
    // 保存此设置的更改后提示重启游戏。
    // Notify the player to restart the game after saving changes to this setting.
    bool                     requires_restart = false;
};

// 已注册的设置分组
// A registered setting section
struct RegisteredSection {
    // 分组唯一键
    // Section unique key
    std::string                 key;
    // 分组标题
    // Section title
    std::string                 title;
    // 是否隐藏
    // Whether hidden
    bool                        hidden = false;
    // 是否支持折叠与默认折叠状态
    // Whether collapsible and default collapsed state
    bool                        collapsible = false;
    bool                        default_collapsed = false;
    // 分组内的设置项
    // Items in this section
    std::vector<RegisteredItem> items;
};

// 已注册的页签（内容按需懒加载，并记录加载时的语言代码）
// A registered tab (content lazy-loaded on demand, recording the lang_code it was loaded with)
struct RegisteredTab {
    // 页签唯一键
    // Tab unique key
    std::string                    key;
    // 页签标题
    // Tab title
    std::string                    title;
    // 是否为主页页签
    // Whether this is the homepage tab
    bool                           is_homepage = false;
    // 内容是否已加载
    // Whether the content has been loaded
    bool                           content_loaded = false;
    // 内容加载时使用的语言代码
    // lang_code used when the content was loaded
    std::string                    loaded_lang_code;
    // 页签内的分组
    // Sections in this tab
    std::vector<RegisteredSection> sections;
};

// 已注册的模组主页信息（懒加载）
// Registered mod homepage info (lazy-loaded)
struct RegisteredHomepage {
    // 是否已加载
    // Whether loaded
    bool        loaded = false;
    // 加载时使用的语言代码
    // lang_code used when loaded
    std::string loaded_lang_code;
    // 主页标题
    // Homepage title
    std::string title;
    // 主页正文
    // Homepage body
    std::string summary;
    // 作者覆盖
    // Author override
    std::string author;
    // 版本覆盖
    // Version override
    std::string version;
    // 已校验的外部主页网址；空串表示没有可打开的网址。
    // Validated external homepage URL; empty means no URL can be opened.
    std::string url;
};

// 按钮回调句柄（模组通过 API 独立注册）
// Button callback handle (registered independently by the mod via the API)
struct ButtonHandler {
    // 回调函数
    // Callback function
    CrimsonModButtonCallbackFn fn = nullptr;
    // 透传用户指针
    // Opaque user pointer passed through
    void*                      user_data = nullptr;
};

// 设置项激活回调句柄
// Item activation callback handle
struct ItemActivatedHandler {
    // 回调函数
    // Callback function
    CrimsonModItemActivatedFn fn = nullptr;
    // 透传用户指针
    // Opaque user pointer passed through
    void*                     user_data = nullptr;
};

// 已注册模组的完整宿主侧状态（信息与页签均懒加载，回调原样保存）
// Full host-side state of a registered mod (info and tabs are lazy-loaded, callbacks kept as-is)
struct RegisteredMod {
    // 查询与事件副本持有模块，注销后已取出的回调仍可安全返回。
    // Query and event copies retain the module so extracted callbacks can safely return after unregister.
    std::shared_ptr<void> callbackModule;
    std::unordered_map<std::string,BindingFilter> binding_filters;
    std::unordered_map<std::string, std::vector<CrimsonTableCellStyle>> table_cell_styles;
    std::unordered_map<std::string, std::vector<TabAction>> tab_actions;
    std::unordered_set<std::string> managed_tabs;
    std::unordered_map<std::string, std::uint32_t> item_presentations;
    std::unordered_map<std::string, std::shared_ptr<const ItemIcon>> item_icons;
    std::size_t item_icon_bytes = 0;
    // 模组唯一 ID
    // Unique mod ID
    std::string                  mod_id;
    // 兜底名称
    // Fallback name
    std::string                  fallback_name;
    // 已加载的模组名称
    // Loaded mod name
    std::string                  mod_name;
    // 版本号
    // Version string
    std::string                  mod_version;
    // 作者
    // Author
    std::string                  mod_author;
    // 模组简介
    // Mod description
    std::string                  mod_description;
    // 是否提供主页
    // Whether a homepage is provided
    bool                         has_homepage = false;
    // 透传给回调的用户指针
    // User pointer passed through to callbacks
    void*                        user_data = nullptr;

    // 模组信息是否已加载
    // Whether the mod info has been loaded
    bool                         info_loaded = false;
    // 信息加载时的语言代码
    // lang_code used when the info was loaded
    std::string                  info_lang_code;
    // 页签列表是否已加载
    // Whether the tab list has been loaded
    bool                         tabs_loaded = false;
    // 页签加载时的语言代码
    // lang_code used when the tabs were loaded
    std::string                  tabs_lang_code;
    // 是否有未保存的修改
    // Whether there are unsaved changes
    bool                         has_unsaved_changes = false;
    // 按页签与设置键保留修改前的值；刷新内容不会抹去尚未保存的重启需求。
    // Keep values before edits by tab and item key; content refreshes preserve pending restart requirements.
    std::unordered_map<std::string, RestartSettingChange> restart_baselines;
    std::uint64_t restart_revision = 0;
    // 主页信息
    // Homepage info
    RegisteredHomepage           homepage;

    // 页签列表
    // Tab list
    std::vector<RegisteredTab>   tabs;

    // —— 模组提供的回调 ——
    // —— Callbacks provided by the mod ——
    // 查询模组信息
    // Query mod info
    CrimsonModGetInfoFn          get_mod_info = nullptr;
    // 查询页签列表
    // Query tab list
    CrimsonModGetTabsFn          get_tabs = nullptr;
    // 查询页签内容
    // Query tab content
    CrimsonModGetTabContentFn    get_tab_content = nullptr;
    // 查询主页
    // Query homepage
    CrimsonModGetHomepageFn      get_homepage = nullptr;
    // 单项配置修改通知
    // Single setting changed notification
    CrimsonModOnSettingChangedFn on_setting_changed = nullptr;
    // 设置项激活事件
    // Item activation event
    CrimsonModOnItemActivatedFn  on_item_activated = nullptr;
    // 按钮点击事件
    // Button click event
    CrimsonModOnButtonClickedFn  on_button_clicked = nullptr;
    // 恢复默认
    // Reset to defaults
    CrimsonModResetDefaultsFn    reset_defaults = nullptr;
    // 完整配置保存
    // Full config save
    CrimsonModSaveConfigFn       on_save_config = nullptr;
    // 自绘行进入
    // Custom row enter
    CrimsonModCustomRowEnterFn   on_custom_row_enter = nullptr;
    // 自绘行退出
    // Custom row exit
    CrimsonModCustomRowExitFn    on_custom_row_exit = nullptr;
    // 自绘行渲染
    // Custom row render
    CrimsonModCustomRowRenderFn  on_custom_row_render = nullptr;
    // 自绘行输入
    // Custom row input
    CrimsonModCustomRowInputFn   on_custom_row_input = nullptr;

    // 按设置项键索引的按钮回调
    // Button callbacks indexed by item key
    std::unordered_map<std::string, ButtonHandler>        button_handlers;
    // 按设置项键索引的激活回调
    // Activation callbacks indexed by item key
    std::unordered_map<std::string, ItemActivatedHandler> activated_handlers;

    // 当前生效的启停状态（注册时取自保存的选择）；禁用时宿主不绘制叠加层、不派发热键、不打开页面。
    // Effective enabled state (taken from the stored choice at registration); while disabled the host draws no overlays, dispatches no hotkeys and opens no pages.
    bool                         enabled = true;
    // 模组声明运行中无法启停，切换在重启后生效。
    // The mod declared it cannot switch at runtime; toggling applies after a restart.
    bool                         enable_requires_restart = false;
    // 启停监听及其模块引用，重注册时保留。
    // Enable listener and its module reference, preserved across re-registration.
    CrimsonModEnabledChangedFn   on_enabled_changed = nullptr;
    void*                        enabled_user_data = nullptr;
    std::shared_ptr<void>        enabledCallbackModule;
};

// 当前激活的第三层自定义页面
// The currently active third-level custom page
struct ActiveCustomPage {
    std::shared_ptr<void> callbackModule;
    // 是否有激活的页面
    // Whether a page is active
    bool                         active = false;
    // 所属模组 ID
    // Owning mod ID
    std::string                  mod_id;
    // 页面 ID
    // Page ID
    std::string                  page_id;
    // 页面回调集合
    // Page callback set
    CrimsonModCustomPageCallbacks callbacks{};
    // 透传用户指针
    // Opaque user pointer passed through
    void*                        user_data = nullptr;
    // on_enter 是否已调用
    // Whether on_enter has been called
    bool                         entered = false;
};

// 屏幕上一个可见配置项的记录（虚拟 1080p 坐标）
// Record of one visible setting item on screen (virtual 1080p coordinates)
struct VisibleItemRecord {
    // 所属页签键
    // Owning tab key
    std::string tab_key;
    // 设置项键
    // Item key
    std::string item_key;
    // 屏幕顶部坐标
    // Top edge on screen
    float       top = 0.0f;
    // 屏幕底部坐标
    // Bottom edge on screen
    float       bottom = 0.0f;
    // 是否为焦点项
    // Whether it is the focused item
    bool        is_focused = false;
    // 是否被悬停
    // Whether it is hovered
    bool        is_hovered = false;
};

// 已注册的游戏叠加层
// A registered game overlay layer
struct RegisteredOverlayLayer {
    // 所属模组 ID
    // Owning mod ID
    std::string               mod_id;
    // 图层 ID
    // Layer ID
    std::string               layer_id;
    // 显示名称
    // Display name
    std::string               display_name;
    // z 序，越大越靠上
    // z-order, larger draws on top
    std::int32_t              z_order = 0;
    // 是否启用
    // Whether enabled
    bool                      enabled = true;
    // 每帧绘制回调
    // Per-frame render callback
    CrimsonModOverlayRenderFn render_fn = nullptr;
    // 透传用户指针
    // Opaque user pointer passed through
    void*                     user_data = nullptr;
    // 绘制快照持有回调模块直到本帧结束。
    // Render snapshots retain the callback module through the end of the frame.
    std::shared_ptr<void> callbackModule;
};

// 线程安全的模组注册与按需懒加载中心（单例）
// Thread-safe mod registry and on-demand lazy-loading center (singleton)
class ModRegistry {
public:
    bool SetTabActions(const std::string& mod_id, const std::string& tab, const CrimsonTabAction* actions, std::uint32_t count);
    bool SetTabManaged(const std::string& mod_id, const std::string& tab, bool managed);
    std::vector<TabAction> GetTabActions(const std::string& mod_id, const std::string& tab) const;
    bool InvokeTabAction(const std::string& mod_id, const std::string& tab, const std::string& key);
    bool SetItemPresentation(const std::string& mod_id, const std::string& tab, const std::string& item, std::uint32_t flags);
    bool SetItemIcon(const std::string& mod_id, const std::string& tab, const std::string& item, const CrimsonItemIcon* icon);
    int OverlayState(const std::string& mod_id, const std::string& layer_id) const;
    bool SetTableCellStyles(const std::string& mod_id, const std::string& tab_key,
        const std::string& item_key, const CrimsonTableCellStyle* styles, std::uint32_t count);
    // 获取全局单例
    // Get the global singleton
    static ModRegistry& Instance();

    // 清空所有已注册模组与叠加层
    // Clear all registered mods and overlay layers
    void Clear();

    // 注册（或更新）一个模组
    // Register (or update) a mod
    bool RegisterMod(const CrimsonModRegistration* reg);
    // 按 mod_id 注销模组
    // Unregister a mod by mod_id
    bool UnregisterMod(const std::string& mod_id);

    // 按需懒加载接口（在 UI 打开/切换页签/切换语言时调用）
    // Lazy-loading interface (called when the UI opens, switches tabs or changes language)
    // 确保所有模组的列表信息已按指定语言加载
    // Ensure every mod's list info is loaded for the given language
    void EnsureModListInfoLoaded(const std::string& lang_code);
    // 确保指定模组的页签列表已加载
    // Ensure the given mod's tab list is loaded
    void EnsureModTabsLoaded(std::size_t mod_index, const std::string& lang_code);
    // 确保指定页签的内容已加载
    // Ensure the given tab's content is loaded
    void EnsureTabContentLoaded(std::size_t mod_index, std::size_t tab_index, const std::string& lang_code);

    // 动态刷新与实时修改 API
    // Dynamic refresh and runtime-modification API
    // 立即刷新指定模组与页签
    // Immediately refresh the given mod and tab
    bool RefreshTab(const std::string& mod_id, const std::string& tab_key);
    // 立即刷新模组列表
    // Immediately refresh the mod list
    void RefreshModList();
    // 配置并复制绑定过滤策略，空页签为通配、空指针移除对应策略。
    // Configure and copy a binding filter; empty tabs are wildcards and null removes the corresponding policy.
    bool SetBindingFilter(const std::string& mod_id,const std::string& tab_key,const std::string& item_key,const CrimsonBindingFilter* filter);
    BindingFilter GetBindingFilter(const std::string& mod_id,const std::string& tab_key,const std::string& item_key) const;
    // 实时彻底更新设置项的完整数据（类型、值、约束、标题、说明、可见性与只读态等）。
    // Thoroughly update a setting item's complete data at runtime (type, value, constraints, title, description, visibility, etc.).
    bool UpdateItem(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, const CrimsonModSettingItem& new_item);
    // 原子替换条目回调组。
    // Atomically replace an item's callbacks.
    bool SetItemCallbacks(const std::string& mod_id, const std::string& item_key, const CrimsonItemCallbacks* callbacks);

    // 获取模组列表快照（加锁拷贝）
    // Get a snapshot copy of the mod list (taken under lock)
    std::vector<RegisteredMod> GetModsSnapshot() const;
    // 按稳定 ID 查询并懒加载主页网址，避免选择变化或注销后打开另一模组的页面。
    // Query and lazily load a homepage URL by stable ID so selection changes or removal cannot open another mod's page.
    std::string GetModHomepageUrl(const std::string& mod_id, const std::string& lang_code);
    // 模组数量
    // Mod count
    std::size_t GetModCount() const;
    // 当前修订版本号
    // Current revision number
    std::uint64_t GetRevision() const;

    // 应用一次设置修改（写入当前值并触发 on_setting_changed）
    // Apply a setting change (writes the current value and fires on_setting_changed)
    bool ApplySettingChange(const std::string& mod_id,
                            const std::string& tab_key,
                            const std::string& item_key,
                            const OwnedSettingValue& new_value);

    // 交互（delta_direction: 0 激活/确认, -1 减少/上一项, +1 增加/下一项）
    // Interact with an item (delta_direction: 0 = activate/confirm, -1 = decrease/previous, +1 = increase/next)
    bool InteractWithItem(std::size_t mod_index,
                          std::size_t tab_index,
                          std::size_t section_index,
                          std::size_t item_index,
                          int delta_direction,
                          OwnedSettingValue* out_new_value = nullptr,
                          const char* expected_mod = nullptr, const char* expected_tab = nullptr, const char* expected_item = nullptr);

    // 触发设置项激活事件（F、Enter 或点击设置项）
    // Fire a setting-item activation event (F, Enter or clicking the item)
    bool NotifyItemActivated(std::size_t mod_index,
                             std::size_t tab_index,
                             std::size_t section_index,
                             std::size_t item_index);

    // 直接设置文本类设置项的值
    // Set a text-like item's value directly
    bool SetItemTextValue(std::size_t mod_index,
                          std::size_t tab_index,
                          std::size_t section_index,
                          std::size_t item_index,
                          const std::string& new_text);

    // 恢复默认（tab_index < 0 时恢复全部页签）
    // Reset to defaults (tab_index < 0 resets all tabs)
    bool ResetToDefaults(std::size_t mod_index, int tab_index = -1);
    // 保存模组配置（触发保存回调）
    // Save the mod's config (fires the save callbacks)
    bool SaveMod(std::size_t mod_index, const char* expected_mod = nullptr);
    // 放弃未保存的修改
    // Discard unsaved changes
    bool DiscardModChanges(std::size_t mod_index);
    // 是否有未保存的修改
    // Whether there are unsaved changes
    bool HasUnsavedChanges(std::size_t mod_index) const;

    // 实时局部更新与可见性控制
    // Real-time partial updates and visibility control
    // 标记页签列表需要更新
    // Mark the tab list as needing an update
    bool UpdateTabs(const std::string& mod_id);
    // 实时替换指定页签的内容
    // Replace the given tab's content at runtime
    bool UpdateTabContent(const std::string& mod_id, const std::string& tab_key, const CrimsonModTabContent* new_content);
    // 设置分组可见性
    // Set a section's visibility
    bool SetSectionVisible(const std::string& mod_id, const std::string& tab_key, const std::string& section_key, bool visible);

    // 自绘配置行生命周期调用
    // Custom-drawn row lifecycle dispatch
    // 自绘行进入（获得焦点）
    // Custom row entered (gained focus)
    void NotifyCustomRowEnter(const std::string& mod_id, const std::string& tab_key, const std::string& item_key);
    // 自绘行退出（失去焦点）
    // Custom row exited (lost focus)
    void NotifyCustomRowExit(const std::string& mod_id, const std::string& tab_key, const std::string& item_key);
    // 自绘行渲染
    // Custom row render
    void RenderCustomRow(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, const CrimsonCustomRenderContext& ctx);
    // 自绘行输入分发
    // Custom row input dispatch
    bool DispatchCustomRowInput(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, const CrimsonCustomInputEvent& ev);

    // 第三层自定义页面生命周期
    // Third-level custom page lifecycle
    // 打开自定义页面
    // Open a custom page
    bool OpenCustomPage(const std::string& mod_id, const std::string& page_id, const CrimsonModCustomPageCallbacks* callbacks, void* user_data);
    // 关闭当前模组的自定义页面（若为空字符串则无条件关闭）
    // Close the current mod's custom page (unconditionally closed if mod_id is empty)
    bool CloseCustomPage(const std::string& mod_id = "");
    // 获取当前激活页面的快照
    // Get a snapshot of the currently active page
    ActiveCustomPage GetActiveCustomPage() const;
    // 若页面已激活但尚未进入，则调用其 on_enter
    // Call on_enter if the page is active but not yet entered
    void EnsureCustomPageEntered();
    // 渲染当前激活页面
    // Render the currently active page
    void RenderCustomPage(const CrimsonCustomRenderContext& ctx);
    // 向当前激活页面分发输入
    // Dispatch input to the currently active page
    bool DispatchCustomPageInput(const CrimsonCustomInputEvent& ev);

    // 屏幕上可见配置项快照（由 UI 布局在菜单打开时更新，菜单关闭时清空）
    // On-screen visible items snapshot (updated by the UI layout while the menu is open, cleared when closed)
    // 更新可见项快照
    // Update the visible-items snapshot
    void UpdateVisibleItemsSnapshot(const std::string& mod_id, std::vector<VisibleItemRecord> items);
    // 清空可见项快照
    // Clear the visible-items snapshot
    void ClearVisibleItemsSnapshot();
    // 查询可见项（写入 out_items，返回是否成功）
    // Query visible items (fills out_items, returns success)
    bool GetVisibleItems(const std::string& mod_id, CrimsonVisibleItemInfo* out_items, std::uint32_t max_count, std::uint32_t* out_total_count) const;

    // 游戏叠加层（按 z_order 排序，Mod Menu 自身始终在最顶层）
    // Game overlay layers (sorted by z_order; the Mod Menu itself always stays on top)
    // 使用掩码原子新建或更新叠加层，空指针删除。
    // Atomically create or patch an overlay with a field mask; null removes it.
    bool SetOverlayLayer(const std::string& mod_id, const std::string& layer_id, const CrimsonOverlayLayer* layer);
    // 注册叠加层
    // Register an overlay layer
    bool RegisterOverlayLayer(const std::string& mod_id, const std::string& layer_id, const std::string& display_name,
                              std::int32_t z_order, CrimsonModOverlayRenderFn render_fn, void* user_data);
    // 注销叠加层
    // Unregister an overlay layer
    bool UnregisterOverlayLayer(const std::string& mod_id, const std::string& layer_id);
    // 调整叠加层 z 序
    // Change an overlay layer's z-order
    bool SetOverlayLayerOrder(const std::string& mod_id, const std::string& layer_id, std::int32_t z_order);
    // 上移或下移叠加层排序（direction < 0 上移，> 0 下移）
    // Move an overlay layer order up or down (direction < 0 moves up, > 0 moves down)
    bool MoveOverlayLayerOrder(const std::string& mod_id, const std::string& layer_id, int direction);
    // 启用或禁用叠加层
    // Enable or disable an overlay layer
    bool SetOverlayLayerEnabled(const std::string& mod_id, const std::string& layer_id, bool enabled);
    // 获取叠加层快照（已按 z_order 排序）
    // Get the overlay layer snapshot (sorted by z_order)
    std::vector<RegisteredOverlayLayer> GetOverlayLayersSnapshot() const;
    // 是否存在已启用的叠加层
    // Whether any overlay layer is enabled
    bool HasEnabledOverlayLayers() const;
    // 渲染所有已启用的叠加层
    // Render all enabled overlay layers
    void RenderOverlayLayers(const CrimsonOverlayRenderContext& ctx);

    // 把设置项当前值格式化为展示字符串
    // Format an item's current value into a display string
    static std::string FormatItemValue(const RegisteredItem& item);

    // 弹窗使用先进先出队列，独立于菜单和第三层页面。
    // Dialogs use a FIFO queue independent of the menu and third-level pages.
    CrimsonDialogHandle ShowDialog(const std::string& mod_id, const CrimsonDialogOptions& options);
    bool CloseDialog(const std::string& mod_id, CrimsonDialogHandle handle);
    std::shared_ptr<const DialogRequest> GetActiveDialog() const;
    bool HasDialogWork() const;
    bool CompleteDialog(CrimsonDialogHandle handle, CrimsonDialogResult result);
    void DispatchDialogResults();
    void ClearDialogs();

    // 监听和模组生命周期共用串行边界；回调可安全更新或移除自身。
    // Listeners and mod lifetimes share a serialization boundary; callbacks can safely update or remove themselves.
    bool SetHotkeyListener(const std::string& mod_id, const std::string& id, const CrimsonHotkeyListener* listener);
    bool SetHotkeyEnabled(const std::string& mod_id, const std::string& id, bool enabled);
    bool HasHotkeyListeners() const;
    void DispatchHotkeys(const HotkeyInputSnapshot& input);

    // 模组启停：已注册模组返回生效状态，否则返回保存的选择；宿主自身不可禁用。
    // Mod enable state: registered mods report the effective state, others the stored choice; the host itself cannot be disabled.
    static bool CanDisableMod(const std::string& mod_id);
    bool IsModEnabled(const std::string& mod_id) const;
    // 玩家切换：保存选择；可运行时切换的模组立即生效并在锁外通知一次，需要重启的模组排队重启提示。
    // Player toggle: stores the choice; runtime-switchable mods apply it at once and are notified once outside locks, restart-only mods queue a restart notice.
    bool SetModEnabled(const std::string& mod_id, bool enabled);
    bool SetModEnabledListener(const std::string& mod_id, CrimsonModEnabledChangedFn fn, void* user_data, std::uint32_t flags);
    // 配置加载后把保存的选择应用到更早注册的模组。
    // Apply stored choices to mods that registered before the configuration was loaded.
    void ApplyStoredModEnabledStates();

private:
    // 在持锁状态下查询模组是否被玩家禁用（未注册视为未禁用）。
    // Query under the lock whether the player disabled a mod (unregistered counts as not disabled).
    bool ModDisabledLocked(const std::string& mod_id) const;
    // 应用一次生效状态变化；返回是否实际变化。
    // Apply one effective-state change; returns whether it actually changed.
    bool ApplyModEnabled(const std::string& mod_id, bool enabled, bool player_toggle);
    void ResolveHotkeyItem(HotkeyListenerState& listener);
    void RemoveHotkeysLocked(const std::string* mod_id);
    std::recursive_mutex m_hotkey_mutex;
    std::unordered_map<std::string, std::shared_ptr<HotkeyListenerState>> m_hotkeys;
    bool m_dispatching_hotkeys = false;
    // 私有构造，单例模式
    // Private constructor, singleton pattern
    ModRegistry() = default;

    // 在持锁状态下使宿主模组的 Overlays 页签缓存失效，确保叠加层列表与排序变更立即在 UI 生效
    // Invalidate the host mod's Overlays tab cache while locked so layer list/order changes reflect immediately in UI
    void InvalidateHostOverlaysTabLocked();

    // 保护以下所有成员的互斥锁
    // Mutex guarding all members below
    mutable std::mutex                  m_mutex;
    std::deque<std::shared_ptr<const DialogRequest>> m_dialogs;
    std::deque<std::pair<std::shared_ptr<const DialogRequest>, CrimsonDialogResult>> m_dialog_results;
    CrimsonDialogHandle m_next_dialog = 1;
    // 已注册模组列表
    // Registered mod list
    std::vector<RegisteredMod>          m_mods;
    // 修订版本号，从 1 开始，每次结构性变更后递增
    // Revision counter, starts at 1 and increments on structure or value changes
    std::uint64_t                       m_revision = 1;
    // 当前激活的自定义页面
    // Currently active custom page
    ActiveCustomPage                    m_custom_page;
    std::vector<ActiveCustomPage>        m_pending_page_exits;
    std::uint32_t                       m_custom_page_thread = 0;
    // 可见项快照对应的模组 ID
    // Mod ID the visible-items snapshot belongs to
    std::string                         m_visible_mod_id;
    // 当前屏幕上可见的配置项
    // Setting items currently visible on screen
    std::vector<VisibleItemRecord>      m_visible_items;
    // 已注册的叠加层列表
    // Registered overlay layers
    std::vector<RegisteredOverlayLayer> m_overlay_layers;
};

} // namespace cmm
