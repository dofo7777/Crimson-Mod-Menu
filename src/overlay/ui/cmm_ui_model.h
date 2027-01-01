#pragma once

#include "../cmm_overlay_assets.h"
#include "cmm_text_editor.h"
#include "cmm_text_scroll.h"
#include "cmm_ui_native_motion.h"
#include "cmm_ui_font_preview.h"
#include "../cmm_system_fonts.h"
#include "cmm_external_text_editor.h"
#include "cmm_ui_tooltip.h"
#include "../cmm_overlay_input.h"
#include "../../mod_discovery/cmm_registry.h"
#include "../../mod_discovery/cmm_charts.h"
#include "../../core/cmm_file_browser.h"

#include "rendering/cmm_gfx.h"
#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>
#include <wrl/client.h>

// 本文件：UiModel 视图状态模型与显示数据声明 —— 行/页签/按键提示快照、焦点滚动、文本编辑光标选区、IME 与动画状态
// This file: declares the UiModel view-state model and display data — row/tab/keyguide snapshots, focus & scrolling, text caret/selection, IME and animation state.

namespace cmm::ui {

// 与游戏原生 SettingsView 对齐的行类型
// Row kinds aligned with the game's native SettingsView
enum class RowKind : std::uint8_t {
    // 模组头部
    // Mod header
    ModHeader = 0,
    // 分节标题（不可聚焦）
    // Section title (not focusable)
    Section,
    // 开关
    // Toggle switch
    Toggle,
    // 滑块
    // Slider
    Slider,
    // 数字输入
    // Numeric input
    Number,
    // 下拉选择
    // Dropdown
    Dropdown,
    // 枚举按钮（左右切换）
    // Enum button (left/right cycle)
    EnumButton,
    // 普通按钮
    // Plain button
    Button,
    // 键盘绑定
    // Keyboard binding
    Keybind,
    // 手柄绑定
    // Gamepad binding
    GamepadBind,
    // 单行文本
    // Single-line text
    Text,
    // 日期
    // Date
    Date,
    // 时间
    // Time
    Time,
    // 颜色头部（可展开）
    // Color header (expandable)
    ColorHeader,
    // 颜色单通道（R/G/B/A）
    // Single color channel (R/G/B/A)
    ColorChannel,
    // 颜色十六进制编辑
    // Hex color editor
    ColorHex,
    // 长文本（不可聚焦）
    // Long text (not focusable)
    LongText,
    // 自定义行
    // Custom row
    CustomRow,
    // 空设置行（整行可点击，无右侧控件）
    // Empty setting row (entire row clickable, no right-side control)
    EmptyRow,
    // 原生排序项（支持上下移动排序与开关启用）
    // Native reorder item (supports moving up/down in order and toggle switch)
    ReorderItem,
    // 多选/复选组头部（可展开）
    // Multi-select / checkbox group header (expandable)
    MultiSelectHeader,
    // 多选/复选组单个子选项
    // Single option inside an expanded multi-select / checkbox group
    MultiSelectOption,
    // 范围双滑块（min ~ max 双游标）
    // Dual-thumb range slider (min ~ max interval)
    RangeSlider,
    // 只读进度条（支持自定义填充文本与语义色调）
    // Read-only progress bar (supports custom fill text and semantic tone)
    ProgressBar,
    // 只读状态徽章（绿/黄/红/中性状态指示）
    // Read-only status badge (green/yellow/red/neutral status indicator)
    StatusBadge,
    // 结构化表格控件
    // Structured table control
    Table,
    // 文件浏览 / 文件夹选择 / 文件保存控件
    // File browse / folder select / file save control
    FilePath
};

// [GameCSS] settingsview.css:64 .setting-button-item-name 的 25px 留白与 15px 间隔、templatecommon.css:364 的 27px 图标供文件行及模组行共用。
// [GameCSS] settingsview.css:64 .setting-button-item-name provides 25px inset and 15px spacing; templatecommon.css:364 supplies the shared 27px file and mod row icon.
namespace RowIconLayout {
    constexpr float kInset = 25.0f;
    constexpr float kSize = 27.0f;
    constexpr float kGap = 15.0f;
    constexpr float kTextInset = kInset + kSize + kGap;
}

// 单行显示数据（含命中区，坐标基于 1920x1080 设计坐标系）
// One display row (including hit-test rects, in 1920x1080 design coordinates)
struct DisplayRow {
    bool embedded = false;
    RowKind        kind = RowKind::Button;
    std::string    mod_id;
    std::size_t    mod_index = 0;
    std::size_t    tab_index = 0;
    std::size_t    sec_index = 0;
    std::size_t    item_index = 0;
    // 分区行的稳定身份键：折叠激活时按键重新定位，任一身份不匹配就拒绝操作，旧下标不得落到其他分区
    // Stable identity keys for section rows: collapse activation re-locates by key and rejects on any
    // identity mismatch, so a stale index never lands on another section
    std::string    tab_key;
    std::string    section_key;
    // ColorChannel 分量下标：0=R, 1=G, 2=B, 3=A
    // ColorChannel component index: 0=R, 1=G, 2=B, 3=A
    std::uint8_t   sub_index = 0;

