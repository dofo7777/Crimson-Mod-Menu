// 轮盘快捷菜单：状态机（层级、分页、方向选择）、通过注册表应用修改，以及沿用菜单主题的轮盘绘制。
// Radial quick menu: state machine (levels, pages, direction selection), applying changes through the registry, and wheel rendering with the menu theme.
#include "cmm_radial_menu.h"
#include "cmm_ui_controller.h"
#include "cmm_ui_widgets.h"
#include "cmm_ui_native_opacity.h"
#include "../cmm_font_loader.h"
#include "../cmm_font_stack.h"
#include "../cmm_key_icons.h"
#include "../cmm_overlay.h"
#include "../cmm_overlay_assets.h"
#include "../../bridge/cmm_i18n.h"
#include "../../core/cmm_config.h"
#include "../../mod_discovery/cmm_numeric_step.h"
#include "audio/cmm_ui_audio.h"
#include "crimson_mod_menu_api.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <iterator>
#include <numbers>
#include <unordered_set>

namespace cmm::ui {

namespace {

constexpr float kTwoPi = 2.0f * std::numbers::pi_v<float>;

std::string DisplayName(const RegisteredMod& mod) {
    if (!mod.mod_name.empty()) return mod.mod_name;
    if (!mod.fallback_name.empty()) return mod.fallback_name;
    return mod.mod_id;
}

// [GameCSS] itemquickslotview2.css:331-332 ani-select-left/right 的 OutQuad 缓动。
// [GameCSS] itemquickslotview2.css:331-332 the OutQuad easing of ani-select-left/right.
float OutQuad(float t) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    return 1.0f - (1.0f - t) * (1.0f - t);
}

// [GameSeq] cd_seq_ui_itemquickslot_all_appear.paseq 的 _interpolationMode 名称（cdkit dump --names）：4 OutSine、7 OutQuad、13 OutQuart。
// [GameSeq] the _interpolationMode names of cd_seq_ui_itemquickslot_all_appear.paseq (cdkit dump --names): 4 OutSine, 7 OutQuad, 13 OutQuart.
float OutSine(float t) noexcept {
    return std::sin(std::clamp(t, 0.0f, 1.0f) * 1.5707963268f);
}

float OutQuart(float t) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    const float inverse = 1.0f - t;
    return 1.0f - inverse * inverse * inverse * inverse;
}

// [GameSeq] cd_seq_ui_itemquickslot_itemtooltip_appear.paseq 的 _opacity 在780piece内使用 InQuart；disappear 在420piece内使用 OutExpo。
// [GameSeq] cd_seq_ui_itemquickslot_itemtooltip_appear.paseq uses InQuart for _opacity over 780 pieces; disappear uses OutExpo over 420 pieces.
float InQuart(float t) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * t * t;
}

float OutExpo(float t) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    return t >= 1.0f ? 1.0f : 1.0f - std::exp2(-10.0f * t);
}

// 单段关键帧求值：段落起点为 0、终点 endMs，返回该段内按缓动映射的 0..1。
// One keyframe interval: from 0 to endMs, mapped to 0..1 by the given easing.
float Ramp(ULONGLONG elapsed, ULONGLONG endMs, float (*ease)(float)) noexcept {
    if (endMs == 0) return 1.0f;
    return ease(static_cast<float>(std::min(elapsed, endMs)) / static_cast<float>(endMs));
}

// [GameCSS] itemquickslotview2.css:343-352 ani-select-left/right 关键帧：缩放 0.7 -> 1.13（70%）-> 1.0，透明度 0 -> 1（70%）。
// [GameCSS] itemquickslotview2.css:343-352 ani-select-left/right keyframes: scale 0.7 -> 1.13 (70%) -> 1.0 and opacity 0 -> 1 (70%).
float SelectKeyframeScale(float t) noexcept {
    // [GameCSS] itemquickslotview2.css:331-332 animation-timing-function OutQuad 逐关键帧区间生效。
    // [GameCSS] itemquickslotview2.css:331-332 the OutQuad timing function applies to each keyframe interval.
    t = std::clamp(t, 0.0f, 1.0f);
    if (t < 0.7f) return 0.7f + (1.13f - 0.7f) * OutQuad(t / 0.7f);
    return 1.13f + (1.0f - 1.13f) * OutQuad((t - 0.7f) / 0.3f);
}

float SelectKeyframeAlpha(float t) noexcept {
    return OutQuad(std::clamp(t, 0.0f, 1.0f) / 0.7f);
}

// [GameCSS] itemquickslotview2.css:343-351 translate-x：左切换-120%或右切换20%→-53%→-50%，以居中位置为零点。
// [GameCSS] itemquickslotview2.css:343-351 translate-x: left -120% or right 20% -> -53% -> -50%, relative to the centered position.
float SelectKeyframeOffset(float t, int direction) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    const float start = direction < 0 ? -0.7f : 0.7f;
    return t < .7f ? start + (-.03f - start) * OutQuad(t / .7f) : -.03f + .03f * OutQuad((t - .7f) / .3f);
}

gfx::Point Polar(float radius, float angle) noexcept {
    return gfx::MakePoint(radius * std::sin(angle), -radius * std::cos(angle));
}

// 以锁外快照定位条目下标；返回 false 表示目标已不存在。
// Locate item indices from an unlocked snapshot; false means the target no longer exists.
bool FindItem(const std::vector<RegisteredMod>& mods, const RadialSlice& slice, std::size_t& mi, std::size_t& ti,
              std::size_t& si, std::size_t& ii) {
    for (mi = 0; mi < mods.size(); ++mi) {
        if (mods[mi].mod_id != slice.mod_id) continue;
        const auto& tabs = mods[mi].tabs;
        for (ti = 0; ti < tabs.size(); ++ti) {
            if (tabs[ti].key != slice.tab_key) continue;
            for (si = 0; si < tabs[ti].sections.size(); ++si)
                for (ii = 0; ii < tabs[ti].sections[si].items.size(); ++ii)
                    if (tabs[ti].sections[si].items[ii].key == slice.item_key) return true;
        }
        return false;
    }
    return false;
}

std::size_t FindMod(const std::vector<RegisteredMod>& mods, const std::string& modId) {
    for (std::size_t i = 0; i < mods.size(); ++i) if (mods[i].mod_id == modId) return i;
    return SIZE_MAX;
}

// 加载某个模组的全部页签内容（回调在注册表的看门狗下、锁外执行）。
// Load all tab contents of one mod (callbacks run under the registry watchdog, outside locks).
std::vector<RegisteredMod> LoadModContent(std::size_t index, const std::string& lang) {
    auto& registry = ModRegistry::Instance();
    registry.EnsureModTabsLoaded(index, lang);
    auto mods = registry.GetModsSnapshot();
    if (index >= mods.size()) return mods;
    for (std::size_t t = 0; t < mods[index].tabs.size(); ++t) registry.EnsureTabContentLoaded(index, t, lang);
    return registry.GetModsSnapshot();
}

// 从已注册条目构造轮盘扇区（包含模组推送的开关/多状态转换配置）。
// Build a radial slice from a registered item, including mod-declared toggle/multi-state radial conversions.
RadialSlice BuildItemSlice(const RegisteredMod& mod, const RegisteredTab& tab, const RegisteredItem& item) {
    RadialSlice slice;
    slice.kind = RadialSliceKind::Item;
    slice.mod_id = mod.mod_id;
    slice.tab_key = tab.key;
    slice.item_key = item.key;
    slice.title = item.title.empty() ? item.key : item.title;
    slice.detail = item.description;
    slice.control = item.control_type;
    slice.icon = item.icon;
    const auto& cfg = item.radial_config;
    if (cfg.state_mode == CRIMSON_RADIAL_STATE_TOGGLE) {
        const bool active = cfg.active_state != 0;
        slice.optionCount = 2;
        slice.optionIndex = active ? 1u : 0u;
        slice.checked = cfg.is_active >= 0 ? (cfg.is_active != 0) : active;
        if (!cfg.status_text.empty()) {
            slice.value = cfg.status_text;
        } else if (cfg.states.size() >= 2) {
            slice.value = cfg.states[active ? 1u : 0u];
        } else {
            slice.value = I18nManager::Instance().GetText(active ? "cmm_toggle_on" : "cmm_toggle_off", active ? "ON" : "OFF");
        }
    } else if (cfg.state_mode == CRIMSON_RADIAL_STATE_MULTI) {
        slice.optionCount = cfg.states.size();
        slice.optionIndex = slice.optionCount
            ? static_cast<std::size_t>(std::clamp(cfg.active_state, 0, static_cast<std::int32_t>(slice.optionCount - 1)))
            : 0u;
        slice.checked = cfg.is_active >= 0 ? (cfg.is_active != 0) : (slice.optionIndex > 0);
        if (!cfg.status_text.empty()) {
            slice.value = cfg.status_text;
        } else if (slice.optionIndex < cfg.states.size()) {
            slice.value = cfg.states[slice.optionIndex];
        }
    } else {
        slice.value = FormatItemValueText(item);
        slice.checked = item.control_type == CRIMSON_CONTROL_TOGGLE && item.current_value.bool_val;
        slice.optionCount = item.options.size();
        slice.optionIndex = static_cast<std::size_t>(std::max(0, item.current_value.int_val));
        if ((item.control_type == CRIMSON_CONTROL_SLIDER || item.control_type == CRIMSON_CONTROL_NUMBER) && item.max_value > item.min_value) {
            const float current = item.is_integer || item.current_value.type == CRIMSON_VALUE_INT ?
                static_cast<float>(item.current_value.int_val) : item.current_value.float_val;
            slice.gauge = std::clamp((current - item.min_value) / (item.max_value - item.min_value), 0.0f, 1.0f);
        }
    }
    return slice;
}

bool HasQuickItems(const RegisteredMod& mod) {
    for (const auto& tab : mod.tabs) {
        if (tab.is_homepage) continue;
        for (const auto& section : tab.sections)
            for (const auto& item : section.items)
                if (RadialMenu::IsQuickActionable(section, item)) return true;
    }
    return false;
}

} // namespace

int RadialMenu::SliceFromVector(float dx, float dy, std::size_t count, float deadzone) noexcept {
    if (count == 0 || !std::isfinite(dx) || !std::isfinite(dy)) return -1;
    if (dx * dx + dy * dy < deadzone * deadzone) return -1;
    float angle = std::atan2(dx, -dy);
    if (angle < 0.0f) angle += kTwoPi;
    const float step = kTwoPi / static_cast<float>(count);
    const auto index = static_cast<std::size_t>(std::floor((angle + step * 0.5f) / step)) % count;
    return static_cast<int>(index);
}

RadialMenu::CursorGeometry RadialMenu::CursorLayout(float length) noexcept {
    if (!std::isfinite(length) || length < 1.0f) return {};
    // [GameCSS] itemquickslotview2.css:474 .radial-cursor-line：线从圆心起沿旋转轴延伸到端点，高 9px。
    // [GameCSS] itemquickslotview2.css:474 .radial-cursor-line: the line runs from the center to the endpoint on the rotation axis and is 9px tall.
    // [GameHTML] quickslotitem.thtml:121-124：中心点独立于线，尖端是线节点的子元素，随线一起旋转。
    // [GameHTML] quickslotitem.thtml:121-124: the center is outside the line and the tip is a child of the rotating line node.
    CursorGeometry geometry{};
    // [GameCSS] itemquickslotview2.css:474：水平 9px 线的左端与 wrap 原点重合，端点随指针方向伸缩。
    // [GameCSS] itemquickslotview2.css:474: the 9px horizontal line starts at the wrap origin and its endpoint follows the pointer.
    geometry.line = {0.0f, -kCursorLineHeight * .5f, length, kCursorLineHeight * .5f};
    // [GameCSS] itemquickslotview2.css:475 .radial-cursor-center：12px 中心点按 left:50% top:50% 居中，不随指针方向旋转。
    // [GameCSS] itemquickslotview2.css:475 .radial-cursor-center: the 12px center uses left:50% and top:50% and does not rotate with the pointer.
    geometry.point = {-kCursorPointSize * .5f, -kCursorPointSize * .5f,
                      kCursorPointSize * .5f, kCursorPointSize * .5f};
    // [GameCSS] itemquickslotview2.css:476 .radial-cursor-tip：left:97%、top:50%，并向两个方向偏移 50%。
    // [GameCSS] itemquickslotview2.css:476 .radial-cursor-tip: left:97%, top:50%, with 50% translation in both directions.
    const float tipCenterX = length * kRadialCursorTipAnchor;
    const float tipHalf = kCursorTipSize * .5f;
    geometry.tip = {tipCenterX - tipHalf, -tipHalf, tipCenterX + tipHalf, tipHalf};
    return geometry;
}

