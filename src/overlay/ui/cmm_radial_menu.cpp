// 轮盘快捷菜单：状态机（层级、分页、方向选择）、通过注册表应用修改，以及沿用菜单主题的轮盘绘制。
// Radial quick menu: state machine (levels, pages, direction selection), applying changes through the registry, and wheel rendering with the menu theme.
#include "cmm_radial_menu.h"
#include "cmm_ui_controller.h"
#include "cmm_ui_widgets.h"
#include "../cmm_font_loader.h"
#include "../cmm_overlay.h"
#include "../cmm_overlay_assets.h"
#include "../../bridge/cmm_i18n.h"
#include "../../core/cmm_config.h"
#include "audio/cmm_ui_audio.h"
#include "crimson_mod_menu_ui_api.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>

namespace cmm::ui {

namespace {

constexpr float kTwoPi = 2.0f * std::numbers::pi_v<float>;

// 宿主自身的模组标识，与完整菜单一致置顶。
// The host's own mod id, pinned first like in the full menu.
constexpr const char* kHostModId = "CDModMenu";

std::string DisplayName(const RegisteredMod& mod) {
    if (!mod.mod_name.empty()) return mod.mod_name;
    if (!mod.fallback_name.empty()) return mod.fallback_name;
    return mod.mod_id;
}

float Smooth(float t) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

D2D1_POINT_2F Polar(float radius, float angle) noexcept {
    return D2D1::Point2F(radius * std::sin(angle), -radius * std::cos(angle));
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

int RadialMenu::OccupiedSlot(float dx, float dy, float deadzone) const noexcept {
    const int slot = SliceFromVector(dx, dy, kRingSlots, deadzone);
    return slot >= 0 && static_cast<std::size_t>(slot) < m_slices.size() ? slot : -1;
}

bool RadialMenu::IsQuickActionable(const RegisteredSection& section, const RegisteredItem& item) noexcept {
    if (section.hidden || item.hidden || item.read_only || (item.radial_flags & CRIMSON_RADIAL_HIDE)) return false;
    switch (item.control_type) {
        case CRIMSON_CONTROL_TOGGLE:
        case CRIMSON_CONTROL_SLIDER:
        case CRIMSON_CONTROL_NUMBER:
            return true;
        // 需要确认的按钮在轮盘中跳过，仍可在完整菜单里经确认弹窗执行。
        // Buttons that need confirmation are skipped in the radial and stay available through the full menu's confirm modal.
        case CRIMSON_CONTROL_BUTTON:
            return item.confirm_message.empty();
        case CRIMSON_CONTROL_DROPDOWN:
        case CRIMSON_CONTROL_ENUM_BUTTON:
            return !item.options.empty();
        default:
            return false;
    }
}

bool RadialMenu::HasValueStep(CrimsonControlType type) noexcept {
    return type == CRIMSON_CONTROL_DROPDOWN || type == CRIMSON_CONTROL_ENUM_BUTTON ||
           type == CRIMSON_CONTROL_SLIDER || type == CRIMSON_CONTROL_NUMBER;
}

void RadialMenu::Open(bool holdActive, ULONGLONG now) {
    // 淡出途中重新打开时从当前透明度继续淡入，避免闪烁。
    // Reopening during the fade-out continues from the current opacity to avoid flicker.
    m_openFrom = IsVisible() ? Alpha(now) : 0.0f;
    m_open = true;
    m_closing = false;
    m_visible.store(true, std::memory_order_release);
    m_holdActive = holdActive;
    m_menuRequested = false;
    m_level = 1;
    m_modId.clear();
    m_page = 0;
    m_hovered = -1;
    m_hoverTick = now;
    m_openTick = now;
    m_cursorX = m_cursorY = 0.0f;
    m_dirty = true;
    // [GameCSS] cdcommon.css:7 打开面板音效，与完整菜单一致。
    // [GameCSS] cdcommon.css:7 panel-open sound, matching the full menu.
    audio::Play(CRIMSON_SOUND_MENU_OPEN);
}

void RadialMenu::Close(ULONGLONG now) {
    if (!m_open) return;
    m_closeFrom = Alpha(now);
    m_open = false;
    m_closing = true;
    m_holdActive = false;
    m_closeTick = now;
    audio::Play(CRIMSON_SOUND_MENU_CLOSE);
}

void RadialMenu::Reset() noexcept {
    m_open = m_closing = m_holdActive = m_menuRequested = false;
    m_visible.store(false, std::memory_order_release);
    m_level = 1;
    m_modId.clear();
    m_hovered = -1;
}

float RadialMenu::Alpha(ULONGLONG now) const noexcept {
    if (m_closing) {
        const float t = static_cast<float>(now - m_closeTick) / static_cast<float>(kFadeOutMs);
        return std::max(0.0f, m_closeFrom * (1.0f - Smooth(t)));
    }
    if (!m_open) return 0.0f;
    const float t = static_cast<float>(now - m_openTick) / static_cast<float>(kFadeInMs);
    return m_openFrom + (1.0f - m_openFrom) * Smooth(t);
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
    const std::string hovered = SliceIdentity(m_hovered);
    m_entries.clear();
    m_fixed.clear();
    m_modTitle.clear();
    m_modUnsaved = false;
    if (m_level == 2) {
        auto mods = registry.GetModsSnapshot();
        const std::size_t index = FindMod(mods, m_modId);
        if (index == SIZE_MAX) {
            // 模组已注销：回到第一层。
            // The mod was unregistered: return to level 1.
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
                            RadialSlice slice;
                            slice.kind = RadialSliceKind::Item;
                            slice.mod_id = mod.mod_id;
                            slice.tab_key = tab.key;
                            slice.item_key = item.key;
                            slice.title = item.title.empty() ? item.key : item.title;
                            slice.value = ModRegistry::FormatItemValue(item);
                            slice.detail = item.description;
                            slice.control = item.control_type;
                            if ((item.control_type == CRIMSON_CONTROL_SLIDER || item.control_type == CRIMSON_CONTROL_NUMBER) &&
                                item.max_value > item.min_value) {
                                const float current = item.is_integer || item.current_value.type == CRIMSON_VALUE_INT
                                    ? static_cast<float>(item.current_value.int_val) : item.current_value.float_val;
                                slice.gauge = std::clamp((current - item.min_value) / (item.max_value - item.min_value), 0.0f, 1.0f);
                            }
                            ((item.radial_flags & CRIMSON_RADIAL_PIN) ? pinned : normal).push_back(std::move(slice));
                        }
                    }
                }
                m_entries = std::move(pinned);
                m_entries.insert(m_entries.end(), std::make_move_iterator(normal.begin()), std::make_move_iterator(normal.end()));
                // 未开启自动保存时提供保存扇区，与完整菜单的手动保存一致。
                // Without auto-save offer a Save slice, matching the full menu's manual save.
                m_modUnsaved = mod.has_unsaved_changes && !HostConfigStore::Instance().GetSnapshot().auto_save;
                if (m_modUnsaved) {
                    RadialSlice save;
                    save.kind = RadialSliceKind::Save;
                    save.mod_id = mod.mod_id;
                    save.title = I18nManager::Instance().GetText("cmm_key_save", "Save");
                    m_fixed.push_back(std::move(save));
                }
                RadialSlice back;
                back.kind = RadialSliceKind::Back;
                back.title = I18nManager::Instance().GetText("cmm_key_back", "Back");
                m_fixed.push_back(std::move(back));
            }
        }
    }
    if (m_level == 1) {
        registry.EnsureModListInfoLoaded(lang);
        auto mods = registry.GetModsSnapshot();
        std::vector<std::size_t> order;
        const std::size_t host = FindMod(mods, kHostModId);
        if (host != SIZE_MAX) order.push_back(host);
        for (std::size_t i = 0; i < mods.size(); ++i) if (i != host) order.push_back(i);
        for (const auto index : order) {
            if (index == host) {
                // 宿主只有在存在可快速调整的设置时才显示。
                // The host is shown only when it has quick-actionable settings.
                const auto loaded = LoadModContent(index, lang);
                if (index >= loaded.size() || loaded[index].mod_id != kHostModId || !HasQuickItems(loaded[index])) continue;
            }
            const auto& mod = mods[index];
            RadialSlice slice;
            slice.kind = RadialSliceKind::Mod;
            slice.mod_id = mod.mod_id;
            slice.title = DisplayName(mod);
            slice.detail = mod.mod_author;
            if (!mod.mod_version.empty()) slice.value = "v" + mod.mod_version;
            m_entries.push_back(std::move(slice));
        }
    }
    m_revision = registry.GetRevision();
    m_lang = lang;
    m_dirty = false;
    Paginate();
    int restored = -1;
    for (std::size_t i = 0; !hovered.empty() && i < m_slices.size(); ++i)
        if (SliceIdentity(static_cast<int>(i)) == hovered) restored = static_cast<int>(i);
    m_hovered = restored;
}