    std::string    title_utf8;
    std::string    desc_utf8;
    std::string    subtitle_utf8;
    RegisteredItem item;
    // 图标位图只在可见行首次绘制或目标重建后上传；不可变像素随行快照保留。
    // Upload icon bitmaps only on first visible draw or target recreation; immutable pixels stay alive with the row snapshot.
    mutable Microsoft::WRL::ComPtr<gfx::Bitmap> icon_bitmap;
    mutable gfx::Surface* icon_target = nullptr;
    mutable std::shared_ptr<const ItemIcon> icon_bitmap_source;
    // 长文本行附加的图表；数据由 ChartStore 持有，推送采样无需重建行快照。
    // Chart attached to a long-text row; ChartStore owns the data, so pushed samples need no row-snapshot rebuild.
    std::shared_ptr<const ChartEntry> chart;
    bool           is_modified = false;
    // 模组列表行：被玩家禁用（变暗并显示徽章）与启停选择待重启生效
    // Mod list rows: disabled by the player (dimmed with a badge) and an enable choice pending a restart
    bool           mod_disabled = false;
    bool           mod_restart_pending = false;
    bool           expanded = false;
    // 分组行是否允许折叠（允许折叠时该行可聚焦、可点击切换展开/收起）
    // Whether this section row is collapsible (focusable and clickable to toggle collapse/expand)
    bool           collapsible = false;
    // 文本项是否启用多行编辑/展示
    // Whether the text item supports multiline editing/display
    bool           is_multiline_text = false;
    // 是否已精确计算过真实排版高度（避免每帧重复创建排版导致卡顿）
    // Whether true layout height has been computed (prevents frame hitches from recreating the layout every frame)
    bool           height_computed = false;
    // 长正文缓存排版与编码结果；内容及字体变化时重新测量。
    // Cache long-body layout and decoded text; remeasure when content or fonts change.
    std::wstring long_text;
    Microsoft::WRL::ComPtr<gfx::TextLayoutView> long_layout;
    std::uint64_t long_format_revision = 0;
    float          row_height = 53.0f;
    float presentation_title_height = 0;

    // [GameCSS] settingsview.css:33,64：缓存自动行高和累计位置，视口外数据参与滚动但不绘制。
    // [GameCSS] settingsview.css:33,64: cache automatic row heights and offsets; offscreen data contributes to scrolling without drawing.
    std::vector<float> table_heights;
    std::vector<float> table_offsets;
    std::vector<std::uint8_t> table_measured;
    std::size_t table_next_measure = 0;
    float table_width = 0;
    std::uint64_t table_format_revision = 0;

    // 1920x1080 设计坐标系命中区
    // Hit-test rects in the 1920x1080 design coordinate system
    gfx::Rect    bounds{0, 0, 0, 0};
    gfx::Rect    controlBounds{0, 0, 0, 0};
    gfx::Rect    leftArrowBounds{0, 0, 0, 0};
    gfx::Rect    rightArrowBounds{0, 0, 0, 0};
    gfx::Rect    sliderTrackBounds{0, 0, 0, 0};
    gfx::Rect    inlineBtnBounds{0, 0, 0, 0};
    // 排序项控件专用命中区与次序参数
    // Hit-test rects and order parameters specific to ReorderItem controls
    gfx::Rect    upArrowBounds{0, 0, 0, 0};
    gfx::Rect    downArrowBounds{0, 0, 0, 0};
    gfx::Rect    toggleBounds{0, 0, 0, 0};
    int            order_index = 0;
    int            order_total = 0;

    // [GameCSS] settingsview.css:64、templatecommon.css:364：图标宽度与间距共用；无图标时仅显式开启的普通行保留空位。
    // [GameCSS] settingsview.css:64, templatecommon.css:364: share icon sizing and spacing; only explicitly opted-in ordinary rows reserve empty slots.
    bool HasLeadingIconSlot() const noexcept {
        return (item.icon ||
            (item.presentation & CRIMSON_PRESENTATION_RESERVE_ICON_SPACE)) && kind != RowKind::Section && kind != RowKind::LongText &&
            kind != RowKind::CustomRow && kind != RowKind::Table && kind != RowKind::ColorChannel &&
            kind != RowKind::ColorHex && kind != RowKind::MultiSelectOption && kind != RowKind::ReorderItem;
    }

    bool HasLeadingIcon() const noexcept {
        return HasLeadingIconSlot() && item.icon;
    }

    // 测量和绘制共用文字起点，避免空图标行的换行宽度与实际显示不一致。
    float TitleTextInset() const noexcept {
        return HasLeadingIconSlot() ? RowIconLayout::kTextInset : RowIconLayout::kInset;
    }