void RadialMenu::LayoutRadialKeyguides(std::vector<KeyguideButton>& guides, float centerX, float centerY,
                                       float viewW, float viewH, bool gamepad, std::size_t pageGuideFirst,
                                       std::size_t pageGuideCount, std::size_t footerGuideCount) {
    (void)viewW;
    (void)viewH;
    const std::size_t pageStart = std::min(pageGuideFirst, guides.size());
    const std::size_t pageEnd = std::min(pageStart + pageGuideCount, guides.size());
    const std::size_t footerEnd = std::min(pageEnd + pageGuideCount + footerGuideCount, guides.size());
    // [GameCSS] templatecommon.css:1875 页签按键组件为 40×40px；tabbar.css:40-41 可见图标为 32×32px。
    // [GameCSS] templatecommon.css:1875 uses 40x40px tab buttons; tabbar.css:40-41 gives each visible icon a 32x32px box.
    for (std::size_t i = pageStart; i < pageEnd; ++i) guides[i].bounds = {
        i == pageStart ? centerX - 41.0f : centerX + 1.0f,
        centerY - 271.0f,
        i == pageStart ? centerX - 1.0f : centerX + 41.0f,
        centerY - 231.0f};
    const float wrapLeft = gamepad ? centerX - kRadialGuideWrapWidth * .5f : centerX - 85.0f;
    const float wrapTop = gamepad ? centerY - kRadialGuideWrapHeight * .5f : centerY + 75.0f;
    // [GameHTML] itemquickslotview2.html:123-135：选择旁提示与执行提示在 170×40px 区域内紧凑排列。
    // [GameHTML] itemquickslotview2.html:123-135: side selection and activation prompts share a compact 170x40px area.
    auto placeInWrap = [&](std::size_t index, float left) {
        const std::size_t actionIndex = index - pageEnd;
        const float actionLeft = actionIndex <= 1 ? left : kQuickSlotGuideLeft;
        // [GameCSS] itemquickslotview2.css:388-390：左侧选择在 left:0，右侧选择在 left:132px，执行提示在 left:65px。
        // [GameCSS] itemquickslotview2.css:388-390: left selection at left:0, right selection at left:132px, activation at left:65px.
        guides[index].bounds = {wrapLeft + actionLeft, wrapTop,
                                wrapLeft + actionLeft + kRadialGuideWrapWidth, wrapTop + kRadialGuideWrapHeight};
    };
    std::size_t footerIndex = pageEnd;
    const bool splitSelection = footerGuideCount == 3;
    if (splitSelection) {
        placeInWrap(footerIndex++, 0.0f);
        placeInWrap(footerIndex++, kQuickSlotGuideSideLeft);
        ++footerIndex;
    }
    // [GameCSS] itemquickslotview2.css:383-385 .quickslot-keyguide-wrap：170px 宽、水平居中；
    // [GameCSS] itemquickslotview2.css:383-385 .quickslot-keyguide-wrap: 170px wide and centered;
    // [GameHTML] itemquickslotview2.html:124 外层 QuickSlotItemKeyGuide 使用 left:65px & bottom:-55px。
    // [GameHTML] itemquickslotview2.html:124 outer QuickSlotItemKeyGuide uses left:65px and bottom:-55px.
    float right = gamepad ? centerX + 85.0f : centerX + 125.0f;
    const float keyguideY = gamepad ? centerY - 20.0f : centerY + 75.0f;
    for (std::size_t i = footerEnd; i-- > footerIndex;) {
        guides[i].bounds = {right - 170.0f, keyguideY, right, keyguideY + kRadialGuideWrapHeight};
        right -= 170.0f;
    }
}

// 按轮盘专用分组安排提示；页签位于标题两侧，选择、调节、执行与返回提示使用紧凑区域。
// Arrange radial guide groups; tabs flank the header while selection, value, activation and back prompts use compact regions.
void RadialMenu::LayoutRadialKeyguides(std::vector<KeyguideButton>& guides, const ViewportMetrics& viewport,
                                       float centerX, float centerY, bool gamepad) {
    std::size_t pageFirst = guides.size();
    std::size_t footerEnd = guides.size();
    for (std::size_t i = 0; i < guides.size(); ++i) {
        if (guides[i].action == OverlayAction::PrevTab && pageFirst == guides.size()) pageFirst = i;
        if (guides[i].action == OverlayAction::BackOrClose) footerEnd = i + 1;
    }
    if (pageFirst != guides.size() && footerEnd > pageFirst) {
        const std::size_t pageEnd = std::min(pageFirst + 2, guides.size());
        // [GameCSS] tabbar.css:40-41：左右页签图标位于环心上方 251px，横向中心分别偏移 ±21px。
        // [GameCSS] tabbar.css:40-41: visible tab icons sit 251px above the wheel center and horizontally offset by +-21px.
        for (std::size_t i = pageFirst; i < pageEnd; ++i) {
            // [GameCSS] templatecommon.css:1875 .quickslot-tabbar-keyguide-set：40×40px 按键组件；
            // [GameCSS] templatecommon.css:1875 .quickslot-tabbar-keyguide-set: 40x40px button component;
            // [GameCSS] templatecommon.css:1879-1880：可见图标为 32×32px，完整包含在该外层组件内。
            // [GameCSS] templatecommon.css:1879-1880: the visible 32x32px icon is fully contained within that outer component.
            guides[i].bounds = {i == pageFirst ? centerX - 41.0f : centerX + 1.0f, centerY - 271.0f,
                                i == pageFirst ? centerX - 1.0f : centerX + 41.0f, centerY - 231.0f};
        }
        // [GameHTML] itemquickslotview2.html:123-135 #QuickSlotItemKeyGuide：170×40px 区域；
        // [GameHTML] itemquickslotview2.html:123-135 #QuickSlotItemKeyGuide: a 170x40px region;
        // [GameCSS] itemquickslotview2.css:390 bottom:-55px：位于环心下方 75px。
        // [GameCSS] itemquickslotview2.css:390 bottom:-55px: 75px below the wheel center.
        float right = gamepad ? centerX + 85.0f : centerX + 125.0f;
        const float wrapTop = gamepad ? centerY - 20.0f : centerY + 75.0f;
        for (std::size_t i = footerEnd; i-- > pageEnd;) {
            guides[i].bounds = {right - 170.0f, wrapTop, right, wrapTop + kRadialGuideWrapHeight};
            right -= 170.0f;
        }
        return;
    }
    const float wrapTop = gamepad ? centerY - 20.0f : centerY + 75.0f;
    float right = gamepad ? centerX + 85.0f : centerX + 125.0f;
    for (std::size_t i = guides.size(); i-- > 0;) {
        guides[i].bounds = {right - 170.0f, wrapTop, right, wrapTop + kRadialGuideWrapHeight};
        right -= 170.0f;
    }
}

int RadialMenu::OccupiedSlot(float dx, float dy, float deadzone) const noexcept {
    const int slot = SliceFromVector(dx, dy, kRingSlots, deadzone);
    return slot >= 0 && static_cast<std::size_t>(slot) < m_slices.size() ? slot : -1;
}

bool RadialMenu::IsQuickActionable(const RegisteredSection& section, const RegisteredItem& item) noexcept {
    if (section.hidden || item.hidden || (item.radial_flags & CRIMSON_RADIAL_HIDE)) return false;
    return IsRadialControlSupported(item);
}

bool RadialMenu::HasValueStep(CrimsonControlType type) noexcept {
    return type == CRIMSON_CONTROL_TOGGLE || type == CRIMSON_CONTROL_DROPDOWN || type == CRIMSON_CONTROL_ENUM_BUTTON ||
           type == CRIMSON_CONTROL_SLIDER || type == CRIMSON_CONTROL_NUMBER;
}

void RadialMenu::Open(bool holdActive, ULONGLONG now) {
    // 淡出途中重新打开时从当前透明度继续淡入，避免闪烁。
    // Reopening during the fade-out continues from the current opacity to avoid flicker.
    const bool resume = IsVisible();
    m_startAlpha = resume ? Alpha(now) : 0.0f;
    m_startDim = resume ? DimAlpha(now) : 0.0f;
    m_startScale = resume ? BoxScale(now) : kAppearBoxScale;
    m_startHeader = resume ? HeaderAlpha(now) : 0.0f;
    m_open = true;
    m_closing = false;
    m_visible.store(true, std::memory_order_release);
    m_holdActive = holdActive;
    m_modifiedWhileHeld = false;
    m_menuRequested = m_addRequested = false;
    m_level = 1;
    m_modId.clear();
    m_page = 0;
    m_hovered = -1;
    m_guidePressAction = OverlayAction::None;
    m_hoverTick = now;
    m_openTick = now;
    m_cursorX = m_cursorY = 0.0f;
    m_lastMouseX = m_lastMouseY = -1.0f;
    m_awaitPointerMotion = false;
    m_wheelRemainder = 0.0f;
    m_guides.clear();
    m_valueIdentity.clear();
    m_tooltipIdentity.clear();
    m_tooltipActive = false;
    m_tooltipStartOpacity = 0.0f;
    m_dirty = true;
    // [GameCSS] itemquickslotview2.css:3 .item-quickslot-body.cpp-show sound-event: ui__button__default。
    // [GameCSS] itemquickslotview2.css:3 .item-quickslot-body.cpp-show sound-event: ui__button__default.
    audio::Play(CRIMSON_SOUND_DEFAULT);
}

void RadialMenu::Close(ULONGLONG now) {
    if (!m_open) return;
    FinishDrag();
    m_closeAlpha = Alpha(now);
    m_closeDim = DimAlpha(now);
    m_closeScale = BoxScale(now);
    m_closeHeader = HeaderAlpha(now);
    m_open = false;
    m_closing = true;
    m_holdActive = m_modifiedWhileHeld = false;
    m_closeTick = now;
    // [GameCSS] itemquickslotview2.css:4 .item-quickslot-body.cpp-hide 同样使用 ui__button__default。
    // [GameCSS] itemquickslotview2.css:4 .item-quickslot-body.cpp-hide also uses ui__button__default.
    audio::Play(CRIMSON_SOUND_DEFAULT);
}

void RadialMenu::Reset() noexcept {
    m_open = m_closing = m_holdActive = m_modifiedWhileHeld = m_menuRequested = m_addRequested = false;
    m_visible.store(false, std::memory_order_release);
    m_level = 1;
    m_modId.clear();
    m_hovered = -1;
    m_guidePressAction = OverlayAction::None;
    m_guides.clear();
    m_entries.clear();
    m_slices.clear();
    m_icons.clear();
    m_dragging = m_dragChanged = false;
    m_tooltipIdentity.clear();
    m_tooltipActive = false;
    m_tooltipStartOpacity = 0.0f;
}

float RadialMenu::Alpha(ULONGLONG now) const noexcept {
    // [GameSeq] 轮盘本体取 QuikSlotTabbarBodyWrap 的 _opacity 与 _opacity-weight 合成（原生 alpha = encode(opacity) × weight）。
    // [GameSeq] The wheel body composes QuikSlotTabbarBodyWrap's _opacity and _opacity-weight (native alpha = encode(opacity) x weight).
    if (m_closing) {
        const ULONGLONG elapsed = now > m_closeTick ? now - m_closeTick : 0;
        const float t = Ramp(elapsed, kDisappearBoxMs, [](float t) { return t; });
        return m_closeAlpha * shader::NativeTextureOpacity(1.0f - t, 1.0f - t);
    }
    if (!m_open) return 0.0f;
    const ULONGLONG elapsed = now > m_openTick ? now - m_openTick : 0;
    const float track = shader::NativeTextureOpacity(Ramp(elapsed, kAppearBoxOpacityMs, [](float t) { return t; }),
                                                     Ramp(elapsed, kAppearBoxWeightMs, OutQuart));
    return m_startAlpha + (1.0f - m_startAlpha) * track;
}