// 分页：条目放不满 8 格环（第一层 8 个模组，第二层扣除返回与保存扇区）时分页，“更多”扇区翻页，固定扇区（保存、返回）出现在每一页。
// Paging: entries that do not fit the 8-slot ring (8 mods on level 1, level 2 minus its Back and Save slices) are paged with a More slice; fixed slices (Save, Back) appear on every page.
void RadialMenu::Paginate() {
    const std::size_t capacity = kMaxSlices - m_fixed.size();
    const bool paged = m_entries.size() > capacity;
    const std::size_t perPage = paged ? capacity - 1 : capacity;
    m_pageCount = paged ? (m_entries.size() + perPage - 1) / perPage : 1;
    if (m_page >= m_pageCount) m_page = m_pageCount - 1;
    m_slices.clear();
    const std::size_t begin = m_page * perPage;
    for (std::size_t i = begin; i < m_entries.size() && i < begin + perPage; ++i) m_slices.push_back(m_entries[i]);
    if (paged) {
        RadialSlice more;
        more.kind = RadialSliceKind::More;
        more.title = I18nManager::Instance().GetText("cmm_radial_more", "More");
        more.value = std::to_string(m_page + 1) + " / " + std::to_string(m_pageCount);
        m_slices.push_back(std::move(more));
    }
    m_slices.insert(m_slices.end(), m_fixed.begin(), m_fixed.end());
}

