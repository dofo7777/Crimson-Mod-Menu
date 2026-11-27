#pragma once

#include "../cmm_overlay_assets.h"
#include "../cmm_overlay_input.h"
#include "../../mod_discovery/cmm_registry.h"

#include <d2d1.h>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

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
    ReorderItem
};

// 单行显示数据（含命中区，坐标基于 1920x1080 设计坐标系）
// One display row (including hit-test rects, in 1920x1080 design coordinates)
struct DisplayRow {
    RowKind        kind = RowKind::Button;
    std::string    mod_id;
    std::size_t    mod_index = 0;
    std::size_t    tab_index = 0;
    std::size_t    sec_index = 0;
    std::size_t    item_index = 0;
    // ColorChannel 分量下标：0=R, 1=G, 2=B, 3=A
    // ColorChannel component index: 0=R, 1=G, 2=B, 3=A
    std::uint8_t   sub_index = 0;

    std::string    title_utf8;
    std::string    desc_utf8;
    std::string    subtitle_utf8;
    RegisteredItem item;
    bool           is_modified = false;
    bool           expanded = false;
    // 文本项是否启用多行编辑/展示
    // Whether the text item supports multiline editing/display
    bool           is_multiline_text = false;
    // 是否已精确计算过真实排版高度（避免每帧重复创建 DirectWrite 布局导致卡顿）
    // Whether true layout height has been computed (prevents frame hitches from recreating DirectWrite layout every frame)
    bool           height_computed = false;
    float          row_height = 53.0f;

    // 1920x1080 设计坐标系命中区
    // Hit-test rects in the 1920x1080 design coordinate system
    D2D1_RECT_F    bounds{0, 0, 0, 0};
    D2D1_RECT_F    controlBounds{0, 0, 0, 0};
    D2D1_RECT_F    leftArrowBounds{0, 0, 0, 0};
    D2D1_RECT_F    rightArrowBounds{0, 0, 0, 0};
    D2D1_RECT_F    sliderTrackBounds{0, 0, 0, 0};
    D2D1_RECT_F    inlineBtnBounds{0, 0, 0, 0};
    // 排序项控件专用命中区与次序参数
    // Hit-test rects and order parameters specific to ReorderItem controls
    D2D1_RECT_F    upArrowBounds{0, 0, 0, 0};
    D2D1_RECT_F    downArrowBounds{0, 0, 0, 0};
    D2D1_RECT_F    toggleBounds{0, 0, 0, 0};
    int            order_index = 0;
    int            order_total = 0;

    // [GameHTML] itemlist.thtml: Section 行不可聚焦；LongText 可聚焦以便键盘与手柄导航检视
    // [GameHTML] itemlist.thtml: Section rows are not focusable; LongText is focusable for keyboard and gamepad navigation
    bool IsFocusable() const noexcept {
        return kind != RowKind::Section;
    }
};

// 顶部二级页签项
// Top secondary tab item
struct TabItem {
    std::string  mod_id;
    std::string  tab_key;
    std::string  display_title;
    std::size_t  tab_index = 0;
    D2D1_RECT_F  bounds{0, 0, 0, 0};
};

// 底部按键提示按钮（图标 + 文本标签 + 对应动作）
// Bottom keyguide button (icon + text label + bound action)
struct KeyguideButton {
    AtlasId       iconAtlas = AtlasId::Keyguide01;
    D2D1_RECT_F   iconSrc{0, 0, 0, 0};
    std::wstring  label;
    OverlayAction action = OverlayAction::None;
    D2D1_RECT_F   bounds{0, 0, 0, 0};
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
bool         ParseHexColor(const std::string& text, CrimsonColorRGBA& out);
// 将内部按键绑定串格式化为展示文本
// Format an internal keybind string for display
std::string  FormatKeybindDisplay(const std::string& raw);
// 将注册项当前值格式化为展示文本
// Format a registered item's current value for display
std::string  FormatItemValueText(const RegisteredItem& item);
// 按语言取本地化标签（依次回退 zhCn -> zhTw -> eng）
// Pick a localized label by language (falls back zhCn -> zhTw -> eng)
std::string  LocalizedLabel(const std::string& lang, const char* zhCn, const char* zhTw, const char* eng);
// 点是否落在矩形内
// Whether a point lies inside a rect
bool         PointInRect(float px, float py, const D2D1_RECT_F& r) noexcept;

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
    Cancel
};

// 虚拟键盘单个按键单元格
// Single key cell on the virtual keyboard
struct VirtualKeyCell {
    VirtualKeyKind kind = VirtualKeyKind::Char;
    std::string    insertText;
    std::wstring   label;
    int            row = 0;
    int            col = 0;
    int            colSpan = 1;
    D2D1_RECT_F    bounds{0, 0, 0, 0};
};

// 手柄可用虚拟键盘状态（文本 / 数值 / 十六进制颜色自动切换布局）
// Gamepad-accessible virtual keyboard state (auto-switches layout for text / numeric / hex color)
struct VirtualKeyboardState {
    bool                        active = false;
    bool                        shiftOn = false;
    int                         selectedRow = 0;
    int                         selectedCol = 0;
    int                         rowCount = 0;
    D2D1_RECT_F                 panelBounds{0, 0, 0, 0};
    D2D1_RECT_F                 previewBounds{0, 0, 0, 0};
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
    Start
};

