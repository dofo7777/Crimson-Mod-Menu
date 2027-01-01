// 模组注册中心的内部数据结构与线程安全注册表（ModRegistry 单例）声明
// Internal data structures and the thread-safe mod registry (ModRegistry singleton) declarations
#pragma once

#include "crimson_mod_menu_api.h"
#include "crimson_mod_menu_enable_api.h"
#include "cmm_hotkeys.h"
#include "cmm_toasts.h"
#include "cmm_tab_scroll.h"
#include "../overlay/cmm_binding_filter.h"

#include <atomic>
#include <cstdint>
#include <condition_variable>
#include <deque>
#include <thread>
#include <initializer_list>
#include <utility>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// 颜色逐分量比较，供条目内容比较判断更新是否无变化。
// Per-channel color comparison so item content comparisons can detect no-op updates.
inline bool operator==(const CrimsonColorRGBA& a, const CrimsonColorRGBA& b) noexcept {
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

namespace cmm {
namespace hook { struct StreamPreview; }
// 宿主自身的模组 id：注册进列表的条目、托管目录、ini 与日志都按它命名
// The host's own mod id: the entry it registers, its managed folder, ini and logs are all named after it
inline constexpr char kHostModId[] = "CrimsonModMenu";
inline constexpr wchar_t kHostModWide[] = L"CrimsonModMenu";


// 弹窗拥有提交文本；队列只共享不可变请求，结果在渲染线程分发。
// Dialogs own submitted text; queues share immutable requests and dispatch results on the render thread.
// 弹窗样式决定绘制路径：消息弹窗复用原生对话框，知识弹窗复用原生知识信息面板。
// The dialog style selects the draw path: message dialogs reuse the native dialog and knowledge popups reuse the native knowledge information panel.
enum class DialogStyle : std::uint8_t {
    Message = 0,
    Knowledge = 1,
    Input = 2,
    MultilineInput = 3
};

struct DialogRequest {
    CrimsonDialogHandle handle = 0;
    std::string mod_id, title, message, yes_text, no_text;
    // 知识弹窗的分类小标题，消息弹窗为空。
    // Category caption for knowledge popups, empty for message dialogs.
    std::string category;
    std::uint32_t yes_hold_ms = 0, no_hold_ms = 0;
    CrimsonDialogResultFn on_result = nullptr;
    CrimsonInputDialogResultFn on_input_result = nullptr;
    std::string initial_text;
    std::uint32_t max_bytes = 0;
    void* user_data = nullptr;
    // 宿主重启通知仅提供关闭操作，不调用模组结果回调。
    // Host restart notices offer only dismissal and never invoke mod result callbacks.
    bool restart_notice = false;
    DialogStyle style = DialogStyle::Message;
    // 已转换的预乘 BGRA8 像素，提交时复制，弹窗关闭后释放。
    // Converted premultiplied BGRA8 pixels, copied on submission and released when the popup closes.
    std::shared_ptr<const std::vector<std::uint8_t>> image_pixels;
    std::uint32_t image_width = 0, image_height = 0;
};

// 完成结果拥有输入文本，取消与注销会随队列一并释放。
// Completion records own input text, released together with the queue on cancellation or unregister.
struct DialogCompletion {
    std::shared_ptr<const DialogRequest> first;
    CrimsonDialogResult second;
    std::string text;
    DialogCompletion(std::shared_ptr<const DialogRequest> request, CrimsonDialogResult result, std::string value = {})
        : first(std::move(request)), second(result), text(std::move(value)) {}
};

struct TabAction {
    std::string key, label;
    std::uint32_t keyboard_vk = 0, gamepad_button = 0;
    bool enabled = false;
};

// 模组注册的展示提示，宿主将其绘制在第三层页面的返回提示之前。
// A display hint registered by a mod, drawn before the third-level page's Back guide.
struct KeyHint {
    std::string key, label;
    std::uint32_t keyboard_vk = 0, gamepad_button = 0;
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
    bool operator==(const OwnedSettingValue&) const = default;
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
    CrimsonFunctionIcon function = CRIMSON_FUNCTION_ICON_NONE;
};

// 轮盘条目配置与运行时状态（跨页签重载保留，注销时清除）。
// Radial item options and runtime state (preserved across tab reloads, cleared on unregister).
struct RadialItemConfig {
    std::uint32_t state_mode = CRIMSON_RADIAL_STATE_NONE;
    std::vector<std::string> states;
    std::int32_t active_state = 0;
    std::int32_t is_active = -1;
    std::string status_text;
    bool operator==(const RadialItemConfig&) const = default;
};

// 注册表、行快照和选择器共享不可变选项。内容相同的更新仍视为未改变。
// Registry, row snapshots and pickers share immutable labels. Compare by value for no-op updates.
class OptionLabels {
public:
    using List = std::vector<std::string>;
    OptionLabels() = default;
    OptionLabels(std::initializer_list<std::string> labels) : OptionLabels(List(labels)) {}
    explicit OptionLabels(List labels) : data_(std::make_shared<const List>(std::move(labels))) {}
    void clear() { data_.reset(); }
    std::size_t size() const { return data_ ? data_->size() : 0; }
    bool empty() const { return size() == 0; }
    const std::string& operator[](std::size_t index) const { return (*data_)[index]; }
    auto begin() const { return values().begin(); }
    auto end() const { return values().end(); }
    bool operator==(const OptionLabels& other) const {
        return data_ == other.data_ || values() == other.values();
    }

private:
    const List& values() const {
        static const List empty;
        return data_ ? *data_ : empty;
    }
    std::shared_ptr<const List> data_;
};

inline constexpr std::size_t kInlineOptionLimit = 256;

// 已注册的单个设置项（宿主侧持久化副本，含约束与可见性状态）
// A registered setting item (host-side persistent copy, including constraints and visibility state)
struct RegisteredItem {
    std::uint32_t presentation = 0;
    // 模组声明的轮盘显示位置与置顶标志。
    // Mod-declared radial placement and pin flags.
    std::uint32_t radial_flags = 0;
    // 模组声明的轮盘状态转换配置与当前状态。
    // Mod-declared radial state conversion options and current state.
    RadialItemConfig radial_config;
    std::shared_ptr<const ItemIcon> icon;
    // 模组通过扩展导出设置的简短悬停提示（UTF-8），与右侧详情说明相互独立。
    // Short hover hint (UTF-8) set through the extension export, independent of the details-panel description.
    std::string tooltip;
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
    OptionLabels             options;
    bool HasOptionPicker() const {
        return control_type == CRIMSON_CONTROL_DROPDOWN && options.size() > kInlineOptionLimit;
    }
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
    // 逐字段比较；更新内容未变时不提升修订号。
    // Field-wise comparison; an update with unchanged content does not bump the revision.
    bool operator==(const RegisteredItem&) const = default;
};

// 轮盘支持性独立于显示位置；不支持的控件保留完整菜单入口。
// Radial support is independent of placement; unsupported controls keep their full-menu entry.
bool IsRadialControlSupported(const RegisteredItem& item) noexcept;
bool IsItemVisibleInMenu(const RegisteredItem& item) noexcept;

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
    bool operator==(const RegisteredSection&) const = default;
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

// 放弃更改监听及其所属模块的生命周期引用。
// Discard listener and a lifetime reference to its owning module.
struct DiscardHandler {
    CrimsonModDiscardChangesFn callback = nullptr;
    void* user_data = nullptr;
    std::shared_ptr<void> module;
};

// 同一注册代次的保存门控：保存全程持有，注销在结束持久化前获取一次以等待进行中的保存结束。
// Save gate of one registration generation: held for the whole save; unregister acquires it once before ending persistence to wait for in-flight saves.
// 使用递归互斥，保存回调内发起的嵌套保存不会自死锁，跨线程保存仍然完全序列化。
// A recursive mutex is used so nested saves started inside a save callback cannot self-deadlock, while cross-thread saves still fully serialize.
struct ModSaveGate {
    std::recursive_mutex serialize;
};

// 已注册模组的完整宿主侧状态（信息与页签均懒加载，回调原样保存）
// Full host-side state of a registered mod (info and tabs are lazy-loaded, callbacks kept as-is)
struct RegisteredMod {
    std::shared_ptr<struct CallbackGate> callbacksGate;
    std::uint64_t owner_handle = 0;
    // 查询代次在注册、失效、推送与查询提交时更新，拒绝锁外回调返回的过期结果。
    // Advance the query generation on registration, invalidation, pushes and commits to reject stale unlocked callback results.
    std::uint64_t load_revision = 0;
    // 放弃监听独立持有模块；处理中拒绝同模组嵌套放弃，注销使用共用生命周期边界。
    // The discard listener retains its module; nested discards are rejected and unregister shares its lifetime boundary.
    std::shared_ptr<DiscardHandler> discard_handler;
    bool discarding = false;
    // 查询与事件副本持有模块，注销后已取出的回调仍可安全返回。
    // Query and event copies retain the module so extracted callbacks can safely return after unregister.
    std::shared_ptr<void> callbackModule;
    std::unordered_map<std::string,BindingFilter> binding_filters;
    std::unordered_map<std::string, std::vector<CrimsonTableCellStyle>> table_cell_styles;
    std::unordered_map<std::string, std::vector<TabAction>> tab_actions;
    // 模组按键提示，整份替换；空表示不显示任何提示
    // Mod key hints, replaced as a whole; empty means no hints are drawn
    std::vector<KeyHint> key_hints;
    std::unordered_map<std::string, TabScroll> tab_scroll;
    std::unordered_set<std::string> managed_tabs;
    std::unordered_map<std::string, std::uint32_t> item_presentations;
    std::unordered_map<std::string, std::uint32_t> item_radial_flags;
    std::unordered_map<std::string, RadialItemConfig> item_radial_configs;
    std::unordered_map<std::string, std::shared_ptr<const ItemIcon>> item_icons;
    std::size_t item_icon_bytes = 0;
    std::unordered_map<std::string, std::string> item_tooltips;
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
    // 页签失效或本地化页签列表替换时，保留各页签的编辑标记。
    // Edited tabs survive invalidation and replacement of the localized tab list.
    std::unordered_set<std::string> edited_tabs;
    std::uint64_t registration_id = 0;
    // 本注册代次的保存门控，重注册时换新；快照拷贝共享同一门控。
    // Save gate of this registration generation, replaced on re-registration; snapshot copies share the same gate.
    std::shared_ptr<ModSaveGate> save_gate;
    void MarkEdited(const std::string& key) {
        if (managed_tabs.contains(key)) return;
        edited_tabs.insert(key);
        has_unsaved_changes = true;
    }
    // 按页签与设置键保留修改前的值；刷新内容不会抹去尚未保存的重启需求。
    // Keep values before edits by tab and item key; content refreshes preserve pending restart requirements.
    std::unordered_map<std::string, RestartSettingChange> restart_baselines;
    std::uint64_t restart_revision = 0;
    // 宿主托管保存：本会话已套用存储值的页签，以及恢复默认后等待从存储中清除的未加载页签。
    // Host-managed saving: tabs that already received stored values this session, and unloaded tabs reset to defaults awaiting removal from storage.
    std::unordered_set<std::string> persist_applied_tabs;
    std::unordered_set<std::string> persist_reset_tabs;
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

// 模组或页签声明的自绘页面绑定配置
// Custom page binding declared by a mod or settings tab
struct RegisteredCustomPageBinding {
    std::shared_ptr<CallbackGate> callbacksGate;
    std::string modId;
    void Enter() const;
    void Exit() const;
    void Render(const CrimsonCustomRenderContext& context) const;
    void Input(const CrimsonCustomInputEvent& event) const;
    std::uint32_t flags = CRIMSON_PAGE_DEFAULT;
    std::string page_id;
    CrimsonModCustomPageCallbacks callbacks{};
    void* user_data = nullptr;
    std::shared_ptr<void> callbackModule;
    std::shared_ptr<void> callbackData;
};

// 当前激活的第三层自定义页面
// The currently active third-level custom page
struct ActiveCustomPage {
    std::shared_ptr<hook::StreamPreview> texture;
    bool excludeCapture = false;
    std::shared_ptr<CallbackGate> callbacksGate;
    std::uint32_t flags = CRIMSON_PAGE_DEFAULT;
    std::shared_ptr<void> callbackModule;
    std::shared_ptr<void> callbackData;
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
    bool                         return_to_game = false;

    bool UsesHostControls() const noexcept { return active && (flags & CRIMSON_PAGE_HOST_CONTROLS); }
    bool UsesCustomCanvas() const noexcept { return active && !UsesHostControls(); }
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

// 每代注册和每个叠加层独立控制回调准入，注销后丢弃过期快照。
// Each registration generation and overlay independently rejects stale callback snapshots.
struct CallbackGate {
    std::mutex mutex;
    std::condition_variable cv;
    bool accepting = true;
    std::size_t active = 0;
    // 当前正位于回调内的线程；拆除时只等待其他线程，避免回调内注销自身图层时自死锁。
    // Threads currently inside the callback; teardown waits only for other threads so a callback unregistering its own layer cannot self-deadlock.
    std::vector<std::thread::id> activeThreads;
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
    std::shared_ptr<void> callbackData;
    std::shared_ptr<CallbackGate> callbackGate;

    CrimsonPresentFn present = nullptr;
    bool excludeCapture = false;
};

// 线程安全的模组注册与按需懒加载中心（单例）
// Thread-safe mod registry and on-demand lazy-loading center (singleton)
class ModRegistry {
public:
    bool SetTabActions(const std::string& mod_id, const std::string& tab, const CrimsonTabAction* actions, std::uint32_t count);
    // 设置模组按键提示：最多 CRIMSON_KEY_HINT_MAX_COUNT 项，count 为零清除
    // Set the mod's key hints: at most CRIMSON_KEY_HINT_MAX_COUNT entries and a zero count clears them
    bool SetModKeyHints(const std::string& mod_id, const CrimsonKeyHint* hints, std::uint32_t count);
    // 取该模组当前生效的按键提示；模组不存在或被禁用时返回空
    // 只有该模组自己的第三层页面打开时，宿主才把这些提示画进底部按键提示条
    // The mod's effective key hints; empty when the mod is missing or disabled
    // The host draws them in the bottom keyguide bar only while that mod's own third-level page is open
    std::vector<KeyHint> GetModKeyHints(const std::string& mod_id) const;
    bool SetTabManaged(const std::string& mod_id, const std::string& tab, bool managed);
    std::vector<TabAction> GetTabActions(const std::string& mod_id, const std::string& tab) const;
    bool ScrollTab(const std::string& mod_id, const std::string& tab, CrimsonTabScrollMode mode, float offset);
    bool GetTabScroll(const std::string& mod_id, const std::string& tab, CrimsonTabScrollState& state) const;
    void ResolveTabScroll(const std::string& mod_id, const std::string& tab, float height, float maximum,
                         std::uint64_t& identity, float& position, float& target);
    bool InvokeTabAction(const std::string& mod_id, const std::string& tab, const std::string& key);
    bool SetItemPresentation(const std::string& mod_id, const std::string& tab, const std::string& item, std::uint32_t flags);
    // 轮盘快捷菜单的隐藏/置顶标志，跨延迟加载与内容刷新保留。
    // Radial quick menu hide/pin flags, preserved across lazy loading and content refreshes.
    bool SetItemRadial(const std::string& mod_id, const std::string& tab, const std::string& item, std::uint32_t flags);
    // 轮盘条目配置与运行时状态更新，跨延迟加载与内容刷新保留。
    // Radial item options and runtime state updates, preserved across lazy loading and content refreshes.
    bool SetItemRadialOptions(const std::string& mod_id, const std::string& tab, const std::string& item, const CrimsonRadialItemOptions* options);
    bool SetItemRadialState(const std::string& mod_id, const std::string& tab, const std::string& item, const CrimsonRadialItemState* state);
    // 从轮盘或菜单触发绑定到指定设置项的热键监听。
    // Trigger hotkey listeners bound to the specified setting item from the radial wheel or menu.
    bool TriggerItemHotkey(const std::string& mod_id, const std::string& tab_key, const std::string& item_key);
    bool SetItemIcon(const std::string& mod_id, const std::string& tab, const std::string& item, const CrimsonItemIcon* icon,
                     CrimsonFunctionIcon function = CRIMSON_FUNCTION_ICON_NONE);
    // 图表数据保存在 ChartStore；仅当行高或图表存在性改变时增加版本。
    // Chart data lives in ChartStore; the revision increases only when the row height or chart presence changes.
    CrimsonToastHandle ShowToast(const std::string& mod_id, const CrimsonToast* toast);
    bool UpdateToast(const std::string& mod_id, CrimsonToastHandle handle, const CrimsonToast* toast);
    bool DismissToast(const std::string& mod_id, CrimsonToastHandle handle);
    void ClearToasts();
    bool CancelToast(const std::string& mod_id, CrimsonToastHandle handle);
    bool HasToastWork() const;
    ToastFrame GetToastFrame(uint64_t now);
    bool SetItemChart(const std::string& mod_id, const std::string& tab, const std::string& item, const CrimsonChart* chart);
    bool SetItemTooltip(const std::string& mod_id, const std::string& tab, const std::string& item, const char* utf8_text);
    int OverlayState(const std::string& mod_id, const std::string& layer_id) const;
    bool SetTableCellStyles(const std::string& mod_id, const std::string& tab_key,
        const std::string& item_key, const CrimsonTableCellStyle* styles, std::uint32_t count);
    // 获取全局单例
    // Get the global singleton
    static ModRegistry& Instance();
    bool PreviewGameControls() const noexcept { return m_gameControls.load(std::memory_order_acquire); }

    // 清空所有已注册模组与叠加层
    // Clear all registered mods and overlay layers
    void Clear();

    // 注册（或更新）一个模组
    // Register (or update) a mod
    bool RegisterMod(const CrimsonModRegistration* reg, std::uint64_t* owner = nullptr);
    // 按 mod_id 注销模组
    // Unregister a mod by mod_id
    bool UnregisterMod(const std::string& mod_id, std::uint64_t owner = 0);
    // 查询指定 mod_id 是否已注册
    // Return whether the given mod_id is currently registered
    bool HasMod(const std::string& mod_id) const { return FindSaveGate(mod_id) != nullptr; }

    // 按需懒加载接口（在 UI 打开/切换页签/切换语言时调用）
    // Lazy-loading interface (called when the UI opens, switches tabs or changes language)
    // 确保所有模组的列表信息已按指定语言加载
    // Ensure every mod's list info is loaded for the given language
    void EnsureModListInfoLoaded(const std::string& lang_code);
    // 确保指定模组的页签列表已加载
    // Ensure the given mod's tab list is loaded
    void EnsureModTabsLoaded(std::size_t mod_index, const std::string& lang_code);
    // 按稳定身份（mod_id + 注册代次）懒加载，避免锁外失效的下标查询到另一个模组。
    // Lazy-load by stable identity (mod_id + registration generation) so an index that went stale outside the lock cannot query another mod.
    void EnsureModTabsLoadedFor(const std::string& mod_id, std::uint64_t registration_id, const std::string& lang_code);
    // 确保指定页签的内容已加载
    // Ensure the given tab's content is loaded
    void EnsureTabContentLoaded(std::size_t mod_index, std::size_t tab_index, const std::string& lang_code);
    // 按稳定身份懒加载页签内容，原因同上。
    // Lazy-load tab content by stable identity, for the same reason as above.
    void EnsureTabContentLoadedFor(const std::string& mod_id, std::uint64_t registration_id, const std::string& tab_key, const std::string& lang_code);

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
    // 只拷贝列表元信息（ID、名称、版本、作者、说明），不拷贝页签内容，供模组列表重建使用。
    // Copy only list metadata (id, names, version, author, description) without tab content, for rebuilding the mod list.
    std::vector<RegisteredMod> GetModListSnapshot() const;
    // 加锁拷贝单个模组；下标越界时返回 false。
    // Copy a single mod under the lock; returns false when the index is out of range.
    bool GetModSnapshot(std::size_t mod_index, RegisteredMod& out) const;
    bool GetModSnapshot(const std::string& mod_id, std::size_t& mod_index, RegisteredMod& out) const;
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
                            const OwnedSettingValue& new_value,
                            const OptionLabels* expected_options = nullptr);

    // 交互（delta_direction: 0 激活/确认, -1 减少/上一项, +1 增加/下一项）
    // Interact with an item (delta_direction: 0 = activate/confirm, -1 = decrease/previous, +1 = increase/next)
    bool InteractWithItem(std::size_t mod_index,
                          std::size_t tab_index,
                          std::size_t section_index,
                          std::size_t item_index,
                          int delta_direction,
                          OwnedSettingValue* out_new_value = nullptr,
                          const char* expected_mod = nullptr, const char* expected_tab = nullptr, const char* expected_item = nullptr, bool embedded = false);

    // 触发设置项激活事件（F、Enter 或点击设置项）
    // Fire a setting-item activation event (F, Enter or clicking the item)
    bool NotifyItemActivated(std::size_t mod_index,
                             std::size_t tab_index,
                             std::size_t section_index,
                             std::size_t item_index,
                             const char* expected_mod = nullptr, const char* expected_tab = nullptr, const char* expected_item = nullptr);

    // 直接设置文本类设置项的值
    // Set a text-like item's value directly
    bool SetItemTextValue(std::size_t mod_index,
                          std::size_t tab_index,
                          std::size_t section_index,
                          std::size_t item_index,
                          const std::string& new_text,
                          const char* expected_mod = nullptr, const char* expected_tab = nullptr, const char* expected_item = nullptr, bool embedded = false);

    // 恢复默认（tab_index < 0 时恢复全部页签）
    // Reset to defaults (tab_index < 0 resets all tabs)
    bool ResetToDefaults(std::size_t mod_index, int tab_index = -1,
                         const char* expected_mod = nullptr, const char* expected_tab = nullptr);
    // 保存模组配置（触发保存回调）；auto_save 为真时改用 Toast 提示重启而非阻塞弹窗
    // Save the mod's config (fires the save callbacks); when auto_save is true, notify restart via Toast instead of a modal
    bool SaveMod(std::size_t mod_index, const char* expected_mod = nullptr, bool auto_save = false);
    static void ReportSaveFailure(void* user_data) noexcept;
    // 放弃未保存的修改
    // Discard unsaved changes
    bool DiscardModChanges(std::size_t mod_index, const char* expected_mod = nullptr);
    bool SetDiscardCallback(const std::string& mod_id, CrimsonModDiscardChangesFn callback, void* user_data);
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
    void RenderCustomRow(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, const CrimsonCustomRenderContext& ctx, void* drawingTarget = nullptr);
    // 自绘行输入分发
    // Custom row input dispatch
    bool DispatchCustomRowInput(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, const CrimsonCustomInputEvent& ev);

    // 第三层自定义页面生命周期
    // Third-level custom page lifecycle
    // 打开自定义页面
    // Open a custom page
    bool OpenCustomPage(const std::string& mod_id, const std::string& page_id, const CrimsonModCustomPageCallbacks* callbacks,
                        void* user_data, std::uint32_t flags = CRIMSON_PAGE_DEFAULT, std::shared_ptr<void> callback_data = {});
    // 关闭当前模组的自定义页面（若为空字符串则无条件关闭）
    // Close the current mod's custom page (unconditionally closed if mod_id is empty)
    bool CloseCustomPage(const std::string& mod_id = "");
    // 获取当前激活页面的快照
    // Get a snapshot of the currently active page
    ActiveCustomPage GetActiveCustomPage() const;
    // 若页面已激活但尚未进入，则调用其 on_enter
    // Call on_enter if the page is active but not yet entered
    void EnsureCustomPageEntered();
    void FlushCustomPageExits();
    // 渲染当前激活页面
    // Render the currently active page
    void RenderCustomPage(const CrimsonCustomRenderContext& ctx, void* drawingTarget = nullptr);
    // 向当前激活页面分发输入
    // Dispatch input to the currently active page
    static bool ConsumePreviewClick(const char* mod);
    bool DispatchCustomPageInput(const CrimsonCustomInputEvent& ev);
    // 为指定页签绑定或解除自绘页面（options 为空时解除）
    // Bind or unbind a custom page for a settings tab (pass nullptr to unbind)
    bool SetTabCustomPage(const std::string& mod_id, const std::string& tab_key, const CrimsonCustomPageOptions* options,
                          std::shared_ptr<void> callback_data = {});
    // 声明模组从列表打开时直接进入第三层完全自绘页面（options 为空时恢复默认两层）
    // Declare that opening the mod from the mod list enters a third-level custom page directly (pass nullptr to restore default)
    bool SetModCustomPage(const std::string& mod_id, const std::string& page_id, const CrimsonCustomPageOptions* options,
                          std::shared_ptr<void> callback_data = {});
    std::optional<RegisteredCustomPageBinding> GetTabCustomPage(const std::string& mod_id, const std::string& tab_key) const;
    std::optional<RegisteredCustomPageBinding> GetModCustomPage(const std::string& mod_id) const;
    // 从已保存的绑定打开第三层自绘页面（menuOpenForBack 控制 Esc 是否直接回到模组列表）
    // Open a third-level custom page from a stored binding (menuOpenForBack controls whether Esc returns straight to the mod list)
    bool OpenCustomPageFromBinding(const std::string& mod_id, const RegisteredCustomPageBinding& binding, bool return_to_game);
    // 按稳定键查找已注册设置项快照（供自绘页 draw_control 使用，必要时按需加载页签内容）
    // Look up a registered setting item snapshot by stable keys (used by custom-page draw_control, lazy-loading tab content when needed)
    bool FindRegisteredItem(const std::string& mod_id, const std::string& tab_key, const std::string& item_key, RegisteredItem& out_item,
                            std::size_t* out_mod_index = nullptr, std::size_t* out_tab_index = nullptr,
                            std::size_t* out_sec_index = nullptr, std::size_t* out_item_index = nullptr);

    // 屏幕上可见配置项快照（由 UI 布局在菜单打开时更新，菜单关闭时清空）
    // On-screen visible items snapshot (updated by the UI layout while the menu is open, cleared when closed)
    // 更新可见项快照
    // Update the visible-items snapshot
    void UpdateVisibleItemsSnapshot(const std::string& mod_id, std::vector<VisibleItemRecord> items);
    // 清空可见项快照
    // Clear the visible-items snapshot
    void ClearVisibleItemsSnapshot();
    // 查询可见项（写入 out_items，返回是否成功）；键指针在该模组注销前有效
    // Query visible items (fills out_items, returns success); key pointers stay valid until that mod unregisters
    bool GetVisibleItems(const std::string& mod_id, CrimsonVisibleItemInfo* out_items, std::uint32_t max_count, std::uint32_t* out_total_count) const;

    // 游戏叠加层（按 z_order 排序，Mod Menu 自身始终在最顶层）
    // Game overlay layers (sorted by z_order; the Mod Menu itself always stays on top)
    // 使用掩码原子新建或更新叠加层，空指针删除。
    // Atomically create or patch an overlay with a field mask; null removes it.
    bool SetOverlayLayer(const std::string& mod_id, const std::string& layer_id, const CrimsonOverlayLayer* layer,
                         std::shared_ptr<void> callback_data = {}, CrimsonPresentFn present = nullptr);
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
    bool SetPageTexture(const char* mod, std::shared_ptr<hook::StreamPreview> texture);
    bool SetCaptureExclusion(const char* mod, const char* layer, bool exclude);
    bool SetOverlayLayerEnabled(const std::string& mod_id, const std::string& layer_id, bool enabled);
    // 获取叠加层快照（已按 z_order 排序）
    // Get the overlay layer snapshot (sorted by z_order)
    std::vector<RegisteredOverlayLayer> GetOverlayLayersSnapshot() const;
    // 是否存在已启用的叠加层
    // Whether any overlay layer is enabled
    bool HasEnabledOverlayLayers() const;
    bool HasPresentLayers() const;
    void RenderPresentLayers(const CrimsonPresentFrame& frame);
    // 渲染所有已启用的叠加层
    // Render all enabled overlay layers
    void RenderOverlayLayers(const CrimsonOverlayRenderContext& ctx, void* drawingTarget = nullptr, void* excludedTarget = nullptr);

    // 把设置项当前值格式化为展示字符串
    // Format an item's current value into a display string
    static std::string FormatItemValue(const RegisteredItem& item);

    // 弹窗使用先进先出队列，独立于菜单和第三层页面。
    // Dialogs use a FIFO queue independent of the menu and third-level pages.
    CrimsonDialogHandle ShowDialog(const std::string& mod_id, const CrimsonDialogOptions& options);
    // 知识弹窗与消息弹窗共用队列、容量与结果分发，只在绘制与结果语义上不同。
    // Knowledge popups share the queue, capacity and result dispatch with message dialogs and differ only in drawing and result semantics.
    CrimsonDialogHandle ShowKnowledgePopup(const std::string& mod_id, const CrimsonKnowledgePopup& popup);
    bool CloseDialog(const std::string& mod_id, CrimsonDialogHandle handle);
    std::shared_ptr<const DialogRequest> GetActiveDialog() const;
    bool HasDialogWork() const;
    bool CompleteDialog(CrimsonDialogHandle handle, CrimsonDialogResult result);
    CrimsonDialogHandle ShowInputDialog(const std::string& mod_id, const CrimsonInputDialogOptions& options, bool multiline);
    bool CompleteInputDialog(CrimsonDialogHandle handle, CrimsonDialogResult result, const std::string& text);
    void DispatchDialogResults();
    void ClearDialogs();

    // 监听和模组生命周期共用串行边界；回调可安全更新或移除自身。
    // Listeners and mod lifetimes share a serialization boundary; callbacks can safely update or remove themselves.
    bool SetHotkeyListener(const std::string& mod_id, const std::string& id, const CrimsonHotkeyListener* listener);
    bool SetHotkeyEnabled(const std::string& mod_id, const std::string& id, bool enabled);
    bool HasHotkeyListeners() const;
    void DispatchHotkeys(HotkeyInputSnapshot input);

    // 模组启停：已注册模组返回生效状态，否则返回保存的选择；宿主自身不可禁用。
    // Mod enable state: registered mods report the effective state, others the stored choice; the host itself cannot be disabled.
    static bool CanDisableMod(const std::string& mod_id);
    bool IsModEnabled(const std::string& mod_id) const;
    // 玩家切换：保存选择；可运行时切换的模组立即生效并在锁外通知一次，需要重启的模组排队重启提示。
    // Player toggle: stores the choice; runtime-switchable mods apply it at once and are notified once outside locks, restart-only mods queue a restart notice.
    bool SetModEnabled(const std::string& mod_id, bool enabled);
    bool SetModEnabledListener(const std::string& mod_id, CrimsonModEnabledChangedFn fn, void* user_data, std::uint32_t flags);
    // 配置加载后排队应用保存的选择，由 Present 线程通知更早注册的模组。
    // Queue stored choices after configuration loads so the Present thread notifies earlier registrations.
    void ApplyStoredModEnabledStates();
    // Present 线程在输入与绘制前处理启动配置，回调始终留在该线程。
    // The Present thread applies startup configuration before input and rendering, keeping callbacks on that thread.
    void DispatchStoredModEnabledStates();

    // 记录当前显示的模组与页签，供宿主页面判断自身是否可见（渲染线程每帧更新一次）。
    // Record the displayed mod and tab so host pages can tell whether they are visible (the render thread updates it once per frame).
    void SetVisibleTab(std::string mod_id, std::string tab_key);
    // 查询指定页签当前是否显示；菜单未打开时一律返回 false。
    // Query whether the given tab is displayed; false whenever the menu is not open.
    bool IsTabVisible(const std::string& mod_id, const std::string& tab_key) const;

private:
    // 在持锁状态下查询模组是否被玩家禁用（未注册视为未禁用）。
    // Query under the lock whether the player disabled a mod (unregistered counts as not disabled).
    bool ModDisabledLocked(const std::string& mod_id) const;
    // 统一弹窗入队：两个队列总容量、句柄有效性与重启通知去重（含结果队列）都在这里检查。
    // Unified dialog enqueue: combined capacity of both queues, handle validity and restart-notice dedup (including the result queue) are all checked here.
    bool EnqueueDialogLocked(const std::shared_ptr<DialogRequest>& request);
    void QueueRestartNoticeLocked(const RegisteredMod& mod, std::shared_ptr<DialogRequest> notice);
    // 应用一次生效状态变化；返回是否实际变化。
    // Apply one effective-state change; returns whether it actually changed.
    bool ApplyModEnabled(const std::string& mod_id, bool enabled, bool player_toggle);
    void ResolveHotkeyItem(HotkeyListenerState& listener, std::unique_lock<std::recursive_mutex>& serial);
    // 移除的监听移入 released，调用方解锁后再释放，避免在宿主锁内卸载模块。
    // Removed listeners move into released; callers drop it after unlocking so modules never unload under host locks.
    void RemoveHotkeysLocked(const std::string* mod_id, std::vector<std::shared_ptr<void>>& released);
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
    void RemoveToastsLocked(const std::string* mod_id);
    std::deque<std::shared_ptr<ToastRequest>> m_toasts;
    CrimsonToastHandle m_nextToastHandle = 0, m_startedToast = 0;
    uint64_t m_toastStartedAt = 0, m_toastDismissedAt = 0, m_toastDismissElapsed = 0;
    bool m_toastDismissing = false;
    std::deque<std::shared_ptr<const DialogRequest>> m_dialogs;
    std::deque<DialogCompletion> m_dialog_results;
    CrimsonDialogHandle m_next_dialog = 1;
    // 已注册模组列表
    // Registered mod list
    std::shared_ptr<ModSaveGate> FindSaveGate(const std::string& mod_id) const;
    std::vector<RegisteredMod>          m_mods;
    bool m_storedEnableStatesPending = false;
    std::uint64_t m_nextLoadRevision = 0;
    std::uint64_t m_nextScrollIdentity = 0, m_visibleScrollIdentity = 0;
    // 修订版本号，从 1 开始，每次结构性变更后递增
    // Revision counter, starts at 1 and increments on structure or value changes
    std::uint64_t                       m_revision = 1;
    // 当前激活的自定义页面
    // Currently active custom page
    std::atomic<bool>                   m_gameControls{false};
    ActiveCustomPage                    m_custom_page;
    // 模组入口与页签级自绘页面绑定（按 mod_id 索引，跨刷新与语言切换保留）
    // Mod-entry and tab-level custom page bindings (indexed by mod_id, preserved across refreshes and language changes)
    std::unordered_map<std::string, RegisteredCustomPageBinding> m_mod_custom_pages;
    std::unordered_map<std::string, std::unordered_map<std::string, RegisteredCustomPageBinding>> m_tab_custom_pages;
    // 当前显示的模组与页签，由渲染线程每帧写入，供宿主诊断页按可见性采样。
    // Displayed mod and tab, written once per frame by the render thread so host pages can sample only while visible.
    std::string                         m_visible_mod_id;
    std::string                         m_visible_tab_key;
    // 已结束的自定义页面，等待窗口线程完成退出回调。
    // Custom pages that have closed and are waiting for the window thread to finish their exit callbacks.
    std::vector<ActiveCustomPage>        m_pending_page_exits;
    std::uint32_t                       m_custom_page_thread = 0;
    // 可见项快照对应的模组 ID
    // Mod ID the visible-items snapshot belongs to
    std::string                         m_visible_items_mod_id;
    // 当前屏幕上可见的配置项
    // Setting items currently visible on screen
    std::vector<VisibleItemRecord>      m_visible_items;
    // 按模组驻留的可见项键字符串；只增不删直到该模组注销，使返回给 Mod 的指针跨帧有效
    // Per-mod interned visible-item key strings; only grown until that mod unregisters, so pointers handed to mods stay valid across frames
    mutable std::unordered_map<std::string, std::unordered_set<std::string>> m_visible_key_pool;
    // 已注册的叠加层列表
    // Registered overlay layers
    std::vector<RegisteredOverlayLayer> m_overlay_layers;
    // RenderPresentLayers 快照缓存：m_revision 覆盖图层表与模组启停的全部变更（注册/注销/排序/启用、
    // ApplyModEnabled、RegisterMod、UnregisterMod、Clear 均会递增），修订未变时直接复用已排序快照，
    // 每帧只需一次锁内 shared_ptr 拷贝，不再全量拷贝+稳定排序。快照同时携带每层“模组被禁用”标记
    // （重建时在锁内求值），使逐帧过滤无需再持锁访问 m_mods；shared_ptr 保证锁外迭代期间并发重建安全。
    // RenderPresentLayers snapshot cache: m_revision covers every layer-table and mod-enable change
    // (register/unregister/order/enable, ApplyModEnabled, RegisterMod, UnregisterMod, Clear all bump it), so an
    // unchanged revision reuses the sorted snapshot and each frame costs one under-lock shared_ptr copy instead
    // of a full copy + stable sort. The snapshot also carries each layer's "mod disabled" flag (evaluated under
    // the lock at rebuild), so per-frame filtering never touches m_mods under lock; shared_ptr keeps out-of-lock
    // iteration safe across concurrent rebuilds.
    struct PresentLayerSnapshotEntry {
        RegisteredOverlayLayer layer;
        bool mod_disabled = false;
    };
    using LayerSnapshot = std::shared_ptr<const std::vector<PresentLayerSnapshotEntry>>;
    LayerSnapshot AcquireLayerSnapshot();
    LayerSnapshot m_presentLayersSnapshot;
    std::uint64_t m_presentLayersSnapshotRevision = 0;
};

} // namespace cmm