void RadialMenu::EnterMod(const std::string& modId, const std::string& lang) {
    m_level = 2;
    m_modId = modId;
    m_page = 0;
    m_hovered = -1;
    Rebuild(lang);
}

void RadialMenu::GoBack(const std::string& lang) {
    const std::string previous = m_modId;
    m_level = 1;
    m_modId.clear();
    m_hovered = -1;
    m_page = 0;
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
    if (index >= 0 && sound) audio::Play(CRIMSON_SOUND_NAVIGATE);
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
    m_hovered = -1;
    m_hoverTick = now;
    // [GameSeq] 子页签切换音效用于翻页。
    // [GameSeq] The sub-tab switch sound is used for paging.
    audio::Play(CRIMSON_SOUND_SUB_TAB);
}

bool RadialMenu::SaveActiveMod() {
    auto& registry = ModRegistry::Instance();
    const auto mods = registry.GetModsSnapshot();
    const std::size_t index = FindMod(mods, m_modId);
    if (index == SIZE_MAX || !registry.SaveMod(index, m_modId.c_str())) return false;
    HostConfigStore::Instance().RequestAsyncSave();
    return true;
}

// 通过与完整菜单相同的 InteractWithItem 路径修改；按身份重新定位并在注册表内再次校验。
// Change values through the same InteractWithItem path as the full menu, re-resolving by identity and re-validating inside the registry.
bool RadialMenu::ApplyItem(const RadialSlice& slice, int direction) {
    auto& registry = ModRegistry::Instance();
    const auto mods = registry.GetModsSnapshot();
    std::size_t mi = 0, ti = 0, si = 0, ii = 0;
    if (!FindItem(mods, slice, mi, ti, si, ii)) return false;
    const auto& section = mods[mi].tabs[ti].sections[si];
    const auto& item = section.items[ii];
    if (!IsQuickActionable(section, item)) return false;
    int delta = 0;
    switch (item.control_type) {
        // 开关、按钮与下拉的主操作沿用完整菜单的激活（delta 0），包括激活事件。
        // The primary action of toggles, buttons and dropdowns reuses the full menu's activation (delta 0), including the activated event.
        case CRIMSON_CONTROL_TOGGLE:
        case CRIMSON_CONTROL_BUTTON:
            delta = 0;
            break;
        case CRIMSON_CONTROL_DROPDOWN:
            delta = direction;
            break;
        // 枚举按钮在 delta 0 时是触发按钮，轮盘中主操作改为切换到下一项。
        // An enum button triggers on delta 0, so the radial's primary action cycles to the next option instead.
        case CRIMSON_CONTROL_ENUM_BUTTON:
        case CRIMSON_CONTROL_SLIDER:
        case CRIMSON_CONTROL_NUMBER:
            delta = direction == 0 ? 1 : direction;
            break;
        default:
            return false;
    }
    if (!registry.InteractWithItem(mi, ti, si, ii, delta, nullptr,
                                   slice.mod_id.c_str(), slice.tab_key.c_str(), slice.item_key.c_str())) return false;
    // 与完整菜单 AutoSaveActiveMod 相同：仅在开启自动保存且页签不自主管理时保存并请求写盘。
    // Same as the full menu's AutoSaveActiveMod: save and request a write only with auto-save on and an unmanaged tab.
    if (HostConfigStore::Instance().GetSnapshot().auto_save && !mods[mi].managed_tabs.contains(slice.tab_key)) {
        registry.SaveMod(mi, slice.mod_id.c_str());
        HostConfigStore::Instance().RequestAsyncSave();
    }
    return true;
}

void RadialMenu::Activate(int index, int direction, const std::string& lang, ULONGLONG now) {
    if (index < 0 || static_cast<std::size_t>(index) >= m_slices.size()) return;
    const RadialSlice slice = m_slices[static_cast<std::size_t>(index)];
    switch (slice.kind) {
        case RadialSliceKind::Mod:
            audio::Play(CRIMSON_SOUND_DEFAULT);
            EnterMod(slice.mod_id, lang);
            break;
        case RadialSliceKind::Back:
            audio::Play(CRIMSON_SOUND_CANCEL);
            GoBack(lang);
            break;
        case RadialSliceKind::More:
            ChangePage(direction < 0 ? -1 : 1, now);
            break;
        case RadialSliceKind::Save:
            audio::Play(SaveActiveMod() ? CRIMSON_SOUND_CONFIRM : CRIMSON_SOUND_CANCEL);
            m_dirty = true;
            break;
        case RadialSliceKind::Item:
            audio::Play(ApplyItem(slice, direction) ? CRIMSON_SOUND_DEFAULT : CRIMSON_SOUND_CANCEL);
            m_dirty = true;
            break;
    }
}