// 虚拟手柄测试面板单个按钮
// Single button on the virtual gamepad test panel
struct VirtualPadButton {
    VirtualPadButtonId id = VirtualPadButtonId::A;
    unsigned           padIconBit = 12;
    D2D1_RECT_F        bounds{0, 0, 0, 0};
};

// 虚拟手柄测试叠加层状态
// Virtual gamepad test overlay state
struct VirtualGamepadState {
    bool                          active = false;
    D2D1_RECT_F                   panelBounds{0, 0, 0, 0};
    std::vector<VirtualPadButton> buttons;
};

// 保存提示模态框状态
// Save-prompt modal state
struct SavePromptModal {
    bool                 active = false;
    SavePromptExitTarget exitTarget = SavePromptExitTarget::ReturnToModList;
    // 选中的按钮：0 = Save, 1 = Discard, 2 = Cancel
    // Selected button: 0 = Save, 1 = Discard, 2 = Cancel
    int                  selectedButton = 0;
    D2D1_RECT_F          panelBounds{0, 0, 0, 0};
    D2D1_RECT_F          buttonBounds[3]{};
};

// UI 状态模型：维护两级导航、行/页签快照、焦点、滚动、展开状态、文本光标/选区与状态提示
// UI state model: maintains two-level navigation, row/tab snapshots, focus, scrolling, expanded state, text caret/selection and the status banner
struct UiModel {
    // 两级导航状态
    // Two-level navigation state
    bool                            inDetail = false;
    std::string                     activeModId;
    std::string                     activeModName;
    std::size_t                     activeModIndex = 0;
    std::size_t                     activeTabIndex = 0;
    std::size_t                     savedListIndex = 0;
    std::size_t                     selectedRowIndex = 0;
    // 已展开的颜色项集合（key 为 mod:tab:item）
    // Expanded color items (keyed by mod:tab:item)
    std::unordered_set<std::string> expandedColors;

    // 文本行内编辑状态（支持单行 / 多行、数字、日期/时间、光标、选区、IME 组合串）
    // Inline text-editing state (single/multi-line, numeric, date/time, caret, selection, IME composition string)
    bool                            isEditingText = false;
    bool                            editingMultiline = false;
    bool                            editingNumeric = false;
    std::size_t                     editingRowIndex = SIZE_MAX;
    std::string                     editingBuffer;
    std::size_t                     editingCaret = 0;
    std::size_t                     editingSelAnchor = 0;
    bool                            editingIsHexColor = false;
    // Date(年/月/日) 或 Time(时/分/秒) 当前分段
    // Active segment of Date (year/month/day) or Time (hour/minute/second)
    std::uint8_t                    activeSegment = 0;
    std::size_t                     capturingRowIndex = SIZE_MAX;
    std::string                     imeComposition;
    int                             imeCursorPos = -1;
    bool                            imeActive = false;
    // 多行输入框垂直滚动偏移
    // Multiline edit box vertical scroll offset
    mutable float                   multilineScrollY = 0.0f;

    // 平滑滚动与拖拽状态
    // Smooth-scroll and drag state
    float                           scrollOffset = 0.0f;
    float                           targetScrollOffset = 0.0f;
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
    std::size_t                     animLastSelectedRow = SIZE_MAX;
    ULONGLONG                       focusAnimStartTick = 0;
    std::size_t                     animLastHoveredRow = SIZE_MAX;
    ULONGLONG                       hoverAnimStartTick = 0;
    std::size_t                     animLastActiveTab = SIZE_MAX;
    ULONGLONG                       tabAnimStartTick = 0;
    std::size_t                     animLastHoveredTab = SIZE_MAX;
    ULONGLONG                       tabHoverAnimStartTick = 0;
    std::size_t                     animLastHoveredKeyguide = SIZE_MAX;
    ULONGLONG                       keyguideHoverAnimTick = 0;
    std::string                     statusBanner;
    ULONGLONG                       statusBannerExpireTick = 0;

    // 每帧构建的视图数据与命中区
    // Per-frame view data and hit-test rects
    std::vector<TabItem>            tabs;
    std::vector<DisplayRow>         rows;
    std::vector<KeyguideButton>     keyguides;
    D2D1_RECT_F                     prevTabGuideBounds{0, 0, 0, 0};
    D2D1_RECT_F                     nextTabGuideBounds{0, 0, 0, 0};
    D2D1_RECT_F                     scrollbarTrackBounds{0, 0, 0, 0};
    D2D1_RECT_F                     scrollbarThumbBounds{0, 0, 0, 0};
    SavePromptModal                 savePrompt{};
    VirtualKeyboardState            virtualKeyboard{};
    VirtualGamepadState             virtualGamepad{};
    std::string                     focusedCustomRowModId;
    std::string                     focusedCustomRowTabKey;
    std::string                     focusedCustomRowItemKey;

    // 按当前语言重建页签/行视图数据
    // Rebuild the tab/row view data for the given language
    void Rebuild(const std::string& langCode);
    // 校验并修正焦点行（跳过不可聚焦行）
    // Validate and fix the focused row (skipping non-focusable rows)
    void EnsureValidFocus(int preferDir = 1);
    // 滚动使焦点行进入可视区
    // Scroll so the focused row becomes visible
    void ScrollFocusIntoView();
    // 设置带过期时间的状态横幅
    // Set a status banner with an expiry tick
    void SetStatusBanner(const std::string& text);
};

} // namespace cmm::ui
