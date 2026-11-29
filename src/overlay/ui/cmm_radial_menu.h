#pragma once

#include "cmm_ui_theme.h"
#include "../cmm_overlay_input.h"
#include "../../mod_discovery/cmm_registry.h"

#include <d2d1_1.h>
#include <dwrite.h>
#include <windows.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

// 本文件：轮盘快捷菜单（类似游戏武器轮盘）—— 第一层每个模组一个扇区，第二层为该模组可快速调整的设置。
// This file: the radial quick menu (like a game weapon wheel) — level 1 has one slice per mod, level 2 the mod's quick settings.

namespace cmm::ui {

// 扇区种类
// Slice kind
enum class RadialSliceKind : std::uint8_t { Mod, Item, Back, Save, More };

// 单个扇区：保存身份键，应用修改时按身份重新查找，避免轮盘打开期间目标变化。
// One slice: keeps identity keys and re-resolves them at apply time, since the target may change while the ring is open.
struct RadialSlice {
    RadialSliceKind kind = RadialSliceKind::Mod;
    std::string mod_id;
    std::string tab_key;
    std::string item_key;
    std::string title;
    std::string value;
    std::string detail;
    CrimsonControlType control = CRIMSON_CONTROL_TOGGLE;
    float gauge = -1.0f;
};

// 每帧输入快照（鼠标为 1080p 虚拟坐标，摇杆 Y 轴向上为正），单测可直接构造。
// Per-frame input snapshot (mouse in 1080p virtual coordinates, stick Y up); unit tests construct it directly.
struct RadialInput {
    std::vector<OverlayAction> actions;
    MouseState mouse{};
    float stickX = 0.0f;
    float stickY = 0.0f;
    bool triggerHeld = false;
    bool gamepad = false;
    bool blocked = false;
};

class RadialMenu {
public:
    // [GameCSS] quickslotitem.css:27 .quickslot-item-list-8：与游戏物品轮盘相同的固定 8 格环，空格按空槽绘制。
    // [GameCSS] quickslotitem.css:27 .quickslot-item-list-8: a fixed 8-slot ring like the game's item wheel; unused slots draw as empty slots.
    static constexpr std::size_t kRingSlots = 8;
    // 每页最多 8 个扇区；第二层固定包含返回扇区（未保存时还有保存扇区），放不下时分页并加入“更多”扇区。
    // At most 8 slices per page; level 2 always has a Back slice (plus Save when unsaved) and pages the rest behind a "More" slice.
    static constexpr std::size_t kMaxSlices = kRingSlots;
    // [GameCSS] quickslotitem.css:27 layout-radial-radius 224px：格中心半径（650px 轮盘）。
    // [GameCSS] quickslotitem.css:27 layout-radial-radius 224px: slot center radius (650px wheel).
    static constexpr float kSlotRadius = 224.0f;
    static constexpr float kMouseDeadzone = 64.0f;
    static constexpr float kStickDeadzone = 0.5f;
    static constexpr ULONGLONG kFadeInMs = 150;
    static constexpr ULONGLONG kFadeOutMs = 110;

    RadialMenu() = default;
    ~RadialMenu() { ReleaseResources(); }
    RadialMenu(const RadialMenu&) = delete;
    RadialMenu& operator=(const RadialMenu&) = delete;

    // 方向到扇区：扇区 0 居中于正上方并顺时针排列；dx 向右、dy 向下；在死区内返回 -1。
    // Direction to slice: slice 0 is centered at 12 o'clock, clockwise; dx right, dy down; returns -1 inside the deadzone.
    static int SliceFromVector(float dx, float dy, std::size_t count, float deadzone) noexcept;
    // 只收录开关、按钮（无确认弹窗）、下拉、枚举按钮、滑块与数字；跳过只读、隐藏和 HIDE 标志的条目。
    // Only toggles, buttons (without confirmation), dropdowns, enum buttons, sliders and numbers qualify; read-only, hidden and HIDE-flagged items are skipped.
    static bool IsQuickActionable(const RegisteredSection& section, const RegisteredItem& item) noexcept;
    // 是否支持正反两个方向的步进（下拉、枚举、滑块、数字）。
    // Whether the control steps in both directions (dropdown, enum, slider, number).
    static bool HasValueStep(CrimsonControlType type) noexcept;