float RadialMenu::DimAlpha(ULONGLONG now) const noexcept {
    // [GameSeq] 全屏暗化挂在视图根 UI_UIViewMaxSize 上：淡入 0..60 piece（17ms，OutQuad × OutQuart），
    // 淡出时 _opacity 保持 1 到 540 piece（150ms）再线性降到 0（600 piece）。
    // [GameSeq] The full-screen dim belongs to the view root UI_UIViewMaxSize: the appear runs 0..60 pieces (17 ms, OutQuad x OutQuart),
    // while the disappear holds _opacity at 1 until piece 540 (150 ms) and then falls linearly to 0 by piece 600.
    if (m_closing) {
        const ULONGLONG elapsed = now > m_closeTick ? now - m_closeTick : 0;
        const ULONGLONG fall = elapsed > kDisappearViewHoldMs ? elapsed - kDisappearViewHoldMs : 0;
        return m_closeDim * shader::NativeTextureOpacity(1.0f - Ramp(fall, kDisappearBoxMs - kDisappearViewHoldMs, [](float t) { return t; }),
                                           1.0f - Ramp(elapsed, kDisappearBoxMs, OutQuart));
    }
    if (!m_open) return 0.0f;
    const ULONGLONG elapsed = now > m_openTick ? now - m_openTick : 0;
    const float track = shader::NativeTextureOpacity(Ramp(elapsed, kAppearBoxOpacityMs, OutQuad),
                                                     Ramp(elapsed, kAppearBoxOpacityMs, OutQuart));
    return m_startDim + (1.0f - m_startDim) * track;
}

float RadialMenu::BoxScale(ULONGLONG now) const noexcept {
    // [GameSeq] QuikSlotTabbarBodyWrap 的 _scale-x/_scale-y：出现 0.85→1（0..960 piece，OutQuart），离开 1→0.9（0..600 piece，线性）。
    // [GameSeq] QuikSlotTabbarBodyWrap _scale-x/_scale-y: 0.85->1 on appear (pieces 0..960, OutQuart) and 1->0.9 on disappear (pieces 0..600, linear).
    if (m_closing) {
        const ULONGLONG elapsed = now > m_closeTick ? now - m_closeTick : 0;
        return m_closeScale + (kDisappearBoxScale - m_closeScale) * Ramp(elapsed, kDisappearBoxMs, [](float t) { return t; });
    }
    const ULONGLONG elapsed = now > m_openTick ? now - m_openTick : 0;
    return m_startScale + (1.0f - m_startScale) * Ramp(elapsed, kAppearBoxScaleMs, OutQuart);
}

// [GameCSS] itemquickslotview2.css:1-4 all_appear 与 all_disappear：标题栏独立走 QuickSlotItemListSection 的 780 与 540 piece 轨道。
// [GameCSS] itemquickslotview2.css:1-4 all_appear and all_disappear: the header independently follows QuickSlotItemListSection's 780 and 540 piece tracks.
float RadialMenu::HeaderAlpha(ULONGLONG now) const noexcept {
    if (m_closing) return m_closeHeader * shader::NativeTextureOpacity(1.0f - Ramp(now > m_closeTick ? now - m_closeTick : 0, 150, [](float t) { return t; }));
    if (!m_open) return 0.0f;
    const auto elapsed = now > m_openTick ? now - m_openTick : 0;
    const float track = shader::NativeTextureOpacity(Ramp(elapsed, 17, [](float t) { return t; }), Ramp(elapsed, 217, OutSine));
    return m_startHeader + (1.0f - m_startHeader) * track;
}

float RadialMenu::TooltipOpacity(ULONGLONG now) const noexcept {
    const auto elapsed = now > m_tooltipTick ? now - m_tooltipTick : 0;
    return m_tooltipActive ? Ramp(elapsed, 217, InQuart) : m_tooltipStartOpacity * (1.0f - Ramp(elapsed, 117, OutExpo));
}

void RadialMenu::UpdateTooltip(ULONGLONG now) {
    if (m_closing) return;
    const auto identity = SliceIdentity(m_hovered);
    if (identity != m_tooltipIdentity) {
        m_tooltipStartOpacity = TooltipOpacity(now);
        m_tooltipActive = !identity.empty();
        m_tooltipIdentity = identity;
        m_tooltipTick = now;
    }
    if (m_tooltipActive) m_tooltipSlice = m_slices[m_hovered];
}

std::string RadialMenu::SliceIdentity(int index) const {
    if (index < 0 || static_cast<std::size_t>(index) >= m_slices.size()) return {};
    const auto& s = m_slices[static_cast<std::size_t>(index)];
    return std::to_string(static_cast<int>(s.kind)) + "\n" + s.mod_id + "\n" + s.tab_key + "\n" + s.item_key;
}

// 重新从注册表构建当前层级的扇区；保留按身份匹配的悬停项与页码。
// Rebuild the current level's slices from the registry, keeping the hovered slice by identity and the page.
void RadialMenu::Rebuild(const std::string& lang) {
    auto& registry = ModRegistry::Instance();
    // 先记录版本再复制内容；构建期间的并发更新会在下一帧重新触发重建。
    // Record revisions before copying content so concurrent updates trigger another rebuild next frame.
    const auto revision = registry.GetRevision();
    const auto entriesRevision = HostConfigStore::Instance().RadialEntriesRevision();
    const std::string hovered = SliceIdentity(m_hovered);
    m_entries.clear();
    m_fixed.clear();
    m_modTitle.clear();
    m_modUnsaved = false;
    if (m_level == 2) {
        auto mods = registry.GetModsSnapshot();
        const std::size_t index = FindMod(mods, m_modId);
        if (index == SIZE_MAX || !mods[index].enabled) {
            // 模组已注销或禁用：回到第一层，收藏身份仍保留。
            // The mod was unregistered or disabled: return to level 1 while retaining its favorite identity.
            m_level = 1;
            m_modId.clear();
            m_page = 0;
        } else {
            mods = LoadModContent(index, lang);
            if (index < mods.size() && mods[index].mod_id == m_modId) {
                const auto& mod = mods[index];
                m_modTitle = DisplayName(mod);
                std::vector<RadialSlice> pinned, normal;
                for (const auto& tab : mod.tabs) {
                    if (tab.is_homepage) continue;
                    for (const auto& section : tab.sections) {
                        for (const auto& item : section.items) {
                            if (!IsQuickActionable(section, item)) continue;
                            RadialSlice slice = BuildItemSlice(mod, tab, item);
                            ((item.radial_flags & CRIMSON_RADIAL_PIN) ? pinned : normal).push_back(std::move(slice));
                        }
                    }
                }
                m_entries = std::move(pinned);
                m_entries.insert(m_entries.end(), std::make_move_iterator(normal.begin()), std::make_move_iterator(normal.end()));
                m_modUnsaved = mod.has_unsaved_changes && !HostConfigStore::Instance().GetSnapshot().auto_save;
            }
        }
    }
    if (m_level == 1) {
        registry.EnsureModListInfoLoaded(lang);
        const auto config = HostConfigStore::Instance().GetSnapshot();
        // 同一模组的多个控件收藏只加载一次内容，避免长收藏列表反复复制整张注册表。
        // Load each referenced mod once so a long list of control favorites does not repeatedly copy the entire registry.
        std::unordered_set<std::string> loadedMods;
        auto mods = registry.GetModsSnapshot();
        for (const auto& entry : config.radial_entries) {
            if (!loadedMods.insert(entry.mod_id).second) continue;
            const auto index = FindMod(mods, entry.mod_id);
            if (index == SIZE_MAX || !mods[index].enabled) continue;
            mods = LoadModContent(index, lang);
        }
        for (const auto& entry : config.radial_entries) {
            const auto index = FindMod(mods, entry.mod_id);
            if (index == SIZE_MAX || !mods[index].enabled) continue;
            const auto& mod = mods[index];
            RadialSlice slice;
            slice.mod_id = entry.mod_id;
            if (entry.item_key.empty()) {
                if (!HasQuickItems(mod)) continue;
                slice.kind = RadialSliceKind::Mod;
                slice.title = DisplayName(mod);
                slice.detail = mod.mod_author;
                if (!mod.mod_version.empty()) slice.value = "v" + mod.mod_version;
            } else {
                RadialSlice probe;
                probe.mod_id = entry.mod_id;
                probe.tab_key = entry.tab_key;
                probe.item_key = entry.item_key;
                std::size_t mi = 0, ti = 0, si = 0, ii = 0;
                if (!FindItem(mods, probe, mi, ti, si, ii)) continue;
                const auto& tab = mods[mi].tabs[ti];
                const auto& section = tab.sections[si];
                const auto& item = section.items[ii];
                if (!IsQuickActionable(section, item)) continue;
                slice = BuildItemSlice(mods[mi], tab, item);
            }
            m_modUnsaved |= mod.has_unsaved_changes && !config.auto_save;
            m_entries.push_back(std::move(slice));
        }
    }
    m_revision = revision;
    m_entriesRevision = entriesRevision;
    m_lang = lang;
    m_dirty = false;
    Paginate();
    for (auto it = m_icons.begin(); it != m_icons.end();) {
        const bool used = std::any_of(m_slices.begin(), m_slices.end(), [&](const auto& slice) { return slice.icon == it->second.source; });
        if (!used) it = m_icons.erase(it); else ++it;
    }
    int restored = -1;
    for (std::size_t i = 0; !hovered.empty() && i < m_slices.size(); ++i)
        if (SliceIdentity(static_cast<int>(i)) == hovered) restored = static_cast<int>(i);
    m_hovered = restored;
}

// [GameHTML] itemlist.thtml:88-106 RadialPageList：分页与返回不会改变物品槽的位置，八格全部用于控件。
// [GameHTML] itemlist.thtml:88-106 RadialPageList: paging and returning never displace items; all eight slots hold controls.
void RadialMenu::Paginate() {
    const std::size_t capacity = kMaxSlices - m_fixed.size();
    m_pageCount = std::max<std::size_t>(1, (m_entries.size() + capacity - 1) / capacity);
    m_page = std::min(m_page, m_pageCount - 1);
    m_slices.clear();
    const std::size_t begin = m_page * capacity;
    for (std::size_t i = begin; i < m_entries.size() && i < begin + capacity; ++i) m_slices.push_back(m_entries[i]);
    m_slices.insert(m_slices.end(), m_fixed.begin(), m_fixed.end());
}

// 切换内容后等待输入方向变化，防止未移动的鼠标或摇杆在新页上误触同位置条目。
// Await a direction change after replacing content so a stationary pointer cannot trigger a different item at the same position.
void RadialMenu::ResetPointer() noexcept {
    m_hovered = -1;
    m_cursorX = m_cursorY = 0.0f;
    m_awaitPointerMotion = true;
    m_wheelRemainder = 0.0f;
    m_guides.clear();
    m_valueIdentity.clear();
}

void RadialMenu::EnterMod(const std::string& modId, const std::string& lang) {
    m_level = 2;
    m_modId = modId;
    m_page = 0;
    m_hovered = -1;
    ResetPointer();
    Rebuild(lang);
}

void RadialMenu::GoBack(const std::string& lang) {
    const std::string previous = m_modId;
    m_level = 1;
    m_modId.clear();
    m_hovered = -1;
    m_page = 0;
    ResetPointer();
    Rebuild(lang);
    // 返回第一层时定位到刚才的模组所在页并保持悬停。
    // Returning to level 1 jumps to the page of the mod just left and keeps it hovered.
    for (std::size_t page = 0; page < m_pageCount; ++page) {
        m_page = page;
        Paginate();
        for (std::size_t i = 0; i < m_slices.size(); ++i)
            if (m_slices[i].kind == RadialSliceKind::Mod && m_slices[i].mod_id == previous) { m_hovered = static_cast<int>(i); return; }
    }
    m_page = 0;
    Paginate();
}

void RadialMenu::SetHovered(int index, ULONGLONG now, bool sound) {
    if (index >= static_cast<int>(m_slices.size())) index = -1;
    if (index == m_hovered) return;
    m_hovered = index;
    m_hoverTick = now;
    // [GameHTML] settingsview.html：焦点切换沿用菜单的导航音效。
    // [GameHTML] settingsview.html: focus changes reuse the menu's navigate sound.
    // [GameHTML] itemquickslotview2.html:222 focus-sound: ui_button_click_control（进入格时）。
    // [GameHTML] itemquickslotview2.html:222 focus-sound: ui_button_click_control when a slot is entered.
    if (index >= 0 && sound) audio::Play(CRIMSON_SOUND_SCROLL);
}