bool RadialMenu::Update(const RadialInput& input, const std::string& lang, const ViewportMetrics& vp, ULONGLONG now) {
    if (!IsVisible()) return false;
    if (m_closing) {
        if (now - m_closeTick >= kFadeOutMs) {
            m_closing = false;
            m_visible.store(false, std::memory_order_release);
            return false;
        }
        return true;
    }
    if (m_dirty || lang != m_lang || ModRegistry::Instance().GetRevision() != m_revision) Rebuild(lang);
    // 独立弹窗（如重启提示）占用输入时轮盘保持显示但不响应。
    // While a standalone dialog (such as the restart notice) owns input the radial stays visible but inert.
    if (input.blocked) return true;

    const float cx = vp.viewW * 0.5f;
    const float cy = vp.viewH * 0.5f;
    const auto mouseSlice = [&] {
        return input.mouse.valid ? OccupiedSlot(input.mouse.x - cx, input.mouse.y - cy, kMouseDeadzone) : -1;
    };
    // [GameHTML] quickslotitem.thtml:114-121 RadialCursor max-line-distance 100：指针线跟随最近一次的鼠标或摇杆方向，最长 100px。
    // [GameHTML] quickslotitem.thtml:114-121 RadialCursor max-line-distance 100: the cursor line follows the latest mouse or stick direction, at most 100px.
    const auto pointCursor = [&](float dx, float dy, float length) {
        const float distance = std::sqrt(dx * dx + dy * dy);
        const float scale = distance > 0.0f ? std::min(length, 100.0f) / distance : 0.0f;
        m_cursorX = dx * scale;
        m_cursorY = dy * scale;
    };
    // 鼠标移动按角度选择，死区内取消选择；摇杆超出死区时选择，回中后保留上次选择；空格不可选。
    // Mouse movement selects by angle and clears inside the deadzone; the stick selects beyond its deadzone and keeps the selection when centered; empty slots are not selectable.
    if (input.mouse.valid && input.mouse.moved) {
        SetHovered(mouseSlice(), now, true);
        const float dx = input.mouse.x - cx, dy = input.mouse.y - cy;
        const float distance = std::sqrt(dx * dx + dy * dy);
        pointCursor(dx, dy, distance < kMouseDeadzone ? 0.0f : distance);
    }
    const float stick = std::sqrt(input.stickX * input.stickX + input.stickY * input.stickY);
    if (stick >= kStickDeadzone) {
        SetHovered(OccupiedSlot(input.stickX, -input.stickY, 0.0f), now, true);
        pointCursor(input.stickX, -input.stickY, 100.0f * std::min(stick, 1.0f));
    } else if (input.gamepad) {
        pointCursor(0.0f, 0.0f, 0.0f);
    }

    // 第一层按住触发键时松开：选中模组则进入其轮盘（之后保持打开），否则关闭。
    // Releasing the held trigger on level 1 opens the hovered mod's ring (which then stays open), otherwise closes.
    if (m_holdActive && !input.triggerHeld) {
        m_holdActive = false;
        if (m_level == 1) {
            if (m_hovered >= 0) Activate(m_hovered, 0, lang, now);
            else { Close(now); return true; }
        }
    }

    const auto hoveredSteps = [&] {
        return m_hovered >= 0 && static_cast<std::size_t>(m_hovered) < m_slices.size() &&
               m_slices[static_cast<std::size_t>(m_hovered)].kind == RadialSliceKind::Item &&
               HasValueStep(m_slices[static_cast<std::size_t>(m_hovered)].control);
    };
    if (input.mouse.leftClicked) {
        const int index = mouseSlice();
        if (index >= 0) { SetHovered(index, now, false); Activate(index, 0, lang, now); }
    }
    if (m_open && input.mouse.rightClicked) {
        const int index = input.mouse.valid ? mouseSlice() : m_hovered;
        if (index >= 0) SetHovered(index, now, false);
        // 右键在可步进的扇区上为反向操作，否则返回上一层或关闭。
        // Right-click reverses the action on a stepping slice, otherwise goes back a level or closes.
        if (index >= 0 && hoveredSteps()) Activate(index, -1, lang, now);
        else if (m_level == 2) { audio::Play(CRIMSON_SOUND_CANCEL); GoBack(lang); }
        else Close(now);
    }
    if (m_open && input.mouse.wheelDelta != 0.0f) {
        const int direction = input.mouse.wheelDelta > 0.0f ? 1 : -1;
        if (hoveredSteps()) Activate(m_hovered, direction, lang, now);
        else ChangePage(-direction, now);
    }

    for (const auto action : input.actions) {
        if (!m_open) break;
        switch (action) {
            case OverlayAction::RadialTrigger:
                Close(now);
                break;
            case OverlayAction::ToggleOpen:
                m_menuRequested = true;
                Close(now);
                break;
            // 手柄 B 在第二层返回第一层；Esc（键盘）或第一层的 B 关闭轮盘。
            // Gamepad B goes from level 2 back to level 1; Esc (keyboard) or B on level 1 closes the radial.
            case OverlayAction::BackOrClose:
                if (input.gamepad && m_level == 2) { audio::Play(CRIMSON_SOUND_CANCEL); GoBack(lang); }
                else Close(now);
                break;
            case OverlayAction::Activate:
            case OverlayAction::SaveSettings:
                if (m_hovered >= 0) Activate(m_hovered, 0, lang, now);
                break;
            case OverlayAction::PrevTab:
            case OverlayAction::NextTab: {
                const int direction = action == OverlayAction::NextTab ? 1 : -1;
                if (hoveredSteps()) Activate(m_hovered, direction, lang, now);
                else ChangePage(direction, now);
                break;
            }
            // 手柄方向由摇杆角度决定，忽略其生成的导航动作；键盘上下轮换选择，左右在可步进扇区上调整。
            // Gamepad direction comes from the stick angle, so its navigation actions are ignored; keyboard up/down rotates, left/right steps a stepping slice.
            case OverlayAction::NavUp:
            case OverlayAction::NavDown:
                if (!input.gamepad) Rotate(action == OverlayAction::NavDown ? 1 : -1, now);
                break;
            case OverlayAction::NavLeft:
            case OverlayAction::NavRight: {
                if (input.gamepad) break;
                const int direction = action == OverlayAction::NavRight ? 1 : -1;
                if (hoveredSteps()) Activate(m_hovered, direction, lang, now);
                else Rotate(direction, now);
                break;
            }
            default:
                break;
        }
    }
    if (m_open && m_dirty) Rebuild(lang);
    return true;
}