    // [GameHTML] settingsview.html:261 的列表焦点跳过普通分组；纯展示自绘行按模组声明同样跳过。
    // [GameHTML] settingsview.html:261 list focus skips plain sections; mod-declared display-only custom rows are skipped as well.
    bool IsFocusable() const noexcept {
        return (kind != RowKind::Section || collapsible) &&
            (kind != RowKind::CustomRow || !item.read_only);
    }
};

// 顶部二级页签项
// Top secondary tab item
struct TabItem {
    std::string  mod_id;
    std::string  tab_key;
    std::string  display_title;
    std::size_t  tab_index = 0;
    gfx::Rect  bounds{0, 0, 0, 0};
};

// 底部按键提示的附加图标（用于多键组合提示）
// Extra icon entry for a multi-key footer hint
struct KeyguideIcon {
    AtlasId   atlas = AtlasId::Keyguide01;
    gfx::Rect src{0, 0, 0, 0};
};

// 底部按键提示按钮（图标 + 文本标签 + 对应动作）
// Bottom keyguide button (icon + text label + bound action)
struct KeyguideButton {
    AtlasId       iconAtlas = AtlasId::Keyguide01;
    gfx::Rect   iconSrc{0, 0, 0, 0};
    std::wstring  label;
    OverlayAction action = OverlayAction::None;
    gfx::Rect   bounds{0, 0, 0, 0};
    // [GameHTML] keyguide.thtml:53-54：背景与顺时针进度位于图标之前。
    // [GameHTML] keyguide.thtml:53-54: the background and clockwise progress precede the icon.
    std::uint64_t holdMs = 0;
    float holdProgress = 0;
    bool holding = false;
    bool iconOnRight = false;
    // [GameHTML] keyguide.thtml:567,581-591：快速轮盘使用原生气泡提示，底栏组件保持原样。
    // [GameHTML] keyguide.thtml:567,581-591: the quick wheel uses the native bubble prompt while footer components remain unchanged.
    bool radialCompact = false;
    std::string tab_action;
    std::uint32_t keyboard_vk = 0, gamepad_button = 0;
    std::vector<KeyguideIcon> extraIcons;
};

// [GameCSS] templatecommon.css:479-492 .keyguide-disable-icon.cpp-checked 按下时固定图标位置，换页后继续播放 0.25 秒。
// [GameCSS] templatecommon.css:479-492 .keyguide-disable-icon.cpp-checked keeps the pressed icon position for its 0.25 s effect across page changes.
struct KeyguidePress {
    gfx::Rect icon{};
    SpriteId sprite{};
    ULONGLONG tick = 0;
};

// 字符串编码与 UTF-8 光标移动工具
// String encoding and UTF-8 cursor-movement utilities
std::wstring Utf8ToWide(const std::string& u8);
std::string  WideToUtf8(const wchar_t* wstr);

// 删除字符串末尾一个 UTF-8 字符
void         PopBackUtf8(std::string& s);
// 找到 pos 之前最近的 UTF-8 边界
// Find the nearest UTF-8 boundary before pos
std::size_t  PrevUtf8Boundary(const std::string& s, std::size_t pos) noexcept;
// 找到 pos 之后最近的 UTF-8 边界
// Find the nearest UTF-8 boundary after pos
std::size_t  NextUtf8Boundary(const std::string& s, std::size_t pos) noexcept;
// 解析十六进制颜色文本（如 #RRGGBBAA）
// Parse a hex color string (e.g. #RRGGBBAA)
bool         ParseHexColor(const std::string& text, CrimsonColorRGBA& out, bool rgbOnly);
// 将内部按键绑定串格式化为展示文本
// Format an internal keybind string for display
wchar_t KeyboardPunctuationLegend(unsigned vk);
std::string  FormatKeybindDisplay(const std::string& raw, bool gamepad = false);
// 将注册项当前值格式化为展示文本
// Format a registered item's current value for display
std::string  FormatItemValueText(const RegisteredItem& item);
// 按语言取本地化标签（依次回退 zhCn -> zhTw -> eng）
// Pick a localized label by language (falls back zhCn -> zhTw -> eng)
std::string  LocalizedLabel(const std::string& lang, const char* zhCn, const char* zhTw, const char* eng);
// 点是否落在矩形内
// Whether a point lies inside a rect
bool         PointInRect(float px, float py, const gfx::Rect& r) noexcept;

// 保存提示弹窗关闭后的去向
// Where to go after the save prompt closes
enum class SavePromptExitTarget : std::uint8_t {
    // 返回模组列表
    // Return to the mod list
    ReturnToModList = 0,
    // 关闭菜单
    // Close the menu
    CloseMenu
};

// 虚拟键盘按键类型（普通字符或功能键）
// Virtual keyboard key kind (character or special action key)
enum class VirtualKeyKind : std::uint8_t {
    Char = 0,
    Shift,
    Space,
    Backspace,
    Clear,
    Newline,
    Confirm,
    Cancel,
    SelectAll,
    Copy,
    Cut,
    Paste,
    Undo,
    Redo,
    Symbols,
    Tab,
    Control,
    MoveLeft,
    MoveRight,
    ToggleIme,
    InputMethod,
    PreviousInputMethodPage,
    NextInputMethodPage,
    Candidate,
    PreviousCandidatePage,
    NextCandidatePage
};

// 虚拟键盘单个按键单元格
// Single key cell on the virtual keyboard
struct VirtualKeyCell {
    VirtualKeyKind kind = VirtualKeyKind::Char;
    std::string    insertText;
    std::wstring   label;
    int            row = 0;
    float          col = 0;
    float          colSpan = 1;
    std::string    alternateText;
    std::uint32_t candidateIndex = 0;
    gfx::Rect    bounds{0, 0, 0, 0};
};

// 手柄可用虚拟键盘状态（文本 / 数值 / 十六进制颜色自动切换布局）
// Gamepad-accessible virtual keyboard state (auto-switches layout for text / numeric / hex color)
struct VirtualKeyboardState {
    bool                        active = false;
    bool                        shiftOn = false;
    bool                        symbolsOn = false;
    bool                        controlOn = false;
    bool                        candidatesVisible = false;
    bool                        choosingInputMethod = false;
    int                         inputMethodPage = 0;
    int                         pressedKey = -1;
    ULONGLONG                   pressedTick = 0;
    int                         selectedRow = 0;
    int                         selectedCol = 1;
    int                         rowCount = 0;
    gfx::Rect                 panelBounds{0, 0, 0, 0};
    gfx::Rect                 previewBounds{0, 0, 0, 0};
    std::vector<VirtualKeyCell> keys;
};

// 虚拟手柄测试面板的模拟按钮类型
// Simulated button kind for the virtual gamepad test panel
enum class VirtualPadButtonId : std::uint8_t {
    Up = 0,
    Down,
    Left,
    Right,
    A,
    B,
    X,
    Y,
    LT,
    RT,
    Start,
    View,
    LB,
    RB,
    LS,
    RS,
    LeftStickUp,
    LeftStickDown,
    LeftStickLeft,
    LeftStickRight,
    RightStickUp,
    RightStickDown,
    RightStickLeft,
    RightStickRight,
    Touchpad
};

// 虚拟手柄测试面板单个按钮
// Single button on the virtual gamepad test panel
struct VirtualPadButton {
    VirtualPadButtonId id = VirtualPadButtonId::A;
    unsigned           padIconBit = 12;
    gfx::Rect        bounds{0, 0, 0, 0};
    short leftX = 0, leftY = 0, rightX = 0, rightY = 0;
};

// 虚拟手柄测试叠加层状态
// Virtual gamepad test overlay state
struct VirtualGamepadState {
    bool                          active = false;
    gfx::Rect                   panelBounds{0, 0, 0, 0};
    std::vector<VirtualPadButton> buttons;
};

// 保存提示模态框状态
// Save-prompt modal state
// [GameHTML] modalmessage.thtml:34-60：所有确认弹窗共用按键组、焦点及长按状态。
// [GameHTML] modalmessage.thtml:34-60: all confirmation modals share action buttons, focus and hold state.
struct ModalActionBar {
    int selectedButton = 0;
    // [GameCSS] templatecommon.css:2857 .modal-message-text-area：默认正文宽 600px，单行保存通知由布局按文字宽度扩展。
    // [GameCSS] templatecommon.css:2857 .modal-message-text-area: default body width is 600px; layout expands single-line save notices to their measured text width.
    float messageWidth = 600.0f;
    // [GameHTML] keyguide.thtml:50 .keyguide-hover：鼠标悬停与方向键焦点分开，移出后不残留选中高光。
    // [GameHTML] keyguide.thtml:50 .keyguide-hover: separate pointer hover from navigation focus so leaving a button clears its highlight.
    bool keyboardFocus = true;
    int pendingChoice = -1;
    gfx::Rect buttonBounds[3]{};
    std::vector<KeyguideButton> keyguides;
    HoldGesture holds[3]{};
};

// [GameHTML] knowledgepanel2.html:386-424 #KnowledgeInfo：知识弹窗的分区几何，图片、标题牌与描述牌各自独立。
// [GameHTML] knowledgepanel2.html:386-424 #KnowledgeInfo: geometry of the knowledge popup, with separate image, title plaque and description plaque.
struct KnowledgePanelLayout {
    gfx::Rect panel{0, 0, 0, 0};
    gfx::Rect image{0, 0, 0, 0};
    // [GameCSS] knowledgepanel2.css:163 .knowledge-info-image-ink-bg left: 45px：水墨底的 330px 方框。
    // [GameCSS] knowledgepanel2.css:163 .knowledge-info-image-ink-bg left: 45px: the 330px ink plate box.
    gfx::Rect imageBox{0, 0, 0, 0};
    gfx::Rect category{0, 0, 0, 0};
    gfx::Rect title{0, 0, 0, 0};
    gfx::Rect description{0, 0, 0, 0};
    gfx::Rect descriptionText{0, 0, 0, 0};
    // 图片按自身比例居中放进 330px 方框，方框位置由 CSS 固定。
    // The image keeps its own aspect inside a centered 330px box whose position comes from CSS.
    bool hasImage = false;
};

struct SavePromptModal : ModalActionBar {
    bool saveFailed = false;
    bool hostSavePending = false;
    bool                 active = false;
    SavePromptExitTarget exitTarget = SavePromptExitTarget::ReturnToModList;
    // 选中的按钮：0 = Save, 1 = Discard, 2 = Cancel
    // Selected button: 0 = Save, 1 = Discard, 2 = Cancel
    gfx::Rect          panelBounds{0, 0, 0, 0};
};

// 多行文本编辑模态框状态（点击单行 "..." 预览行弹出）
// Multiline text editor modal state (opened when activating a single-line "..." preview row)
// [GameHTML] keyguide.thtml:530、modalmessage.thtml:207：编辑与文件操作复用半秒确认及单次提交状态。
// [GameHTML] keyguide.thtml:530, modalmessage.thtml:207: editor and file actions share half-second confirmation and once-per-press state.
struct ProtectedConfirmation {
    KeyguideButton button;
    HoldGesture hold;
    bool requested = false;
    bool approved = false;
    std::string scope;
};

struct MultilineEditModal {
    ProtectedConfirmation confirmation;
    KeyguideButton cancelButton;
    bool        active = false;
    std::string title_utf8;
    gfx::Rect panelBounds{0, 0, 0, 0};
    gfx::Rect editorBounds{0, 0, 0, 0};
    gfx::Rect confirmBtnBounds{0, 0, 0, 0};
    gfx::Rect cancelBtnBounds{0, 0, 0, 0};
};

// 通用确认弹窗目的类型（按钮确认或文件覆盖确认）
// Purpose of the generic confirmation modal (button confirmation or file overwrite confirmation)
enum class ConfirmModalPurpose : std::uint8_t {
    ButtonAction = 0,
    FileOverwrite
};

// 通用游戏原生风格确认弹窗状态（用于按钮确认属性与文件保存覆盖确认）
// Reusable game-native confirmation modal state (used by button confirm property and file-save overwrite prompt)
struct ConfirmModalState : ModalActionBar {
    bool                active = false;
    ConfirmModalPurpose purpose = ConfirmModalPurpose::ButtonAction;
    std::string         title_utf8;
    std::string         message_utf8;
    std::string         yes_text_utf8;
    std::string         no_text_utf8;
    // 选中的按钮：0 = Yes, 1 = No
    // Selected button: 0 = Yes, 1 = No
    // 目标行坐标（用于按钮确认后执行对应回调）
    // Target row indices (used to fire button callbacks on confirmation)
    std::size_t         mod_index = 0;
    std::size_t         tab_index = 0;
    std::size_t         sec_index = 0;
    std::size_t         item_index = 0;
    // 目标稳定身份：确认时按键重新定位，目标消失或类型改变则取消
    // Target stable identity: re-resolved by key on confirm; cancelled when the target vanished or changed type
    std::string         mod_id;
    std::string         tab_key;
    std::string         item_key;
    CrimsonControlType  control_type = CRIMSON_CONTROL_BUTTON;
    // 待覆盖保存的完整文件路径（FileOverwrite 模式使用）
    // Pending full file path to overwrite (used in FileOverwrite mode)
    std::string         pendingFilePath;
    gfx::Rect         panelBounds{0, 0, 0, 0};
};

// 文件浏览器单条目录/文件项
// Single directory or file entry in the game-native file browser
struct FileBrowserEntry {
    std::string name_utf8;
    std::string full_path_utf8;
    bool        is_dir = false;
    bool        is_parent = false;
    gfx::Rect bounds{0, 0, 0, 0};
};

// 游戏设置风格全屏文件浏览 / 文件夹选择 / 文件保存状态（支持平滑滚动与原生可拖拽滚动条）
// Full-screen game-settings-styled file browser / folder picker / save state (supports smooth scroll and native draggable scrollbar)
struct FileBrowserModal {
    // 每个请求独立拥有结果；切换目录或关闭时丢弃句柄，不等待旧系统调用。
    // Each request owns its result; navigation or closure drops the handle without waiting for old system calls.
    std::optional<FileBrowserRequest> ioRequest;
    BackgroundTask<FileBrowserResult> ioTask;
    // 筛选结果仅保存原始下标。可见行按需计算，选项文字与注册表快照共享。
    // Filter results are original indices. Visible rows borrow text from the immutable registry snapshot.
    OptionLabels dropdown;
    std::vector<std::uint32_t> matches;
    std::uint32_t currentOption = 0;
    std::string optionQuery;
    bool IsDropdown() const { return !dropdown.empty(); }
    bool UsesSearch() const { return fontPicker || IsDropdown(); }
    std::size_t EntryCount() const { return IsDropdown() ? matches.size() : entries.size(); }
    const std::string& EntryName(std::size_t index) const {
        return IsDropdown() ? dropdown[matches[index]] : entries[index].name_utf8;
    }
    void FilterOptions(const std::string& query);
    std::pair<std::size_t, std::size_t> VisibleRange() const;
    gfx::Rect EntryBounds(std::size_t index) const;

