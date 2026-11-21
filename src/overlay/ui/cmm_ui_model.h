#pragma once

#include "../cmm_overlay_assets.h"
#include "../cmm_overlay_input.h"
#include "../../mod_discovery/cmm_registry.h"

#include <d2d1.h>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

namespace cmm::ui {

// 与游戏原生 SettingsView 对齐的行类型
enum class RowKind : std::uint8_t {
    ModHeader = 0,
    Section,
    Toggle,
    Slider,
    Number,
    Dropdown,
    EnumButton,
    Button,
    Keybind,
    GamepadBind,
    Text,
    Date,
    Time,
    ColorHeader,
    ColorChannel,
    ColorHex,
    LongText
};

struct DisplayRow {
    RowKind        kind = RowKind::Button;
    std::string    mod_id;
    std::size_t    mod_index = 0;
    std::size_t    tab_index = 0;
    std::size_t    sec_index = 0;
    std::size_t    item_index = 0;
    std::uint8_t   sub_index = 0; // ColorChannel: 0=R, 1=G, 2=B, 3=A

    std::string    title_utf8;
    std::string    desc_utf8;
    std::string    subtitle_utf8;
    RegisteredItem item;
    bool           is_modified = false;
    bool           expanded = false;
    bool           is_multiline_text = false; // 文本项是否启用多行编辑/展示
    float          row_height = 53.0f;

    // 1920x1080 设计坐标系命中区
    D2D1_RECT_F    bounds{0, 0, 0, 0};
    D2D1_RECT_F    controlBounds{0, 0, 0, 0};
    D2D1_RECT_F    leftArrowBounds{0, 0, 0, 0};
    D2D1_RECT_F    rightArrowBounds{0, 0, 0, 0};
    D2D1_RECT_F    sliderTrackBounds{0, 0, 0, 0};
    D2D1_RECT_F    inlineBtnBounds{0, 0, 0, 0};

    bool IsFocusable() const noexcept {
        return kind != RowKind::Section && kind != RowKind::LongText;
    }
};

struct TabItem {
    std::string  mod_id;
    std::string  tab_key;
    std::string  display_title;
    std::size_t  tab_index = 0;
    D2D1_RECT_F  bounds{0, 0, 0, 0};
};

struct KeyguideButton {
    AtlasId       iconAtlas = AtlasId::Keyguide01;
    D2D1_RECT_F   iconSrc{0, 0, 0, 0};
    std::wstring  label;
    OverlayAction action = OverlayAction::None;
    D2D1_RECT_F   bounds{0, 0, 0, 0};
};

// 字符串编码与 UTF-8 光标移动工具
std::wstring Utf8ToWide(const std::string& u8);
std::string  WideToUtf8(const wchar_t* wstr);
void         PopBackUtf8(std::string& s);
std::size_t  PrevUtf8Boundary(const std::string& s, std::size_t pos) noexcept;
std::size_t  NextUtf8Boundary(const std::string& s, std::size_t pos) noexcept;
bool         ParseHexColor(const std::string& text, CrimsonColorRGBA& out);
std::string  FormatKeybindDisplay(const std::string& raw);
std::string  FormatItemValueText(const RegisteredItem& item);
std::string  LocalizedLabel(const std::string& lang, const char* zhCn, const char* zhTw, const char* eng);
bool         PointInRect(float px, float py, const D2D1_RECT_F& r) noexcept;

// UI 状态模型：维护两级导航、行/页签快照、焦点、滚动、展开状态、文本光标/选区与状态提示
struct UiModel {
    bool                            inDetail = false;
    std::string                     activeModId;
    std::string                     activeModName;
    std::size_t                     activeModIndex = 0;
    std::size_t                     activeTabIndex = 0;
    std::size_t                     savedListIndex = 0;
    std::size_t                     selectedRowIndex = 0;
    std::unordered_set<std::string> expandedColors;

    // 文本行内编辑状态（支持单行 / 多行、数字、日期/时间、光标、选区、IME 组合串）
    bool                            isEditingText = false;
    bool                            editingMultiline = false;
    bool                            editingNumeric = false;
    std::size_t                     editingRowIndex = SIZE_MAX;
    std::string                     editingBuffer;
    std::size_t                     editingCaret = 0;
    std::size_t                     editingSelAnchor = 0;
    bool                            editingIsHexColor = false;
    std::uint8_t                    activeSegment = 0; // Date(年/月/日) 或 Time(时/分/秒) 当前分段
    std::size_t                     capturingRowIndex = SIZE_MAX;
    std::string                     imeComposition;
    int                             imeCursorPos = -1;
    bool                            imeActive = false;

    // 平滑滚动与拖拽状态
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
    std::vector<TabItem>            tabs;
    std::vector<DisplayRow>         rows;
    std::vector<KeyguideButton>     keyguides;
    D2D1_RECT_F                     prevTabGuideBounds{0, 0, 0, 0};
    D2D1_RECT_F                     nextTabGuideBounds{0, 0, 0, 0};
    D2D1_RECT_F                     scrollbarTrackBounds{0, 0, 0, 0};
    D2D1_RECT_F                     scrollbarThumbBounds{0, 0, 0, 0};

    void Rebuild(const std::string& langCode);
    void EnsureValidFocus(int preferDir = 1);
    void ScrollFocusIntoView();
    void SetStatusBanner(const std::string& text);
};

} // namespace cmm::ui