void RadialMenu::ReleaseResources() {
    m_fmtTitle.Reset();
    m_fmtValue.Reset();
    m_fmtCenterTitle.Reset();
    m_fmtCenterBody.Reset();
    m_fmtLang.clear();
    m_fmtFamily.clear();
    m_fmtCollection = nullptr;
    m_ellipsized.clear();
}

// 使用菜单同一字体族与游戏字体集创建居中文字格式，语言或字体变化时重建。
// Create centered text formats from the menu's font family and game font collection, rebuilding on language or font changes.
void RadialMenu::EnsureFormats(IDWriteFactory* dwrite, const std::string& lang) {
    if (!dwrite) return;
    const std::wstring family = FontLoader::Instance().ResolveFontFamilyForLanguage(lang);
    IDWriteFontCollection* collection = FontLoader::Instance().GetFontCollection();
    if (m_fmtTitle && m_fmtLang == lang && m_fmtFamily == family && m_fmtCollection == collection) return;
    m_fmtTitle.Reset(); m_fmtValue.Reset(); m_fmtCenterTitle.Reset(); m_fmtCenterBody.Reset();
    m_ellipsized.clear();
    m_fmtLang = lang; m_fmtFamily = family; m_fmtCollection = collection;
    IDWriteFontCollection* use = nullptr;
    if (collection) {
        UINT32 index = 0;
        BOOL exists = FALSE;
        if (SUCCEEDED(collection->FindFamilyName(family.c_str(), &index, &exists)) && exists) use = collection;
    }
    const auto make = [&](float size, bool wrap, Microsoft::WRL::ComPtr<IDWriteTextFormat>& out) {
        if (FAILED(dwrite->CreateTextFormat(family.c_str(), use, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                            DWRITE_FONT_STRETCH_NORMAL, size, L"", &out)) || !out) return;
        out->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        out->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    };
    // [GameCSS] cdcommon_font.css:26,34：扇区标签 19px，数值与说明 17px；中心标题沿用弹窗 24px。
    // [GameCSS] cdcommon_font.css:26,34: slice labels at 19px, values and captions at 17px; the center title reuses the modal's 24px.
    make(19.0f, false, m_fmtTitle);
    make(17.0f, false, m_fmtValue);
    make(24.0f, true, m_fmtCenterTitle);
    make(17.0f, true, m_fmtCenterBody);
}