    bool fontPicker = false;
    bool allowGameFont = false;
    std::string fontSearch;
    // [GameCSS] cdcommon_font.css:10 .font-text-main：后台缓存完整预览，界面只绘制完成的像素。
    // [GameCSS] cdcommon_font.css:10 .font-text-main: cache complete previews in the background; the UI only draws finished pixels.
    mutable FontPreviewState fontPreview;
    BackgroundTask<SystemFontCatalog> fontCatalog;
    bool fontCatalogApplied = false;
    ProtectedConfirmation confirmation;
    bool                          active = false;
    KeyguideButton cancelButton;
    std::uint8_t                  mode = CRIMSON_FILE_OPEN;
    bool                          confirmOverwrite = true;
    std::string                   title_utf8;
    std::string                   filter_utf8;
    std::string                   currentDir;
    bool                          canGoParent = false;
    std::string                   fileNameBuffer;
    bool                          editingFileName = false;
    bool                          editingPath = false;
    std::size_t                   targetModIndex = 0;
    std::size_t                   targetTabIndex = 0;
    std::size_t                   targetSecIndex = 0;
    std::size_t                   targetItemIndex = 0;
    // 目标稳定身份：提交路径时按键重新定位，目标消失或类型改变则关闭浏览器
    // Target stable identity: re-resolved by key on commit; the browser closes when the target vanished or changed type
    std::string                   targetModId;
    std::string                   targetTabKey;
    std::string                   targetItemKey;
    CrimsonControlType            targetControlType = CRIMSON_CONTROL_FILE_PATH;
    std::vector<std::string>      drives;
    std::size_t                   currentDriveIndex = 0;
    bool                          driveMenuOpen = false;
    ModalActionBar                driveActions;
    std::size_t                   highlightedDrive = 0;
    std::size_t                   driveFirstVisible = 0;
    std::vector<gfx::Rect>        driveOptionBounds;
    std::string                   error_utf8;
    std::vector<FileBrowserEntry> entries;
    std::size_t                   selectedEntry = 0;
    float                         scrollOffset = 0.0f;
    float                         targetScrollOffset = 0.0f;
    bool                          isDraggingScrollbar = false;
    float                         scrollbarDragAnchorY = 0.0f;
    float                         scrollbarDragStartOffset = 0.0f;
    gfx::Rect                   panelBounds{0, 0, 0, 0};
    gfx::Rect                   driveMenuBounds{0, 0, 0, 0};
    gfx::Rect                   driveListBounds{0, 0, 0, 0};
    gfx::Rect                   upBtnBounds{0, 0, 0, 0};
    gfx::Rect                   pathBounds{0, 0, 0, 0};
    gfx::Rect                   pathTextBounds{0, 0, 0, 0};
    gfx::Rect                   listBounds{0, 0, 0, 0};
    gfx::Rect                   scrollbarTrackBounds{0, 0, 0, 0};
    gfx::Rect                   scrollbarThumbBounds{0, 0, 0, 0};
    gfx::Rect                   fileNameBounds{0, 0, 0, 0};
    gfx::Rect                   fileNameTextBounds{0, 0, 0, 0};
    gfx::Rect                   confirmBtnBounds{0, 0, 0, 0};
    gfx::Rect                   cancelBtnBounds{0, 0, 0, 0};
};

// 搜索弹窗单条匹配结果（支持一键跳转到对应模组或对应页签的设置项）
// Single match result inside the search modal (supports jumping directly to the matching mod or tab/item)
struct SearchResultEntry {
    std::string title_utf8;
    std::string subtitle_utf8;
    std::string mod_id;
    std::size_t mod_index = 0;
    std::size_t tab_index = 0;
    std::string item_key;
    gfx::Rect bounds{0, 0, 0, 0};
};

// 居中弹窗式设置搜索状态（替代顶部嵌入栏，彻底避免与页签栏冲突）
// Centered spotlight-style search modal state (replaces top bar, completely eliminating tabbar overlap)
struct SearchBarState {
    ModalActionBar actions;
    bool                           active = false;
    bool                           editing = false;
    std::string                    query;
    std::vector<SearchResultEntry> results;
    std::size_t                    selectedResult = 0;
    float                          scrollOffset = 0.0f;
    gfx::Rect                    panelBounds{0, 0, 0, 0};
    gfx::Rect                    barBounds{0, 0, 0, 0};
    gfx::Rect                    listBounds{0, 0, 0, 0};
    // [GameCSS] cdcommon.css:86-92 .builtin_editbox：搜索扩展沿用现有内边距；按用户要求去掉清空图标预留，绘制与选区共用文本区域。
    // [GameCSS] cdcommon.css:86-92 .builtin_editbox: the search extension retains its padding; remove clear-icon space as requested and share text bounds with selection.
    gfx::Rect TextBounds() const { return {barBounds.left+14,barBounds.top+2,barBounds.right-12,barBounds.bottom-2}; }
};

// UI 状态模型：维护两级导航、行/页签快照、焦点、滚动、展开状态、文本光标/选区与状态提示
// UI state model: maintains two-level navigation, row/tab snapshots, focus, scrolling, expanded state, text caret/selection and the status banner
struct UiModel {
    // 两级导航状态
    // Two-level navigation state
    bool                            inDetail = false;
    // 从轮盘进入的添加模式沿用完整菜单导航，控件只用于选择快捷入口。
    // Add mode entered from the wheel uses full-menu navigation and controls only select shortcuts.
    bool                            radialSelection = false;
    bool                            hostControlsPage = false;
    std::string                     activeModId;
    std::string                     activeModName;
    std::string                     activeModVersion;
    std::size_t                     activeModIndex = 0;
    std::size_t                     activeTabIndex = 0;
    std::size_t                     savedListIndex = 0;
    std::size_t                     selectedRowIndex = 0;
    // 已展开的颜色项集合（key 为 mod:tab:item）
    // Expanded color items (keyed by mod:tab:item)
    std::unordered_set<std::string> expandedColors;
    // 已展开的多选复选组集合（key 为 mod:item）
    // Expanded multi-select checkbox groups (keyed by mod:item)
    std::unordered_set<std::string> expandedMultiSelects;
    // 可折叠分组的当前折叠状态覆盖表（key 为 mod:tab:section，存在即表示已切换过默认状态）
    // Toggle-override map for collapsible sections (keyed by mod:tab:section; presence flips default_collapsed)
    std::unordered_set<std::string> toggledSections;
    // 范围双滑块当前激活的游标：0 = 下界 (min)，1 = 上界 (max)
    // Active thumb index for dual-thumb range slider: 0 = low (min), 1 = high (max)
    std::uint8_t                    activeRangeThumb = 0;
    // 鼠标拖拽范围双滑块时锁定的游标（0 = 下界，1 = 上界）
    // Locked thumb while dragging a range slider with the mouse (0 = low, 1 = high)
    std::uint8_t                    draggedRangeThumb = 0;