void RadialMenu::Rotate(int delta, ULONGLONG now) {
    if (m_slices.empty()) return;
    const int count = static_cast<int>(m_slices.size());
    const int start = m_hovered < 0 ? (delta > 0 ? -1 : 0) : m_hovered;
    SetHovered(((start + delta) % count + count) % count, now, true);
}

void RadialMenu::ChangePage(int delta, ULONGLONG now) {
    if (m_pageCount <= 1) return;
    const auto count = static_cast<int>(m_pageCount);
    m_page = static_cast<std::size_t>(((static_cast<int>(m_page) + delta) % count + count) % count);
    Paginate();
    ResetPointer();
    m_hoverTick = now;
    // [GameHTML] itemquickslotview2.html:125,126 QuickSlotSelectPrev/NextKeyGuide trigger-sound: ui__button__click__tick。
    // [GameHTML] itemquickslotview2.html:125,126 QuickSlotSelectPrev/NextKeyGuide trigger-sound: ui__button__click__tick.
    audio::Play(CRIMSON_SOUND_TICK);
}

bool RadialMenu::SaveActiveMod() {
    auto& registry = ModRegistry::Instance();
    const auto mods = registry.GetModsSnapshot();
    bool saved = false;
    for (std::size_t index = 0; index < mods.size(); ++index) {
        const auto& mod = mods[index];
        const bool included = m_level == 2 ? mod.mod_id == m_modId : std::any_of(m_entries.begin(), m_entries.end(),
            [&](const auto& entry) { return entry.mod_id == mod.mod_id; });
        if (included && mod.has_unsaved_changes) {
            if (!registry.SaveMod(index, mod.mod_id.c_str())) return false;
            saved = true;
        }
    }
    if (saved) HostConfigStore::Instance().RequestAsyncSave();
    return saved;
}

// [GameHTML] selection.thtml:226-228：拖动按原始步长吸附，只在数值变化时通知，松开后统一保存。
// [GameHTML] selection.thtml:226-228: dragging snaps to the original step, notifies on changes and saves once on release.
void RadialMenu::DragSlider(float ratio) {
    auto& registry = ModRegistry::Instance();
    const auto mods = registry.GetModsSnapshot();
    std::size_t mi = 0, ti = 0, si = 0, ii = 0;
    if (!std::isfinite(ratio) || !FindItem(mods, m_dragSlice, mi, ti, si, ii) || !mods[mi].enabled) { FinishDrag(); return; }
    const auto& section = mods[mi].tabs[ti].sections[si];
    const auto& item = section.items[ii];
    if (!IsQuickActionable(section, item) || (item.control_type != CRIMSON_CONTROL_SLIDER && item.control_type != CRIMSON_CONTROL_NUMBER)) {
        FinishDrag(); return;
    }
    const float number = SnapNumericStep(item.min_value + std::clamp(ratio, 0.0f, 1.0f) * (item.max_value - item.min_value),
        item.min_value, item.max_value, item.step);
    auto value = item.current_value;
    if (item.is_integer || value.type == CRIMSON_VALUE_INT) {
        value.type = CRIMSON_VALUE_INT;
        value.int_val = static_cast<std::int32_t>(std::lround(number));
        if (value.int_val == item.current_value.int_val) return;
    } else {
        value.type = CRIMSON_VALUE_FLOAT;
        value.float_val = number;
        if (value.float_val == item.current_value.float_val) return;
    }
    if (registry.ApplySettingChange(m_dragSlice.mod_id, m_dragSlice.tab_key, m_dragSlice.item_key, value)) {
        m_dragChanged = m_dirty = true;
        audio::Play(CRIMSON_SOUND_TICK);
    }
}

void RadialMenu::FinishDrag() {
    m_dragging = false;
    if (!m_dragChanged) return;
    m_dragChanged = false;
    auto& registry = ModRegistry::Instance();
    const auto mods = registry.GetModsSnapshot();
    const auto mi = FindMod(mods, m_dragSlice.mod_id);
    if (mi != SIZE_MAX && !mods[mi].managed_tabs.contains(m_dragSlice.tab_key)) {
        if (!registry.SaveMod(mi, m_dragSlice.mod_id.c_str())) {
            audio::Play(CRIMSON_SOUND_CANCEL);
            return;
        }
        if (m_dragSlice.mod_id != kHostModId) HostConfigStore::Instance().RequestAsyncSave();
    }
}

// 通过与完整菜单相同的 InteractWithItem 路径修改；按身份重新定位并在注册表内再次校验。
// Change values through the same InteractWithItem path as the full menu, re-resolving by identity and re-validating inside the registry.
bool RadialMenu::ApplyItem(const RadialSlice& slice, int direction) {
    auto& registry = ModRegistry::Instance();
    const auto mods = registry.GetModsSnapshot();
    std::size_t mi = 0, ti = 0, si = 0, ii = 0;
    if (!FindItem(mods, slice, mi, ti, si, ii) || !mods[mi].enabled) return false;
    const auto& section = mods[mi].tabs[ti].sections[si];
    const auto& item = section.items[ii];
    if (!IsQuickActionable(section, item)) return false;
    int delta = 0;
    switch (item.control_type) {
        // 开关、按钮与下拉的主操作沿用完整菜单的激活（delta 0），包括激活事件。
        // The primary action of toggles, buttons and dropdowns reuses the full menu's activation (delta 0), including the activated event.
        case CRIMSON_CONTROL_TOGGLE:
        case CRIMSON_CONTROL_BUTTON:
        case CRIMSON_CONTROL_KEYBIND:
        case CRIMSON_CONTROL_GAMEPAD_BIND:
            delta = 0;
            break;
        case CRIMSON_CONTROL_DROPDOWN:
            delta = direction;
            break;
        // 枚举按钮保留激活回调，方向输入仅修改选项。
        // Enum buttons retain their activation callback; directional input only changes the option.
        case CRIMSON_CONTROL_ENUM_BUTTON:
            delta = direction;
            break;
        case CRIMSON_CONTROL_SLIDER:
        case CRIMSON_CONTROL_NUMBER:
            delta = direction == 0 ? 1 : direction;
            break;
        default:
            return false;
    }
    if (!registry.InteractWithItem(mi, ti, si, ii, delta, nullptr,
                                   slice.mod_id.c_str(), slice.tab_key.c_str(), slice.item_key.c_str())) return false;
    // 轮盘切换/调节后立即保存，不弹出或提示保存确认。
    // Save immediately after toggling or adjusting in the wheel without a save confirmation prompt.
    if (!mods[mi].managed_tabs.contains(slice.tab_key)) {
        if (!registry.SaveMod(mi, slice.mod_id.c_str())) {
            m_dirty = true;
            return false;
        }
        if (slice.mod_id != kHostModId) HostConfigStore::Instance().RequestAsyncSave();
    }
    return true;
}

void RadialMenu::Activate(int index, int direction, const std::string& lang, ULONGLONG now) {
    if (index < 0 || static_cast<std::size_t>(index) >= m_slices.size()) return;
    const RadialSlice slice = m_slices[static_cast<std::size_t>(index)];
    switch (slice.kind) {
        case RadialSliceKind::Mod:
            // [GameHTML] quickslotitem.thtml:19,42 页签箭头 trigger-sound: ui__menu__tep（切换内容层级）。
            // [GameHTML] quickslotitem.thtml:19,42 the tab arrow trigger-sound: ui__menu__tep when the content level changes.
            audio::Play(CRIMSON_SOUND_TAB);
            EnterMod(slice.mod_id, lang);
            break;
        case RadialSliceKind::Item:
            // [GameHTML] itemquickslotview2.html:127,130 QuickSlotSelectKeyGuide trigger-sound: ui__button__click__a。
            // [GameHTML] itemquickslotview2.html:127,130 QuickSlotSelectKeyGuide trigger-sound: ui__button__click__a.
            if (ApplyItem(slice, direction)) {
                audio::Play(direction ? CRIMSON_SOUND_TICK : CRIMSON_SOUND_CONFIRM);
                m_valueIdentity = SliceIdentity(index);
                m_valueTick = now;
                m_valueDirection = direction < 0 ? -1 : 1;
                m_dirty = true;
            } else audio::Play(CRIMSON_SOUND_CANCEL);
            break;
    }
}

// 交换当前条目在轮盘中的次序，成功后焦点跟随到新槽位。
// Swap the highlighted entry's order in the wheel and keep focus on its new slot on success.
bool RadialMenu::MoveHovered(int delta, const std::string& lang, ULONGLONG now) {
    if (m_level != 1 || m_hovered < 0 || static_cast<std::size_t>(m_hovered) >= m_slices.size()) return false;
    const auto item = m_slices[m_hovered];
    if (!HostConfigStore::Instance().MoveRadialEntry({item.mod_id, item.tab_key, item.item_key}, delta)) return false;
    const std::size_t globalIndex = m_page * kMaxSlices + static_cast<std::size_t>(m_hovered);
    const std::size_t nextGlobal = delta < 0 ? globalIndex - 1 : globalIndex + 1;
    m_page = nextGlobal / kMaxSlices;
    Rebuild(lang);
    const int nextSlot = static_cast<int>(nextGlobal % kMaxSlices);
    m_hovered = nextSlot < static_cast<int>(m_slices.size()) ? nextSlot : -1;
    UpdateTooltip(now);
    audio::Play(CRIMSON_SOUND_NAVIGATE);
    return true;
}

void RadialMenu::Dispatch(OverlayAction action, const std::string& lang, ULONGLONG now) {
    const bool steps = m_hovered >= 0 && static_cast<std::size_t>(m_hovered) < m_slices.size() &&
        m_slices[m_hovered].kind == RadialSliceKind::Item && HasValueStep(m_slices[m_hovered].control);
    switch (action) {
        case OverlayAction::Activate: SetGuidePress(action, now); break;
        case OverlayAction::PrevTab:
        case OverlayAction::NextTab:
        case OverlayAction::RadialMovePrev:
        case OverlayAction::RadialMoveNext:
        case OverlayAction::RadialAdd:
        case OverlayAction::RadialRemove:
        case OverlayAction::RadialAddOrRemove:
        case OverlayAction::BackOrClose: SetGuidePress(action, now); break;
        // [GameHTML] itemquickslotview2.html:125-131：左右选择按钮拥有独立提示；数值调节复用该分组。
        // [GameHTML] itemquickslotview2.html:125-131: selection buttons own their prompts; value adjustment shares that group.
        case OverlayAction::NavLeft: if (steps) SetGuidePress(OverlayAction::RadialMovePrev, now); break;
        case OverlayAction::NavRight: if (steps) SetGuidePress(OverlayAction::RadialMoveNext, now); break;
        default: break;
    }
    switch (action) {
        case OverlayAction::RadialTrigger: Close(now); break;
        case OverlayAction::ToggleOpen:
            m_menuRequested = true;
            Close(now);
            break;
        case OverlayAction::BackOrClose:
            FinishDrag();
            m_holdActive = false;
            if (m_level == 2) { audio::Play(CRIMSON_SOUND_CANCEL); GoBack(lang); }
            else Close(now);
            break;
        // 轮盘内的 Alt+F4 只关闭轮盘，退出序列在输入交还游戏后补发。
        // Alt+F4 inside the wheel only closes the wheel; the quit sequence is replayed once input goes back to the game.
        case OverlayAction::QuitGame:
            Close(now);
            break;
        case OverlayAction::RadialAdd:
            m_addRequested = m_menuRequested = true;
            Close(now);
            break;
        // 轮盘内 T：悬停条目删除，否则与添加键相同。
        // T inside the wheel deletes the hovered entry and otherwise behaves like the add key.
        case OverlayAction::RadialAddOrRemove:
            if (m_level == 1 && m_hovered >= 0) {
                const auto item = m_slices[m_hovered];
                if (HostConfigStore::Instance().RemoveRadialEntry({item.mod_id, item.tab_key, item.item_key})) {
                    HostConfigStore::Instance().RequestAsyncSave();
                    ResetPointer();
                    Rebuild(lang);
                    audio::Play(CRIMSON_SOUND_CANCEL);
                }
                break;
            }
            m_addRequested = m_menuRequested = true;
            Close(now);
            break;
        case OverlayAction::RadialRemove:
            if (m_level == 1 && m_hovered >= 0) {
                const auto item = m_slices[m_hovered];
                if (HostConfigStore::Instance().RemoveRadialEntry({item.mod_id, item.tab_key, item.item_key})) {
                    HostConfigStore::Instance().RequestAsyncSave();
                    ResetPointer();
                    Rebuild(lang);
                    audio::Play(CRIMSON_SOUND_CANCEL);
                }
            }
            break;
        // [GameHTML] itemquickslotview2.html:127,130 QuickSlotSelectKeyGuide：轮盘内 Z 与 C 移动当前条目，数值改由 A 与 D 调节。
        // [GameHTML] itemquickslotview2.html:127,130 QuickSlotSelectKeyGuide: inside the wheel Z and C move the highlighted entry while A and D adjust its value.
        case OverlayAction::RadialMovePrev:
        case OverlayAction::RadialMoveNext: {
            const int delta = action == OverlayAction::RadialMovePrev ? -1 : 1;
            if (m_level == 1 && m_hovered >= 0) {
                MoveHovered(delta, lang, now);
                break;
            }
            // 外层轮盘以外没有可移动条目时，Z 与 C 继续用于旋转焦点。
            // Outside the outer wheel nothing is movable, so Z and C keep rotating focus.
            Rotate(delta, now);
            break;
        }
        case OverlayAction::SaveSettings:
            if (m_modUnsaved) {
                audio::Play(SaveActiveMod() ? CRIMSON_SOUND_CONFIRM : CRIMSON_SOUND_CANCEL);
                m_dirty = true;
            }
            break;
        case OverlayAction::Activate:
            if (m_hovered >= 0 && m_slices[m_hovered].kind == RadialSliceKind::Item && m_holdActive) m_modifiedWhileHeld = true;
            Activate(m_hovered, 0, lang, now);
            break;
        case OverlayAction::PrevTab: ChangePage(-1, now); break;
        case OverlayAction::NextTab: ChangePage(1, now); break;
        case OverlayAction::NavUp: Rotate(-1, now); break;
        case OverlayAction::NavDown: Rotate(1, now); break;
        case OverlayAction::NavLeft:
        case OverlayAction::NavRight: {
            const int direction = action == OverlayAction::NavLeft ? -1 : 1;
            if (steps) {
                if (m_holdActive) m_modifiedWhileHeld = true;
                Activate(m_hovered, direction, lang, now);
            }
            else Rotate(direction, now);
            break;
        }
        default: break;
    }
}