    void Open(bool holdActive, ULONGLONG now);
    void Close(ULONGLONG now);
    // 立即隐藏（停止叠加层时使用），不播放动画与音效。
    // Hide immediately (used when the overlay stops) without animation or sound.
    void Reset() noexcept;
    bool IsOpen() const noexcept { return m_open; }
    bool IsVisible() const noexcept { return m_visible.load(std::memory_order_acquire); }
    // 轮盘内按下菜单开关键时请求打开完整菜单。
    // Pressing the menu toggle inside the radial requests the full menu.
    bool ConsumeMenuRequest() noexcept { const bool r = m_menuRequested; m_menuRequested = false; return r; }

    int Level() const noexcept { return m_level; }
    std::size_t Page() const noexcept { return m_page; }
    std::size_t PageCount() const noexcept { return m_pageCount; }
    int Hovered() const noexcept { return m_hovered; }
    bool HoldActive() const noexcept { return m_holdActive; }
    const std::vector<RadialSlice>& Slices() const noexcept { return m_slices; }
    const std::string& ActiveModId() const noexcept { return m_modId; }

    // 推进一帧状态机；返回 false 表示淡出已结束、轮盘不再可见。
    // Advance the state machine by one frame; returns false once the fade-out finished and the radial is hidden.
    bool Update(const RadialInput& input, const std::string& lang, const ViewportMetrics& vp, ULONGLONG now);
    void Render(ID2D1RenderTarget* dc, const UiTheme& theme, IDWriteFactory* dwrite, const ViewportMetrics& vp,
                const std::string& lang, ULONGLONG now);
    void ReleaseResources();

#ifdef CMM_UNIT_TESTS
    friend struct RadialTestAccess;
#endif

private:
    void Rebuild(const std::string& lang);
    void Paginate();
    void EnterMod(const std::string& modId, const std::string& lang);
    void GoBack(const std::string& lang);
    void SetHovered(int index, ULONGLONG now, bool sound);
    void Rotate(int delta, ULONGLONG now);
    void ChangePage(int delta, ULONGLONG now);
    void Activate(int index, int direction, const std::string& lang, ULONGLONG now);
    bool ApplyItem(const RadialSlice& slice, int direction);
    bool SaveActiveMod();
    float Alpha(ULONGLONG now) const noexcept;
    std::string SliceIdentity(int index) const;
    void EnsureFormats(IDWriteFactory* dwrite, const std::string& lang);
    std::wstring Ellipsize(const UiTheme& theme, const std::string& text, IDWriteTextFormat* format, float maxWidth);
    // 方向到已占用的格：空格与死区返回 -1。
    // Direction to an occupied slot: empty slots and the deadzone return -1.
    int OccupiedSlot(float dx, float dy, float deadzone) const noexcept;

    bool m_open = false;
    bool m_closing = false;
    std::atomic<bool> m_visible{false};
    bool m_holdActive = false;
    bool m_menuRequested = false;
    int m_level = 1;
    std::string m_modId;
    std::size_t m_page = 0;
    std::size_t m_pageCount = 1;
    int m_hovered = -1;
    ULONGLONG m_hoverTick = 0;
    ULONGLONG m_openTick = 0;
    ULONGLONG m_closeTick = 0;
    float m_openFrom = 0.0f;
    float m_closeFrom = 1.0f;
    std::uint64_t m_revision = 0;
    std::string m_lang;
    bool m_dirty = true;
    std::vector<RadialSlice> m_entries;
    std::vector<RadialSlice> m_fixed;
    std::vector<RadialSlice> m_slices;
    std::string m_modTitle;
    bool m_modUnsaved = false;

    // 指针线：相对轮盘中心的方向（虚拟坐标），长度为 0 时不绘制。
    // Cursor line: direction from the wheel center (virtual coordinates); not drawn while its length is 0.
    float m_cursorX = 0.0f;
    float m_cursorY = 0.0f;

    // 绘制资源：文字格式按语言与字体缓存。
    // Render resources: text formats cached per language and font.
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fmtTitle;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fmtValue;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fmtCenterTitle;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> m_fmtCenterBody;
    std::string m_fmtLang;
    std::wstring m_fmtFamily;
    IDWriteFontCollection* m_fmtCollection = nullptr;
    std::unordered_map<std::wstring, std::wstring> m_ellipsized;
};

} // namespace cmm::ui