    // 文本行内编辑状态（支持单行 / 多行、数字、日期/时间、光标、选区、IME 组合串）
    // Inline text-editing state (single/multi-line, numeric, date/time, caret, selection, IME composition string)
    bool                            isEditingText = false;
    // 独立输入弹窗复用编辑器；长度上限来自已复制的请求。
    // Standalone input dialogs reuse the editor; the copied request supplies the byte limit.
    CrimsonDialogHandle             inputDialog = 0;
    std::size_t                     inputDialogMaxBytes = 0;
    bool                            editingMultiline = false;
    bool                            editingNumeric = false;
    std::size_t                     editingRowIndex = SIZE_MAX;
    TextEditor                      textEditor;
    std::shared_ptr<ExternalTextEditor> externalEditor;
    TextEditor& Editor() { return externalEditor ? externalEditor->editor : textEditor; }
    const TextEditor& Editor() const { return externalEditor ? externalEditor->editor : textEditor; }
    TextScroll& EditScroll() const { return externalEditor ? externalEditor->scroll : editScroll; }
    bool                            editingIsHexColor = false;
    // Date(年/月/日) 或 Time(时/分/秒) 当前分段
    // Active segment of Date (year/month/day) or Time (hour/minute/second)
    std::uint8_t                    activeSegment = 0;
    std::size_t                     capturingRowIndex = SIZE_MAX;
    std::string                     imeComposition;
    int                             imeCursorPos = -1;
    bool                            imeActive = false;
    // TSF / IMM32 候选词快照与光标设计坐标（用于游戏风格自绘候选框）
    // TSF / IMM32 candidate snapshot and caret design coordinates (for game-native self-drawn candidate popup)
    ImeCandidateSnapshot            imeCandidates{};
    mutable std::vector<std::pair<gfx::Rect, std::uint32_t>> imeCandidateHits;
    mutable float                   imeCaretDesignX = 0.0f;
    mutable float                   imeCaretDesignY = 0.0f;
    mutable float                   imeCaretDesignH = 24.0f;
    // 多行输入框垂直滚动偏移
    // Multiline edit box vertical scroll offset
    mutable TextScroll              editScroll;
    // 是否正在使用鼠标拖拽选择文本
    // Whether the user is currently drag-selecting text with the mouse
    bool                            isDraggingTextSel = false;