void RadialMenu::SetGuidePress(OverlayAction action, ULONGLONG now) noexcept {
    m_guidePressAction = action;
    m_guidePressTick = now;
}

bool RadialMenu::Update(const RadialInput& input, const std::string& lang, const ViewportMetrics& vp, ULONGLONG now) {
    if (!IsVisible()) return false;
    if (m_closing) {
        if (now >= m_closeTick && now - m_closeTick >= kDisappearMs) {
            Reset();
            return false;
        }
        return true;
    }
    if (m_dirty || lang != m_lang || ModRegistry::Instance().GetRevision() != m_revision ||
        HostConfigStore::Instance().RadialEntriesRevision() != m_entriesRevision) Rebuild(lang);
    m_blocked = input.blocked;
    m_mouseValid = input.mouse.valid;
    if (input.blocked) {
        // 弹窗占用期间松开的触发键不在弹窗退出后补执行。
        // A trigger released while a dialog owns input must not execute later when the dialog closes.
        m_holdActive = false;
        FinishDrag();
        return true;
    }
    m_gamepad = input.gamepad;
    const float cx = vp.viewW * 0.5f, cy = vp.viewH * 0.5f;
    const float boxScale = BoxScale(now);
    const float localMouseX = (input.mouse.x - cx) / boxScale;
    const float localMouseY = (input.mouse.y - cy) / boxScale;
    if (m_dragging) {
        if (input.mouse.valid && input.mouse.leftDown) DragSlider((localMouseX - m_dragLeft) / kGaugeWidth);
        else FinishDrag();
        if (input.actions.empty() && !input.mouse.rightClicked) {
            if (m_dirty) Rebuild(lang);
            return true;
        }
    }
    const auto mouseHoverSlice = [&] {
        // [GameCode] CrimsonDesert.exe RVA 0x128a1c1..0x128a28a：鼠标方向悬停只受 10px 中心死区约束，不因移出轮盘外缘而丢失焦点。
        // [GameCode] CrimsonDesert.exe RVA 0x128a1c1..0x128a28a: mouse directional hover uses only the 10px center deadzone and keeps focus past the outer rim.
        if (!input.mouse.valid) return -1;
        return OccupiedSlot(localMouseX, localMouseY, kMouseDeadzone);
    };
    const auto mouseClickSlice = [&] {
        const float dx = localMouseX, dy = localMouseY;
        // [GameCSS] templatecommon.css:1884 #QuikSlotTabbarBodyWrap 650px：左键点击只命中轮盘本体，不把屏幕角落当物品槽。
        // [GameCSS] templatecommon.css:1884 #QuikSlotTabbarBodyWrap 650px: left clicks hit the wheel body, never an unrelated screen corner.
        if (!input.mouse.valid || dx * dx + dy * dy > kRingBox * kRingBox * 0.25f) return -1;
        return OccupiedSlot(dx, dy, kMouseDeadzone);
    };
    OverlayAction guideAction = OverlayAction::None;
    if (input.mouse.valid) for (const auto& guide : m_guides)
        if (Widgets::HitTestKeyguide(guide, input.mouse.x, input.mouse.y)) { guideAction = guide.action; break; }
    const bool pointerMoved = input.mouse.valid && input.mouse.moved &&
        (input.mouse.x != m_lastMouseX || input.mouse.y != m_lastMouseY);
    const bool stickMoved = std::fabs(input.stickX - m_lastStickX) > 0.02f || std::fabs(input.stickY - m_lastStickY) > 0.02f;
    if (pointerMoved || stickMoved) m_awaitPointerMotion = false;
    m_lastMouseX = input.mouse.x; m_lastMouseY = input.mouse.y;
    m_lastStickX = input.stickX; m_lastStickY = input.stickY;
    const auto pointCursor = [&](float dx, float dy, float length) {
        const float distance = std::hypot(dx, dy);
        const float scale = distance > 0.0f ? std::min(length, kCursorLineMaxLength) / distance : 0.0f;
        m_cursorX = dx * scale; m_cursorY = dy * scale;
    };
    if (!m_awaitPointerMotion && pointerMoved && guideAction == OverlayAction::None) {
        SetHovered(mouseHoverSlice(), now, true);
        // [GameCode] CrimsonDesert.exe RVA 0x128a1f7..0x128a368：中心 10px 死区内隐藏，之外在 10..100px 平滑伸长。
        // [GameCode] CrimsonDesert.exe RVA 0x128a1f7..0x128a368: hidden inside the 10px center deadzone, smoothly extending across 10..100px outside.
        const float dist = std::hypot(localMouseX, localMouseY);
        pointCursor(localMouseX, localMouseY, dist < kMouseDeadzone ? 0.0f : dist);
    }
    const float stick = std::hypot(input.stickX, input.stickY);
    if (!m_awaitPointerMotion && input.gamepad && stick >= kStickDeadzone) {
        SetHovered(OccupiedSlot(input.stickX, -input.stickY, 0.0f), now, true);
        pointCursor(input.stickX, -input.stickY, kCursorStickMaxLength * std::min(stick, 1.0f));
    } else if (input.gamepad) {
        pointCursor(0.0f, 0.0f, 0.0f);
    }
    if (input.mouse.rightClicked) {
        Dispatch(OverlayAction::BackOrClose, lang, now);
        return true;
    }
    // 退出和翻页优先，避免同帧输入穿透到下一层；每次松开最多执行一次操作。
    // Exit and paging win over activation to prevent input leaking into the next level; a release executes at most one action.
    for (const auto action : input.actions) {
        if (action == OverlayAction::BackOrClose || action == OverlayAction::ToggleOpen ||
            action == OverlayAction::QuitGame ||
            action == OverlayAction::RadialTrigger || action == OverlayAction::RadialAdd || action == OverlayAction::RadialRemove ||
            action == OverlayAction::RadialAddOrRemove ||
            action == OverlayAction::RadialMovePrev || action == OverlayAction::RadialMoveNext ||
            action == OverlayAction::PrevTab || action == OverlayAction::NextTab) {
            Dispatch(action, lang, now);
            return true;
        }
    }
    if (input.mouse.leftClicked && guideAction != OverlayAction::None) {
        Dispatch(guideAction, lang, now);
        if (m_open && m_dirty) Rebuild(lang);
        return true;
    }
    if (m_holdActive && !input.triggerHeld) {
        m_holdActive = false;
        const bool alreadyModified = m_modifiedWhileHeld;
        m_modifiedWhileHeld = false;
        if (!alreadyModified && m_hovered >= 0) {
            const bool enterMod = m_slices[m_hovered].kind == RadialSliceKind::Mod;
            Activate(m_hovered, 0, lang, now);
            if (enterMod || !m_open) return true;
            if (m_dirty) Rebuild(lang);
        }
        Close(now);
        return true;
    }
    if (input.mouse.leftClicked) {
        const int index = mouseClickSlice();
        if (index >= 0) {
            SetHovered(index, now, false);
            const auto& slice = m_slices[index];
            const auto center = Polar(kSlotRadius, kTwoPi * index / kRingSlots);
            if (slice.gauge >= 0 && !slice.icon && std::fabs(localMouseY - center.y - kGaugeOffsetY) <= 12.0f &&
                std::fabs(localMouseX - center.x) <= kGaugeWidth * 0.5f + 10.0f) {
                m_dragSlice = slice;
                m_dragLeft = center.x - kGaugeWidth * 0.5f;
                m_dragging = true;
                if (m_holdActive) m_modifiedWhileHeld = true;
                DragSlider((localMouseX - m_dragLeft) / kGaugeWidth);
                if (!input.mouse.leftDown) FinishDrag();
                if (m_dirty) Rebuild(lang);
                return true;
            }
            const int level = m_level;
            Dispatch(OverlayAction::Activate, lang, now);
            if (level != m_level) return true;
        }
    }
    if (std::isfinite(input.mouse.wheelDelta)) m_wheelRemainder += input.mouse.wheelDelta;
    const int wheelSteps = static_cast<int>(std::clamp(m_wheelRemainder, -32.0f, 32.0f));
    m_wheelRemainder -= wheelSteps;
    for (int i = 0; i < std::abs(wheelSteps); ++i) {
        if (m_hovered >= 0 && m_slices[m_hovered].kind == RadialSliceKind::Item && HasValueStep(m_slices[m_hovered].control))
            Dispatch(wheelSteps > 0 ? OverlayAction::NavRight : OverlayAction::NavLeft, lang, now);
        else { ChangePage(wheelSteps > 0 ? -1 : 1, now); break; }
    }
    for (const auto action : input.actions) {
        const int level = m_level;
        Dispatch(action, lang, now);
        if (!m_open || level != m_level) break;
    }
    if (m_open && m_dirty) Rebuild(lang);
    return true;
}

void RadialMenu::ReleaseResources() {
    m_icons.clear();
    m_iconTarget = nullptr;
    m_fmtTitle.Reset();
    m_fmtTitleWrap.Reset();
    m_fmtTitleBottom.Reset();
    m_fmtValue.Reset();
    m_fmtCenterTitle.Reset();
    m_fmtCenterBody.Reset();
    m_fmtHeader.Reset();
    m_fmtLang.clear();
    m_fmtFamily.clear();
    m_ellipsized.clear();
}