// 超出宽度时截断并加省略号，结果按文本与宽度缓存。
// Truncate with an ellipsis when too wide, caching the result by text and width.
std::wstring RadialMenu::Ellipsize(const UiTheme& theme, const std::string& text, IDWriteTextFormat* format, float maxWidth) {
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

void RadialMenu::Render(ID2D1RenderTarget* dc, const UiTheme& theme, IDWriteFactory* dwrite, const ViewportMetrics& vp,
                        const std::string& lang, ULONGLONG now) {
    if (!dc || !IsVisible()) return;
    const float alpha = Alpha(now);
    if (alpha <= 0.0f) return;
    EnsureFormats(dwrite, lang);
    D2D1_MATRIX_3X2_F previous{};
    dc->GetTransform(&previous);
    const auto base = D2D1::Matrix3x2F::Scale(vp.scale, vp.scale) * D2D1::Matrix3x2F::Translation(vp.originX, vp.originY);
    const float cx = vp.viewW * 0.5f;
    const float cy = vp.viewH * 0.5f;
    // [GameSeq] 与菜单一致的淡入淡出，同时从 92% 缩放到 100%（关闭时回缩到 96%）。
    // [GameSeq] Fade in and out like the menu, scaling from 92% to 100% (shrinking back to 96% on close).
    const float scale = m_closing ? 0.96f + 0.04f * alpha : 0.92f + 0.08f * alpha;
    const bool layer = alpha < 0.999f;
    dc->SetTransform(base);
    if (layer) {
        D2D1_LAYER_PARAMETERS lp{};
        lp.contentBounds = D2D1::InfiniteRect();
        lp.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
        lp.opacity = alpha;
        dc->PushLayer(lp, nullptr);
    }
    const auto previousAntialias = dc->GetAntialiasMode();
    dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    // [GameCSS] cdcommon.css:28 .npc-menu-modal-dimmed 的暗色遮罩，轮盘使用较轻的透明度以保留游戏画面。
    // [GameCSS] cdcommon.css:28 .npc-menu-modal-dimmed backdrop tint, lighter for the radial so the game stays visible.
    const D2D1_RECT_F screen{-vp.originX / vp.scale, -vp.originY / vp.scale,
                             (vp.screenW - vp.originX) / vp.scale, (vp.screenH - vp.originY) / vp.scale};
    dc->FillRectangle(screen, theme.BrushByColor(D2D1::ColorF(25.0f / 255, 32.0f / 255, 33.0f / 255, 0.45f)));

    auto& assets = OverlayAssets::Instance();
    const auto wheel = D2D1::Matrix3x2F::Scale(scale, scale) * D2D1::Matrix3x2F::Translation(cx, cy) * base;
    const float hoverT = Smooth(static_cast<float>(now - m_hoverTick) / 120.0f);
    const std::size_t count = std::min(m_slices.size(), kRingSlots);
    const float step = kTwoPi / static_cast<float>(kRingSlots);
    // [GameCSS] itemquickslotview2.css:257-264 .quickslot-item-equipped-bg* 232x165 与 :245,248-255 .quickslot-item-focus-bg-8-* 232x152：
    // 精灵以格中心为中心（self-center）并按 rotate-z 旋转；游戏的第 i 格位于 (i+1)*45°（第 7 格为 0°），此处第 0 格位于 0°，八个位置相同。
    // [GameCSS] itemquickslotview2.css:257-264 .quickslot-item-equipped-bg* 232x165 and :245,248-255 .quickslot-item-focus-bg-8-* 232x152:
    // sprites are centered on the slot (self-center) and turned by rotate-z; the game's slot i sits at (i+1)*45deg (slot 7 at 0deg), here slot 0 is at 0deg, the same eight positions.
    const auto plate = D2D1::RectF(-116.0f, -kSlotRadius - 82.5f, 116.0f, -kSlotRadius + 82.5f);
    const auto focus = D2D1::RectF(-116.0f, -kSlotRadius - 76.0f, 116.0f, -kSlotRadius + 76.0f);
    for (std::size_t i = 0; i < kRingSlots; ++i) {
        const bool occupied = i < count;
        const bool hovered = occupied && static_cast<int>(i) == m_hovered;
        // 悬停格沿径向外移，并由底板淡入为金边聚焦扇区。
        // The hovered slot moves outward along its radius and fades from the plate to the gold-rimmed focus segment.
        const float push = hovered ? 8.0f * hoverT : 0.0f;
        dc->SetTransform(D2D1::Matrix3x2F::Translation(0.0f, -push) *
                         D2D1::Matrix3x2F::Rotation(360.0f / static_cast<float>(kRingSlots) * static_cast<float>(i)) * wheel);
        // [GameCSS] itemquickslotview2.css:126 空槽以 0.3 透明度的类别图示意；这里空格以 40% 透明度的底板显示。
        // [GameCSS] itemquickslotview2.css:126 marks empty slots with a category image at 0.3 opacity; here an empty slot is the plate at 40%.
        const float plateOpacity = !occupied ? 0.4f : hovered ? 1.0f - hoverT : 1.0f;
        if (plateOpacity > 0.0f) assets.DrawSprite(dc, SpriteId::Quickslot_Segment, plate, plateOpacity);
        if (hovered) assets.DrawSprite(dc, SpriteId::Quickslot_SegmentFocus, focus, hoverT);
    }
    dc->SetTransform(wheel);
    for (std::size_t i = 0; i < count; ++i) {
        const bool hovered = static_cast<int>(i) == m_hovered;
        const float mid = step * static_cast<float>(i);
        const auto& slice = m_slices[i];
        const auto center = Polar(kSlotRadius + (hovered ? 8.0f * hoverT : 0.0f), mid);
        const float chord = 2.0f * kSlotRadius * std::sin(step * 0.5f);
        const float width = std::clamp(chord - 18.0f, 70.0f, 170.0f);
        const bool fixed = slice.kind != RadialSliceKind::Mod && slice.kind != RadialSliceKind::Item;
        ID2D1Brush* titleBrush = hovered ? static_cast<ID2D1Brush*>(theme.Gold()) :
            fixed ? static_cast<ID2D1Brush*>(theme.WhiteSoft()) : static_cast<ID2D1Brush*>(theme.White());
        const float titleY = slice.value.empty() && slice.gauge < 0.0f ? center.y : center.y - 13.0f;
        theme.DrawTextShadowed(dc, Ellipsize(theme, slice.title, m_fmtTitle.Get(), width), m_fmtTitle.Get(),
            D2D1::RectF(center.x - width * 0.5f, titleY - 13.0f, center.x + width * 0.5f, titleY + 13.0f), titleBrush);
        if (!slice.value.empty()) {
            ID2D1Brush* valueBrush = hovered ? static_cast<ID2D1Brush*>(theme.Beige()) : static_cast<ID2D1Brush*>(theme.TextDim());
            theme.DrawTextShadowed(dc, Ellipsize(theme, slice.value, m_fmtValue.Get(), width), m_fmtValue.Get(),
                D2D1::RectF(center.x - width * 0.5f, center.y + 1.0f, center.x + width * 0.5f, center.y + 25.0f), valueBrush);
        }
        if (slice.gauge >= 0.0f) {
            // [GameCSS] gauge.css .common-gauge-bar-wrap：5px 高的数值条。
            // [GameCSS] gauge.css .common-gauge-bar-wrap: a 5px value gauge.
            const float gw = std::min(90.0f, width - 10.0f);
            const auto track = D2D1::RectF(center.x - gw * 0.5f, center.y + 29.0f, center.x + gw * 0.5f, center.y + 34.0f);
            dc->FillRectangle(track, theme.GaugeBack());
            dc->FillRectangle(D2D1::RectF(track.left, track.top, track.left + gw * slice.gauge, track.bottom),
                hovered ? static_cast<ID2D1Brush*>(theme.Gold()) : static_cast<ID2D1Brush*>(theme.GaugeFill()));
            dc->DrawRectangle(track, theme.GaugeBorder(), 1.0f);
        }
    }
    // [GameHTML] itemquickslotview2.html:129、quickslotitem.thtml:114-126：指针线从中心指向输入方向，绘制在中心提示之下。
    // [GameHTML] itemquickslotview2.html:129, quickslotitem.thtml:114-126: the cursor line points from the center toward the input direction, below the center tooltip.
    const float cursorLength = std::sqrt(m_cursorX * m_cursorX + m_cursorY * m_cursorY);
    if (m_open && cursorLength >= 1.0f) {
        const float degrees = std::atan2(m_cursorY, m_cursorX) * 180.0f / std::numbers::pi_v<float>;
        dc->SetTransform(D2D1::Matrix3x2F::Rotation(degrees) * wheel);
        // [GameCSS] itemquickslotview2.css:571 .radial-cursor-line：4px 高的 cd_common_gauge_00 与 #c0a778 正片叠底（纹理灰度约 176）。
        // [GameCSS] itemquickslotview2.css:571 .radial-cursor-line: a 4px cd_common_gauge_00 multiplied with #c0a778 (texture gray about 176).
        constexpr float gray = 176.0f / 255.0f;
        assets.DrawSpriteTinted(dc, SpriteId::Common00_Gauge00, D2D1::RectF(0.0f, -2.0f, cursorLength, 2.0f),
            theme.BrushByColor(D2D1::ColorF(gray * 192.0f / 255, gray * 167.0f / 255, gray * 120.0f / 255, 1.0f)));
        // [GameCSS] itemquickslotview2.css:573 .radial-cursor-tip.cpp-enter-slot：进入格时末端显示 cd_icon_option_button_L。
        // [GameCSS] itemquickslotview2.css:573 .radial-cursor-tip.cpp-enter-slot: inside a slot the tip shows cd_icon_option_button_L.
        if (m_hovered >= 0)
            assets.DrawSprite(dc, SpriteId::OptionButton_Right, D2D1::RectF(cursorLength - 7.0f, -10.0f, cursorLength + 7.0f, 10.0f));
        dc->SetTransform(wheel);
    }
    // [GameCSS] itemquickslotview2.css:55,60,63 .quickslot-tooltip-wrap：中心提示（270px 宽）显示悬停项名称，名称与数值之间为 250px 噪点装饰线。
    // [GameCSS] itemquickslotview2.css:55,60,63 .quickslot-tooltip-wrap: the center tooltip (270px wide) shows the hovered name, with a 250px noise rule between name and value.
    std::string title, body, header;
    if (m_hovered >= 0 && static_cast<std::size_t>(m_hovered) < count) {
        const auto& slice = m_slices[static_cast<std::size_t>(m_hovered)];
        title = slice.title;
        if (slice.kind == RadialSliceKind::Mod) {
            body = slice.value;
            if (!slice.detail.empty()) body += (body.empty() ? "" : "  |  ") + slice.detail;
        } else if (slice.kind == RadialSliceKind::Item) {
            body = slice.value;
            header = m_modTitle;
        } else {
            header = m_modTitle;
        }
    } else if (m_level == 2) {
        title = m_modTitle;
        if (m_entries.empty()) body = I18nManager::Instance().GetText("cmm_radial_empty", "No quick settings");
        else if (m_modUnsaved) body = I18nManager::Instance().GetText("cmm_radial_unsaved", "Unsaved changes");
    } else {
        title = I18nManager::Instance().GetText("cmm_radial_title", "Quick Menu");
    }
    const float textW = 250.0f;
    if (!header.empty())
        theme.DrawTextShadowed(dc, Ellipsize(theme, header, m_fmtValue.Get(), textW), m_fmtValue.Get(),
            D2D1::RectF(-textW * 0.5f, -78.0f, textW * 0.5f, -54.0f), theme.TextDim());
    if (!title.empty())
        theme.DrawTextShadowed(dc, Utf8ToWide(title), m_fmtCenterTitle.Get(),
            D2D1::RectF(-textW * 0.5f, -52.0f, textW * 0.5f, body.empty() ? 30.0f : 8.0f), theme.Yellow());
    if (!body.empty()) {
        assets.DrawNativeGlow(dc, OverlayAssets::NativeGlow::ModalLine, D2D1::RectF(-textW * 0.5f, 9.0f, textW * 0.5f, 10.0f), 1.0f);
        theme.DrawTextShadowed(dc, Utf8ToWide(body), m_fmtCenterBody.Get(),
            D2D1::RectF(-textW * 0.5f, 12.0f, textW * 0.5f, 58.0f), theme.White());
    }
    // [GameCSS] 分页点：当前页金色，其余灰色，黑色外框。
    // [GameCSS] Page dots: the current page in gold, others gray, with black outlines.
    if (m_pageCount > 1) {
        const float spacing = 14.0f;
        const float x0 = -spacing * static_cast<float>(m_pageCount - 1) * 0.5f;
        for (std::size_t p = 0; p < m_pageCount; ++p) {
            const auto dot = D2D1::Ellipse(D2D1::Point2F(x0 + spacing * static_cast<float>(p), 78.0f), 4.0f, 4.0f);
            dc->FillEllipse(dot, p == m_page ? static_cast<ID2D1Brush*>(theme.Gold()) : static_cast<ID2D1Brush*>(theme.DotGray()));
            dc->DrawEllipse(dot, theme.PureBlack(), 1.0f);
        }
    }
    dc->SetAntialiasMode(previousAntialias);
    dc->SetTransform(base);
    if (layer) dc->PopLayer();
    dc->SetTransform(previous);
}

// 每帧绘制轮盘：收集与菜单相同的输入快照（独立弹窗占用时跳过），推进状态机后绘制轮盘与光标。
// Per-frame radial pass: gather the same input snapshot as the menu (skipped while a standalone dialog owns input), advance the state machine, then draw the wheel and cursor.
bool UiController::RenderRadial(ID2D1RenderTarget* dc, float screenWidth, float screenHeight, const std::string& language) {
    if (!m_radial.IsVisible()) return false;
    if (!dc || screenWidth <= 0.0f || screenHeight <= 0.0f) return true;
    m_theme.EnsureResources(dc, m_dwriteFactory, m_selfModule, language);
    auto& input = OverlayInput::Instance();
    float clientW = screenWidth, clientH = screenHeight;
    RECT client{};
    if (const auto window = input.GetAttachedWindow(); window && IsWindow(window) && GetClientRect(window, &client) &&
        client.right > 0 && client.bottom > 0) {
        clientW = static_cast<float>(client.right);
        clientH = static_cast<float>(client.bottom);
    }
    const auto vp = ComputeViewportMetrics(screenWidth, screenHeight, clientW, clientH);
    const auto config = HostConfigStore::Instance().GetSnapshot();
    const auto device = config.force_gamepad_ui ? InputDevice::Gamepad : input.GetActiveDevice();
    RadialInput frame;
    frame.blocked = m_dialogBlocking || ModRegistry::Instance().GetActiveDialog() != nullptr;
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
    const bool visible = m_radial.Update(frame, language, vp, now);
    if (!visible) return false;
    m_radial.Render(dc, m_theme, m_dwriteFactory, vp, language, now);
    if (m_radial.IsOpen() && !frame.blocked && frame.mouse.valid) {
        // [GameHTML] gamecursorscreenwidget.css:1：光标最后绘制。
        // [GameHTML] gamecursorscreenwidget.css:1: the cursor is drawn last.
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
        D2D1_MATRIX_3X2_F previous{};
        dc->GetTransform(&previous);
        dc->SetTransform(D2D1::Matrix3x2F::Scale(vp.scale, vp.scale) * D2D1::Matrix3x2F::Translation(vp.originX, vp.originY));
        Widgets::RenderCursor(ctx);
        dc->SetTransform(previous);
    }
    return true;
}

} // namespace cmm::ui