    // 平滑滚动与拖拽状态
    // Smooth-scroll and drag state
    float                           scrollOffset = 0.0f;
    float                           targetScrollOffset = 0.0f;
    std::uint64_t                   tabScrollIdentity = 0;
    float                           totalContentHeight = 0.0f;
    float                           visibleListHeight = 800.0f;
    bool                            isDraggingSlider = false;
    std::size_t                     draggedRowIndex = SIZE_MAX;
    bool                            isDraggingScrollbar = false;
    float                           scrollbarDragAnchorY = 0.0f;
    float                           scrollbarDragStartOffset = 0.0f;

    // 动画与状态横幅
    // Animations and status banner
    ULONGLONG                       openAnimStartTick = 0;
    bool                            isClosing = false;
    // mod 自行打开的页面按返回直接回游戏时，淡出期间保留页面、淡出结束再关闭，避免闪烁模组列表。
    // Set when backing out of a mod-raised page straight to the game: the page stays up during the
    // fade-out and is closed when the fade completes, so the mod list never renders in between.
    // 置位时宿主菜单绘制在模组第三层页面之上，按 F5 在两者之间切换顺序而不关闭第三层页面。
    // When set, the host menu renders above the active third-level page so F5 toggles order without closing it.
    bool                            menuAboveCustomPage = false;
    bool                            returnToGameFade = false;
    ULONGLONG                       closeAnimStartTick = 0;
    // 淡入淡出进度按真实帧间隔推进，避免卡顿后动画持续追赶。
    // Fade progress follows actual elapsed time so animations do not lag behind after a frame stall.
    float                           fadeProgress = 0.0f;
    ULONGLONG                       fadeLastTick = 0;
    std::size_t                     animLastSelectedRow = SIZE_MAX;
    ULONGLONG                       focusAnimStartTick = 0;
    std::size_t                     animLastHoveredRow = SIZE_MAX;
    ULONGLONG                       hoverAnimStartTick = 0;
    std::size_t                     animLastActiveTab = SIZE_MAX;
    ULONGLONG                       tabAnimStartTick = 0;
    std::size_t                     animLastHoveredTab = SIZE_MAX;
    ULONGLONG                       tabHoverAnimStartTick = 0;
    int                             animLastHoveredKeyguide = -1;
    ULONGLONG                       keyguideHoverAnimTick = 0;
    // 模态弹窗与按钮高亮动画状态（按弹窗位掩码独立记录淡入起点，避免多弹窗叠加关闭时底层弹窗重新淡入闪烁）
    // Modal appear and button highlight animation state (per-modal start ticks prevent underlying modals from re-fading/flickering when a top modal closes)
    std::uint32_t                   animModalPrevMask = 0;
    ULONGLONG                       animModalStartTicks[7]{};
    int                             animLastModalId = 0;
    ULONGLONG                       modalAnimStartTick = 0;
    int                             animLastModalBtn = -1;
    ULONGLONG                       modalBtnAnimTick = 0;
    std::string                     statusBanner;
    ULONGLONG                       statusBannerExpireTick = 0;
    // 设置行悬停提示：最近一次输入决定按鼠标位置还是焦点行定位。
    // Setting-row tooltip: the latest input decides between pointer and focused-row anchoring.
    RowTooltip                      tooltip{};
    bool                            tooltipPointerMode = true;
    float                           tooltipLastScrollTarget = 0.0f;