// 使用菜单同一字体族创建居中文字格式，语言或字体变化时重建。
// Create centered text formats from the menu's font family, rebuilding on language or font changes.
void RadialMenu::EnsureFormats(const std::string& lang) {
    std::wstring family = FontLoader::Instance().ResolveFontFamilyForLanguage(lang);
    if (family.empty()) family = FontLoader::Instance().GetFallbackFontFamily(lang);
    if (m_fmtTitle && m_fmtLang == lang && m_fmtFamily == family) return;
    m_fmtTitle.Reset(); m_fmtValue.Reset(); m_fmtCenterTitle.Reset(); m_fmtCenterBody.Reset(); m_fmtHeader.Reset();
    m_ellipsized.clear();
    m_fmtLang = lang; m_fmtFamily = family;
    // 选字体交给语言字体栈：格式只引用栈，不再持有或探测字体集。
    // Face selection belongs to the language font stack: formats reference the stack instead of owning or probing a collection.
    // 格式按引用持有字体栈，缓存淘汰时正在使用的字面仍然有效。
    // Formats hold the stack by reference, so the faces in use stay valid when the cache entry is evicted.
    const auto fonts = FontStackCache::Instance().Get(lang);
    if (!fonts || !fonts->Size()) return;
    const auto make = [&](float size, bool wrap, Microsoft::WRL::ComPtr<gfx::TextFormat>& out) {
        gfx::TextFormatHolder format = gfx::CreateTextFormat();
        if (!format) return;
        format->SetFontSize(size);
        format->SetTextAlignment(gfx::TextAlign::Center);
        format->SetParagraphAlignment(gfx::ParagraphAlign::Center);
        format->SetWordWrapping(wrap ? gfx::TextWrap::Wrap : gfx::TextWrap::None);
        format->SetFonts(fonts);
        // 替换前先释放旧格式，与直接写入工厂输出的引用计数语义一致。
        // Release the previous format first so the reference count matches a direct factory write.
        out.Reset();
        out.Attach(format.release());
    };
    // [GameCSS] cdcommon_font.css:26,34：扇区标签 19px，数值与说明 17px；itemquickslotview2.css:58 中心提示名 28px。
    // [GameCSS] cdcommon_font.css:26,34: slice labels at 19px, values and captions at 17px; itemquickslotview2.css:58 puts the center tooltip name at 28px.
    make(19.0f, false, m_fmtTitle);
    // 设计需要：无图标扇区使用 19px 居中两行换行标签（虽然与游戏单行底对齐不同，但因无图标属于预期设计）。
    // Intentional design: icon-less slots use 19px two-line wrapped labels (differs from the game's icon-centric single-line layout by design).
    make(19.0f, true, m_fmtTitleWrap);
    if (m_fmtTitleWrap) m_fmtTitleWrap->SetWordWrapping(gfx::TextWrap::EmergencyBreak);
    make(19.0f, true, m_fmtTitleBottom);
    if (m_fmtTitleBottom) {
        m_fmtTitleBottom->SetWordWrapping(gfx::TextWrap::EmergencyBreak);
        m_fmtTitleBottom->SetParagraphAlignment(gfx::ParagraphAlign::Near);
    }
    make(17.0f, false, m_fmtValue);
    make(28.0f, true, m_fmtCenterTitle);
    make(17.0f, true, m_fmtCenterBody);
    // [GameHTML] tabbar.thtml:234 #QuickSlotHeaderText font-text-sub-white；[GameCSS] cdcommon_font.css:19：轮盘顶部标题使用 18px。
    // [GameHTML] tabbar.thtml:234 #QuickSlotHeaderText font-text-sub-white; [GameCSS] cdcommon_font.css:19: radial header uses 18px.
    make(18.0f, false, m_fmtHeader);
}

std::wstring RadialMenu::WrapTwoLines(const UiTheme& theme, const std::string& text, gfx::TextFormat* format, float maxWidth) {
    return WrapMaxLines(theme, text, format, maxWidth, 2u, L"…");
}

// 最多 N 行换行：在 maxWidth 内超出 maxLines 行时截断并加省略号，结果按文本、宽度与行数缓存。
// Wrap up to N lines: truncate with an ellipsis when exceeding maxLines within maxWidth, cached by text, width and line cap.
std::wstring RadialMenu::WrapMaxLines(const UiTheme& theme, const std::string& text, gfx::TextFormat* format,
                                      float maxWidth, std::uint32_t maxLines, const wchar_t* ellipsis) {
    std::wstring wide = Utf8ToWide(text);
    if (wide.empty() || !format) return wide;
    const wchar_t* suffix = ellipsis ? ellipsis : L"...";
    std::wstring key = wide;
    key += L'\x1f';
    key += std::to_wstring(static_cast<int>(maxWidth));
    key += L':';
    key += std::to_wstring(maxLines);
    key += suffix;
    if (const auto found = m_ellipsized.find(key); found != m_ellipsized.end()) return found->second;
    const auto fitsLines = [&](const std::wstring& candidate) -> bool {
        // 复用主题的排版缓存取行数；排版失败时按单行处理，与旧行为一致。
        // Reuse the theme's layout cache for the line count; a failed layout counts as one line, as before.
        gfx::TextLayoutHolder layout(theme.AcquireTextLayout(candidate, format, maxWidth, 1000.0f));
        if (!layout) return true;
        return layout->GetMetrics().lineCount <= maxLines;
    };
    std::wstring result = wide;
    if (!fitsLines(wide)) {
        std::size_t keep = wide.size();
        while (keep > 1) {
            --keep;
            if (keep > 0 && IS_LOW_SURROGATE(wide[keep]) && IS_HIGH_SURROGATE(wide[keep - 1])) --keep;
            while (keep > 1 && wide[keep - 1] == L' ') --keep;
            result = wide.substr(0, keep) + suffix;
            if (fitsLines(result)) break;
        }
    }
    if (m_ellipsized.size() > 512) m_ellipsized.clear();
    m_ellipsized.emplace(std::move(key), result);
    return result;
}

// 超出宽度时截断并加省略号，结果按文本与宽度缓存。
// Truncate with an ellipsis when too wide, caching the result by text and width.
std::wstring RadialMenu::Ellipsize(const UiTheme& theme, const std::string& text, gfx::TextFormat* format, float maxWidth) {
    std::wstring wide = Utf8ToWide(text);
    if (wide.empty() || !format) return wide;
    std::wstring key = wide;
    key += L'\x1f';
    key += std::to_wstring(static_cast<int>(maxWidth));
    key += format == m_fmtTitle.Get() ? L't' : L'v';
    if (const auto found = m_ellipsized.find(key); found != m_ellipsized.end()) return found->second;
    std::wstring result = wide;
    if (theme.MeasureTextWidth(wide, format, 4000.0f) > maxWidth) {
        std::size_t keep = wide.size();
        while (keep > 1) {
            --keep;
            if (keep > 0 && IS_LOW_SURROGATE(wide[keep]) && IS_HIGH_SURROGATE(wide[keep - 1])) --keep;
            result = wide.substr(0, keep) + L"…";
            if (theme.MeasureTextWidth(result, format, 4000.0f) <= maxWidth) break;
        }
    }
    if (m_ellipsized.size() > 512) m_ellipsized.clear();
    m_ellipsized.emplace(std::move(key), result);
    return result;
}

    // [GameHTML] itemquickslotview2.html:110-135 与 itemlist.thtml:88-106：独立导航、调节、执行、保存与返回提示。
    // [GameHTML] itemquickslotview2.html:110-135 and itemlist.thtml:88-106: independent navigation, adjustment, activation, save and back prompts.
void RadialMenu::LayoutGuides(const UiTheme& theme, const ViewportMetrics& vp, const std::string& lang) {
    m_guides.clear();
    const auto add = [&](OverlayAction action, unsigned vk, unsigned pad, const std::string& label,
                         bool compact = false) {
        KeyguideButton guide;
        const auto icon = m_gamepad ? PadIconRectForBit(std::countr_zero(pad)) : KeyIconRectForVK(vk);
        guide.iconAtlas = m_gamepad ? AtlasId::Keyguide00 : AtlasId::Keyguide01;
        guide.iconSrc = {icon.x, icon.y, icon.x + icon.w, icon.y + icon.h};
        guide.label = Utf8ToWide(label);
        guide.action = action;
        guide.radialCompact = compact;
        m_guides.push_back(std::move(guide));
    };
    auto& tr = I18nManager::Instance();
    // 与设置页一致：可调控件只显示一条合并图标提示，键盘取 A/D，手柄取十字左右。
    // Matching the settings page: adjustable controls show one combined icon prompt, A/D on keyboard and D-pad left and right on a controller.
    const auto addSprite = [&](const SpriteInfo& sprite, const std::string& label) {
        KeyguideButton guide;
        guide.iconAtlas = sprite.atlas;
        // 精灵目录的源矩形仍是平台矩形类型，此处按四边取值转为绘制目标的矩形。
        // The sprite catalog's source rect is still a platform rect, so map its edges onto the drawing target's rect.
        guide.iconSrc = gfx::MakeRect(sprite.rect.left, sprite.rect.top, sprite.rect.right, sprite.rect.bottom);
        guide.label = Utf8ToWide(label);
        guide.radialCompact = true;
        m_guides.push_back(std::move(guide));
    };
    if (m_hovered >= 0 && static_cast<std::size_t>(m_hovered) < m_slices.size()) {
        const auto& item = m_slices[m_hovered];
        // [GameHTML] itemquickslotview2.html:127,130 调节提示复用设置页图标与 cmm_key_adjust 文案。
        // [GameHTML] itemquickslotview2.html:127,130 the adjustment prompt reuses the settings page icon and the cmm_key_adjust label.
        if (item.kind == RadialSliceKind::Item && HasValueStep(item.control)) {
            addSprite(GetSpriteInfo(m_gamepad ? SpriteId::Pad_Dpad_LeftRight : SpriteId::Key_A_D),
                tr.GetText("cmm_key_adjust", "Adjust"));
        }
        // 激活键与设置页一致显示 F，回车仍然是等效别名。
        // Activation shows F like the settings page while Enter remains an equivalent alias.
        add(OverlayAction::Activate, 'F', XINPUT_GAMEPAD_A,
            item.kind != RadialSliceKind::Item ? tr.GetText("cmm_key_select", "Select") :
            item.control == CRIMSON_CONTROL_TOGGLE ? tr.GetText("cmm_key_toggle", "Toggle") : tr.GetText("cmm_key_confirm", "Confirm"), true);
    }
    if (m_level == 1) {
        // 键盘 T 同时承担添加与删除，因此提示随悬停状态切换；手柄仍是 X 添加、Y 删除。
        // The keyboard's T both adds and removes, so the prompt follows the hover state; the pad keeps X to add and Y to remove.
        if (m_hovered >= 0) {
            add(OverlayAction::RadialRemove, 'T', XINPUT_GAMEPAD_Y, tr.GetText("cmm_radial_remove", "Remove"), true);
        } else {
            add(OverlayAction::RadialAddOrRemove, 'T', XINPUT_GAMEPAD_X, tr.GetText("cmm_radial_add", "Add"), true);
        }
        if (m_hovered >= 0) {
            // 键盘 Z 与 C 在轮盘内移动高亮条目；手柄的十字键只用于切换高亮，没有移动绑定。
            // The keyboard's Z and C move the highlighted wheel entry; the controller's D-pad only switches highlight and holds no move binding.
            if (!m_gamepad) {
                add(OverlayAction::RadialMovePrev, 'Z', XINPUT_GAMEPAD_DPAD_UP, tr.GetText("cmm_radial_move_prev", "Move Forward"), true);
                add(OverlayAction::RadialMoveNext, 'C', XINPUT_GAMEPAD_DPAD_DOWN, tr.GetText("cmm_radial_move_next", "Move Backward"), true);
            }
        }
    }
    add(OverlayAction::BackOrClose, VK_ESCAPE, XINPUT_GAMEPAD_B,
        m_level == 2 ? tr.GetText("cmm_key_back", "Back") : tr.GetText("cmm_key_close", "Close"));
    // [GameCSS] keyguide.css:1-9 keyguide-horizontal-section right-sticky：底部提示从右边缘向左排列，高 40px，避免与轮盘及中心信息重叠。
    // [GameCSS] keyguide.css:1-9 keyguide-horizontal-section right-sticky: 40px footer prompts align inward from the right edge without overlapping the wheel.
    float right = vp.viewW - 125.0f;
    for (auto it = m_guides.rbegin(); it != m_guides.rend(); ++it) {
        const float width = Widgets::MeasureKeyguideButton(theme, *it);
        it->bounds = {right - width, vp.KeyguideY(), right, vp.KeyguideY() + 40.0f};
        right -= width;
    }
    if (m_pageCount > 1) {
        // [GameCSS] templatecommon.css:1882,1911：页签栏位于环心上方 380px，左右键 40px。
        // [GameCSS] templatecommon.css:1882,1911: the header sits 380px above the wheel center with 40px side keys.
        add(OverlayAction::PrevTab, 'Q', XINPUT_GAMEPAD_LEFT_SHOULDER, "");
        m_guides.back().bounds = {vp.viewW * 0.5f - 265.0f, vp.viewH * 0.5f - 400.0f, vp.viewW * 0.5f - 225.0f, vp.viewH * 0.5f - 360.0f};
        add(OverlayAction::NextTab, 'E', XINPUT_GAMEPAD_RIGHT_SHOULDER, "");
        m_guides.back().bounds = {vp.viewW * 0.5f + 225.0f, vp.viewH * 0.5f - 400.0f, vp.viewW * 0.5f + 265.0f, vp.viewH * 0.5f - 360.0f};
    }
}

void RadialMenu::Render(gfx::Surface* dc, const UiTheme& theme, const ViewportMetrics& vp,
                        const std::string& lang, ULONGLONG now) {
    if (!dc || !IsVisible()) return;
    EnsureFormats(lang);
    UpdateTooltip(now);
    if (m_iconTarget != dc) { m_icons.clear(); m_iconTarget = dc; }
    LayoutGuides(theme, vp, lang);
    const gfx::Matrix previous = dc->GetTransform();
    const auto previousAntialias = dc->GetAntialiasMode();
    const auto base = gfx::Matrix::Scale(vp.scale, vp.scale) * gfx::Matrix::Translation(vp.originX, vp.originY);
    const float cx = vp.viewW * 0.5f, cy = vp.viewH * 0.5f;
    const float rootAlpha = DimAlpha(now), alpha = Alpha(now) * rootAlpha;
    const float scale = BoxScale(now);
    const auto wheel = gfx::Matrix::Scale(scale, scale) * gfx::Matrix::Translation(cx, cy) * base;
    auto& assets = OverlayAssets::Instance();
    dc->SetTransform(base);
    dc->SetAntialiasMode(false);
    // [GameHTML] itemquickslotview2.html:37-41 #MainMenuDimmed：原生噪点暗角独立于轮盘缩放。
    // [GameHTML] itemquickslotview2.html:37-41 #MainMenuDimmed: the native noise vignette is independent of wheel scaling.
    assets.DrawRadialBackdrop(dc, {-vp.originX / vp.scale, -vp.originY / vp.scale,
        vp.viewW + vp.originX / vp.scale, vp.viewH + vp.originY / vp.scale},
        rootAlpha * HostConfigStore::Instance().GetSnapshot().radial_background_opacity * .01f);
    const auto beginGroup = [&](float opacity) {
        // 绘制目标的图层只接受不透明度，全屏内容范围由当前裁剪覆盖。
        // The drawing target's layer takes the opacity alone; the full-screen content range is implied by the clip.
        dc->PushLayer(std::clamp(opacity, 0.0f, 1.0f));
    };
    if (alpha > 0.0f) {
        const bool fading = alpha < 0.999f;
        if (fading) beginGroup(alpha);
        dc->SetTransform(wheel);
        // [GameCSS] templatecommon.css:1893 .quickslot-item-list-bg-8：650px 原图已经预乘 #333030。
        // [GameCSS] templatecommon.css:1893 .quickslot-item-list-bg-8: the 650px original is precomposed with #333030.
        assets.DrawSprite(dc, SpriteId::ItemQuickslot_Wash, {-325, -325, 325, 325});
        const float elapsed = static_cast<float>(now > m_hoverTick ? now - m_hoverTick : 0);
        // [GameCSS] itemquickslotview2.css:167-170 focus_in：焦点背景使用对应序列动画；现有缩放与延迟须按序列表审阅。
        // [GameCSS] itemquickslotview2.css:167-170 focus_in: the focus background uses its sequencer animation; the current scale and delay require sequencer review.
        const float focusScale = elapsed < 50 ? 0.9f + 0.11f * OutSine(elapsed / 50) :
            1.01f - 0.01f * std::clamp((elapsed - 50) / 50, 0.0f, 1.0f);
        const float focusAlpha = std::clamp((elapsed - 60.0f / 3.6f) / (120.0f / 3.6f), 0.0f, 1.0f);
        const float step = kTwoPi / kRingSlots;
        for (std::size_t i = 0; i < kRingSlots; ++i) {
            const bool occupied = i < m_slices.size();
            const bool hovered = occupied && static_cast<int>(i) == m_hovered;
            // [GameCSS] itemquickslotview2.css:176-200：未装备槽只有环底，选中态底板与悬停金边为独立图层。
            // [GameCSS] itemquickslotview2.css:176-200: idle slots use the ring base; the selected plate and hover rim are separate layers.
            dc->SetTransform(gfx::Matrix::Rotation(45.0f * static_cast<float>(i)) * wheel);
            if (occupied && m_slices[i].checked)
                assets.DrawSprite(dc, SpriteId::Quickslot_Segment, {-116, -kSlotRadius - 82.5f, 116, -kSlotRadius + 82.5f});
            if (hovered && focusAlpha > 0) {
                dc->SetTransform(gfx::Matrix::Scale(focusScale, focusScale, {0, -kSlotRadius}) *
                    gfx::Matrix::Rotation(45.0f * static_cast<float>(i)) * wheel);
                assets.DrawSprite(dc, SpriteId::Quickslot_SegmentFocus, {-116, -kSlotRadius - 76, 116, -kSlotRadius + 76}, focusAlpha);
            }
            dc->SetTransform(wheel);
            const auto center = Polar(kSlotRadius, step * i);
            if (!occupied) {
                // 设计需要：游戏原生空槽叠加默认类别箭头（佣兵、装备等），但模组轮盘没有对应图标，
                // 故刻意不绘制默认箭头叠层，仅保留原生环底暗盘；此差异为预期设计。
                // Intentional design: the game overlays a default category arrow on empty slots (mercenaries, gear, etc.),
                // whereas the mod wheel has no matching icons, so the default arrow overlay is intentionally omitted.
                continue;
            }
            const auto& slice = m_slices[i];
            if (slice.icon) {
                auto& cached = m_icons[slice.icon.get()];
                if (!cached.bitmap) {
                    cached.source = slice.icon;
                    const auto& icon = *slice.icon;
                    // 位图含右侧阴影列，因此宽度为图标两倍而跨距为图标宽度八字节。
                    // The bitmap carries the shadow column, so it is twice the icon width while the pitch is eight bytes per icon pixel.
                    dc->CreateBitmap(icon.width * 2u, icon.height, icon.bgra_with_shadow.data(), icon.width * 8u, &cached.bitmap);
                }
                if (cached.bitmap) {
                    // 设计需要：带图标扇区为下方最多两行标题留出不重叠空间，图标收紧至 64px 并上移至 center.y - 12，
                    // 避免原先 92px 居中图标底部(+46)与标题(+34..+82)重叠及标题溢出扇区；选项切换仍沿用 :331-352 动画。
                    // Intentional design: icon slices size the icon to 64px centered at center.y - 12 so the two-line title below never overlaps or overflows the wedge; option changes still use :331-352.
                    const bool changing = SliceIdentity(static_cast<int>(i)) == m_valueIdentity && HasValueStep(slice.control);
                    const float t = static_cast<float>(now > m_valueTick ? now - m_valueTick : 0) / kSelectMs;
                    const float iconScale = changing ? SelectKeyframeScale(t) : 1.0f;
                    const float fit = 64.0f * iconScale / std::max(slice.icon->width, slice.icon->height);
                    const float w = slice.icon->width * fit, h = slice.icon->height * fit;
                    const float offset = changing ? 64.0f * SelectKeyframeOffset(t, m_valueDirection) : 0.0f;
                    const float iconCenterY = center.y - 12.0f;
                    dc->DrawBitmap(cached.bitmap.Get(), {center.x + offset - w / 2, iconCenterY - h / 2, center.x + offset + w / 2, iconCenterY + h / 2},
                        {0, 0, static_cast<float>(slice.icon->width), static_cast<float>(slice.icon->height)},
                        changing ? shader::NativeTextureOpacity(SelectKeyframeAlpha(t)) : 1.0f);
                }
                // [GameCSS] itemquickslotview2.css:398 .quickslot-item-selector：圆点位于图标上方（center.y - 50），与 64px 图标(-44..+20)无重叠。
                // [GameCSS] itemquickslotview2.css:398 .quickslot-item-selector: dots sit above the icon at center.y - 50 without overlapping the 64px icon (-44..+20).
                RenderContext dots{};
                dots.dc = dc; dots.theme = &theme;
                Widgets::RenderSelectionDots(dots, center.x, center.y - 50,
                    slice.control == CRIMSON_CONTROL_TOGGLE ? 2 : slice.optionCount,
                    slice.control == CRIMSON_CONTROL_TOGGLE ? (slice.checked ? 1 : 0) : static_cast<int>(slice.optionIndex));
                // 设计需要：带图标时标题位于图标下方(+24..+72)，使用与无图标扇区相同的 136px 最多两行换行策略，且完全落在扇区边界内。
                // Intentional design: place the two-line wrapped title below the icon (+24..+72) with the same 136px wrap rule, staying inside the wedge bounds.
                const auto titleRect = gfx::MakeRect(center.x - 68, center.y + 24, center.x + 68, center.y + 72);
                theme.DrawTextShadowed(dc, WrapTwoLines(theme, slice.title, m_fmtTitleBottom.Get(), 136), m_fmtTitleBottom.Get(), titleRect,
                    hovered ? theme.SliceFocus() : theme.White());
            } else if (slice.kind == RadialSliceKind::Mod) {
                // 设计需要：模组扇区没有图标，且刻意不叠加默认类别箭头，
                // 因此将标题移至扇区中心并支持最多两行换行；虽然与游戏底部单行位置不同，但是预期设计。
                // Intentional design: mod slices have no icons and intentionally omit the default category arrow,
                // so the title is centered in the slice with up to two wrapped lines; this differs from the game's bottom single-line layout by design.
                const auto titleRect = gfx::MakeRect(center.x - 68, center.y - 26, center.x + 68, center.y + 26);
                theme.DrawTextShadowed(dc, WrapTwoLines(theme, slice.title, m_fmtTitleWrap.Get(), 136), m_fmtTitleWrap.Get(), titleRect,
                    hovered ? theme.SliceFocus() : theme.White());
            } else {
                // 设计需要：无图标控件扇区没有预留图标区，故按“上方最多两行标题 + 下方数值与控件”居中排布；
                // 虽然与游戏原生给图标留位的底标题布局不同，但是预期设计。
                // Intentional design: icon-less control slices reserve no icon area, so they stack a two-line title above
                // the value and control centered in the slice; this differs from the game's icon-centric layout by design.
                const auto titleRect = gfx::MakeRect(center.x - 68, center.y - 50, center.x + 68, center.y + 2);
                theme.DrawTextShadowed(dc, WrapTwoLines(theme, slice.title, m_fmtTitleWrap.Get(), 136), m_fmtTitleWrap.Get(), titleRect,
                    hovered ? theme.SliceFocus() : theme.White());
                // [GameCSS] selection.css:14、cdcommon_font.css:26：选项与数值居中，17px字幕不随悬停缩放。
                // [GameCSS] selection.css:14 and cdcommon_font.css:26: centered options and values, with static 17px captions during hover.
                theme.DrawTextShadowed(dc, Ellipsize(theme, slice.value, m_fmtValue.Get(), 130), m_fmtValue.Get(),
                    {center.x - 65, center.y + 4, center.x + 65, center.y + 26}, theme.White());
                if (slice.gauge >= 0) {
                    // [GameCSS] gauge.css:14-17：5px高轨道及11×19游标；宽度按扇区弦宽收窄至 kGaugeWidth 以防越界。
                    // [GameCSS] gauge.css:14-17: 5px track and 11x19 thumb; width narrowed to kGaugeWidth to fit cleanly inside the slice.
                    assets.DrawGauge(dc, {center.x - kGaugeWidth * 0.5f, center.y + kGaugeOffsetY - 2.5f,
                        center.x + kGaugeWidth * 0.5f, center.y + kGaugeOffsetY + 2.5f}, slice.gauge,
                        theme.GaugeFill(), theme.GaugeBorder(), theme.GaugeBack());
                } else if (slice.optionCount || slice.control == CRIMSON_CONTROL_TOGGLE) {
                    // [GameHTML] selection.thtml:147-170 CommonBoolSliderWithText：ON、OFF和枚举共用选中圆点。
                    // [GameHTML] selection.thtml:147-170 CommonBoolSliderWithText: ON, OFF and enums share selection dots.
                    RenderContext dots{};
                    dots.dc = dc; dots.theme = &theme;
                    Widgets::RenderSelectionDots(dots, center.x, center.y + kGaugeOffsetY,
                        slice.control == CRIMSON_CONTROL_TOGGLE ? 2 : slice.optionCount,
                        slice.control == CRIMSON_CONTROL_TOGGLE ? (slice.checked ? 1 : 0) : static_cast<int>(slice.optionIndex));
                }
            }
        }
        dc->SetTransform(wheel);
        // [GameHTML] itemquickslotview2.html:135-142：指针在中心信息之前绘制，关闭时随本体保留。
        // [GameHTML] itemquickslotview2.html:135-142: draw the pointer before the center information and retain it through the body exit.
        const float length = std::hypot(m_cursorX, m_cursorY);
        if (length >= 1) {
            // [GameCSS] itemquickslotview2.css:474-477：线、尖端、中心点各自使用真实盒与贴图尺寸。
            // [GameCSS] itemquickslotview2.css:474-477: line, tip and center use their native boxes and image sizes.
            const CursorGeometry cursor = CursorLayout(length);
            // 恢复贴图：线、尖端与中心点各自的原生盒与贴图尺寸；
            // 旋转由实例携带的 UV 基底精确给出，因此 9px 平铺线与箭头贴图不再退化成包围框。
            // Sprites are back: the line, tip and centre keep their native boxes and image sizes, and the rotation
            // comes exactly from the instance's UV basis, so the 9px tiled line and the arrow no longer collapse
            // into a bounding box.
            dc->SetTransform(gfx::Matrix::Rotation(std::atan2(m_cursorY, m_cursorX) * 180 / std::numbers::pi_v<float>) * wheel);
            // [GameCSS] itemquickslotview2.css:474 线宽 9px，background-size 270px 9px，background-repeat:repeat-x。
            // [GameCSS] itemquickslotview2.css:474 line height 9px, background-size 270px 9px and background-repeat:repeat-x.
            // [GameCSS] itemquickslotview2.css:476 .radial-cursor-tip 为线节点的子元素，随线一起旋转。
            // [GameCSS] itemquickslotview2.css:476 .radial-cursor-tip is a child of the line node and rotates with it.
            // 贴图恢复：旋转现在由实例的 UV 基底精确给出，9px 平铺线与箭头在任意角度都不再退化成包围框。
            // Sprites are back: the rotation now comes exactly from the instance's UV basis, so the 9px tiled line and
            // the arrow never collapse into a bounding box at any angle.
            assets.DrawBitmapHead(dc, assets.RadialCursorLine(), cursor.line, kCursorLineTileWidth);
            assets.DrawBitmapHead(dc, m_hovered >= 0 ? assets.RadialCursorArrow() : assets.RadialCursorTip(),
                cursor.tip);
            dc->SetTransform(wheel);
            // [GameCSS] itemquickslotview2.css:475：中心点与线属于不同节点，在环坐标中绘制并独立于指针方向。
            // [GameCSS] itemquickslotview2.css:475: the center is separate from the line and draws in wheel space without pointer rotation.
            assets.DrawBitmapHead(dc, assets.RadialCursorPoint(), cursor.point);
        }
        // [GameCSS] itemquickslotview2.css:51-70：270×280中心信息盒、28px名称、250px分隔线和居中数值。
        // [GameCSS] itemquickslotview2.css:51-70: 270x280 center information box, 28px name, 250px separator and centered values.
        const float tooltipAlpha = shader::NativeTextureOpacity(TooltipOpacity(now));
        if (tooltipAlpha > 0) {
            const bool tooltipFading = tooltipAlpha < .999f;
            if (tooltipFading) beginGroup(tooltipAlpha);
            dc->PushAxisAlignedClip({-135, -140, 135, 140});
            theme.DrawTextShadowed(dc, Utf8ToWide(m_tooltipSlice.title), m_fmtCenterTitle.Get(), {-135, -88, 135, -12}, theme.White());
            assets.DrawNativeGlow(dc, OverlayAssets::NativeGlow::ItemTooltipLine, {-125, 17, 125, 18}, shader::NativeTextureOpacity(.05f));
            theme.DrawTextShadowed(dc, Utf8ToWide(m_tooltipSlice.value), m_fmtCenterBody.Get(), {-125, 25, 125, 50}, theme.White());
            if (!m_tooltipSlice.detail.empty()) theme.DrawTextShadowed(dc, WrapMaxLines(theme, m_tooltipSlice.detail, m_fmtCenterBody.Get(), 250.0f, 2u, L"..."), m_fmtCenterBody.Get(), {-125, 55, 125, 125}, theme.TextDim());
            dc->PopAxisAlignedClip();
            if (tooltipFading) dc->PopLayer();
        }
        if (fading) dc->PopLayer();
    }
    dc->SetTransform(base);
    const float headerAlpha = HeaderAlpha(now) * rootAlpha;
    if (headerAlpha > 0) {
        const bool fading = headerAlpha < .999f;
        if (fading) beginGroup(headerAlpha);
        const float rune = m_closing ? 1.0f : Ramp(now > m_openTick ? now - m_openTick : 0, 217, [](float t) { return t; });
        assets.DrawRadialHeaderChrome(dc, {cx, cy}, 1.0f, rune);
        const std::string heading = m_level == 2 ? m_modTitle : I18nManager::Instance().GetText("cmm_radial_title", "Quick Menu");
        gfx::TextFormat* headerFmt = m_fmtHeader ? m_fmtHeader.Get() : m_fmtCenterTitle.Get();
        // [GameCSS] templatecommon.css:1882,1911：标题位于轮盘上方 380px 安全区，避免与 12 点钟扇区重叠。
        // [GameCSS] templatecommon.css:1882,1911: the header sits in the 380px safe zone above the wheel without overlapping the 12 o'clock sector.
        theme.DrawTextShadowed(dc, Ellipsize(theme, heading, headerFmt, 430), headerFmt,
            {cx - 215.0f, cy - 405.0f, cx + 215.0f, cy - 355.0f}, theme.White());
        if (m_pageCount > 1) {
            // [GameHTML] selection.thtml:174-176 CommonItemSelector max-item-by-page="10"：复用游戏原生页码圆点，每组最多显示 10 个圆点。
            // [GameHTML] selection.thtml:174-176 CommonItemSelector max-item-by-page="10": reuse the game's native page dots, showing at most 10 dots per group.
            RenderContext pageDots{};
            pageDots.dc = dc;
            pageDots.theme = &theme;
            // [GameCSS] templatecommon.css:1882：页码圆点位于标题栏下方、环盘上方安全区（cy - 344px）。
            // [GameCSS] templatecommon.css:1882: page dots sit below the header and above the wheel wash (cy - 344px).
            Widgets::RenderSelectionDots(pageDots, cx, cy - 344.0f, m_pageCount, static_cast<int>(m_page));
        }
        if (fading) dc->PopLayer();
    }
    if (rootAlpha > 0) {
        const bool fading = rootAlpha < .999f;
        if (fading) beginGroup(rootAlpha);
        RenderContext ctx{};
        ctx.dc = dc; ctx.theme = &theme; ctx.viewport = vp; ctx.langCode = lang;
        ctx.device = m_gamepad ? InputDevice::Gamepad : InputDevice::KeyboardMouse;
        ctx.mouseValid = m_mouseValid && !m_gamepad; ctx.mouseX = m_lastMouseX; ctx.mouseY = m_lastMouseY;
        ctx.keyguidesInteractive = m_open && !m_blocked;
        for (const auto& guide : m_guides) {
            // [GameCSS] keyguide.css:1-9：轮盘操作提示复用右下角标准按键提示条，避免与轮盘扇区及中心详情重叠。
            // [GameCSS] keyguide.css:1-9: wheel prompts use the standard bottom-right keyguide bar without overlapping sectors or center details.
            Widgets::RenderKeyguideButton(ctx, guide);
        }
        if (fading) dc->PopLayer();
    }
    dc->SetAntialiasMode(previousAntialias);
    dc->SetTransform(previous);
}