    // 每帧构建的视图数据与命中区
    // Per-frame view data and hit-test rects
    std::vector<TabItem>            tabs;
    std::vector<DisplayRow>         rows;
    std::vector<KeyguideButton>     keyguides;
    std::vector<TabAction> tabActions;
    bool tabManaged = false;
    float keyguideExtraHeight = 0;
    HoldGesture saveHold;
    HoldGesture resetHold;
    std::string holdScope;
    std::size_t tabExitingIndex = SIZE_MAX;
    gfx::Rect                     prevTabGuideBounds{0, 0, 0, 0};
    gfx::Rect                     nextTabGuideBounds{0, 0, 0, 0};
    gfx::Rect                     scrollbarTrackBounds{0, 0, 0, 0};
    gfx::Rect                     scrollbarThumbBounds{0, 0, 0, 0};
    SavePromptModal                 savePrompt{};
    ConfirmModalState               confirmModal{};
    FileBrowserModal                fileBrowser{};
    MultilineEditModal              multilineModal{};
    SearchBarState                  search{};
    VirtualKeyboardState            virtualKeyboard{};
    VirtualGamepadState             virtualGamepad{};
    std::string                     focusedCustomRowModId;
    std::string                     focusedCustomRowTabKey;
    std::string                     focusedCustomRowItemKey;

    // 按当前语言重建页签/行视图数据
    // Rebuild the tab/row view data for the given language
    void Rebuild(const std::string& langCode);
    struct BuildKey {
        std::uint64_t revision;
        std::string language, mod, query;
        std::size_t tab;
        bool detail, searching, radialSelection;
        std::unordered_set<std::string> colors, multi, sections;
        bool operator==(const BuildKey&) const = default;
    };
    BuildKey lastBuild{};

    // 校验并修正焦点行（跳过不可聚焦行）
    // Validate and fix the focused row (skipping non-focusable rows)
    void EnsureValidFocus(int preferDir = 1);
    // [GameHTML] settingsview.html:261 focus-scroll-mode="follow"：非交互内容可逐行滚过，焦点仅落在可交互目标上。
    // [GameHTML] settingsview.html:261 focus-scroll-mode="follow": scroll through noninteractive content by row steps, focusing only eligible targets.
    void MoveFocus(int direction);
    // 滚动使焦点行进入可视区
    // Scroll so the focused row becomes visible
    void ScrollFocusIntoView();
    // 设置带过期时间的状态横幅
    // Set a status banner with an expiry tick
    void SetStatusBanner(const std::string& text);
};

} // namespace cmm::ui