// 每帧绘制轮盘：收集与菜单相同的输入快照（独立弹窗占用时跳过），推进状态机后绘制轮盘与光标。
// Per-frame radial pass: gather the same input snapshot as the menu (skipped while a standalone dialog owns input), advance the state machine, then draw the wheel and cursor.
bool UiController::RenderRadial(gfx::Surface* dc, float screenWidth, float screenHeight, const std::string& language) {
    if (!m_radial.IsVisible()) return false;
    if (!dc || screenWidth <= 0.0f || screenHeight <= 0.0f) return true;
    m_theme.EnsureResources(dc, m_selfModule, language);
    auto& input = OverlayInput::Instance();
    float clientW = screenWidth, clientH = screenHeight;
    RECT client{};
    if (const auto window = input.GetAttachedWindow(); window && IsWindow(window) && GetClientRect(window, &client) &&
        client.right > 0 && client.bottom > 0) {
        clientW = static_cast<float>(client.right);
        clientH = static_cast<float>(client.bottom);
    }
    const auto vp = ComputeViewportMetrics(screenWidth, screenHeight, clientW, clientH, GetUiContentScale());
    const auto config = HostConfigStore::Instance().GetSnapshot();
    const auto device = config.force_gamepad_ui ? InputDevice::Gamepad : input.GetActiveDevice();
    RadialInput frame;
    frame.blocked = m_dialogBlocking || ModRegistry::Instance().GetActiveDialog() != nullptr ||
        Overlay::Instance().IsOpen() || Overlay::Instance().IsClosing();
    // 完整菜单同时打开时由菜单消费输入，轮盘只完成淡出。
    // When the full menu is open at the same time it consumes input and the radial only finishes its fade.
    if (!frame.blocked && m_radial.IsOpen() && !Overlay::Instance().IsOpen() && !Overlay::Instance().IsClosing()) {
        frame.actions = input.ConsumePendingActions();
        input.ConsumeShortcutPresses();
        frame.mouse = input.GetMouseStateAndClearEvents();
        frame.mouse.x = vp.ScreenToVirtualX(frame.mouse.x);
        frame.mouse.y = vp.ScreenToVirtualY(frame.mouse.y);
    }
    frame.triggerHeld = input.IsRadialTriggerHeld();
    const auto stick = input.GetRadialStick();
    frame.stickX = stick.x;
    frame.stickY = stick.y;
    frame.gamepad = device == InputDevice::Gamepad;
    const ULONGLONG now = GetTickCount64();
    if (!frame.blocked && m_radial.IsOpen() && frame.mouse.clickEffect.pending) {
        m_clickEffect.Start(frame.mouse.clickEffect.x, frame.mouse.clickEffect.y, frame.mouse.clickEffect.tick);
    }
    const bool visible = m_radial.Update(frame, language, vp, now);
    if (!visible) return false;
    m_radial.Render(dc, m_theme, vp, language, now);
    if (m_radial.IsOpen() && !frame.blocked && frame.mouse.valid) {
        // [GameHTML] gamecursorscreenwidget.css:1：光标最后绘制，并传入鼠标点击特效。
        // [GameHTML] gamecursorscreenwidget.css:1: the cursor is drawn last, together with the mouse click effect.
        RenderContext ctx{};
        ctx.dc = dc;
        ctx.theme = &m_theme;
        ctx.model = &m_model;
        ctx.viewport = vp;
        ctx.device = device;
        ctx.forceShowCursor = config.force_gamepad_ui || config.virtual_gamepad_overlay;
        ctx.mouseValid = true;
        ctx.mouseX = frame.mouse.x;
        ctx.mouseY = frame.mouse.y;
        ctx.frameTick = now;
        ctx.clickEffect = &m_clickEffect;
        const gfx::Matrix previous = dc->GetTransform();
        dc->SetTransform(gfx::Matrix::Scale(vp.scale, vp.scale) * gfx::Matrix::Translation(vp.originX, vp.originY));
        Widgets::RenderMouseClickEffect(ctx);
        Widgets::RenderCursor(ctx);
        dc->SetTransform(previous);
    }
    return true;
}

} // namespace cmm::ui
