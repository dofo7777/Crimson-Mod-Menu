#include "../cmm_system_fonts.h"
// CMM 悬浮菜单 UI 控制器实现：输入处理、布局计算与逐帧渲染调度
// CMM overlay menu UI controller implementation: input handling, layout computation and per-frame render orchestration
#include "cmm_ui_controller.h"
#include "cmm_ui_controls.h"
#include "../cmm_overlay_renderer.h"
#include "../cmm_ime_candidates.h"
#include "cmm_ui_widgets.h"
#include "../cmm_font_loader.h"
#include "../cmm_font_stack.h"
#include "../cmm_key_icons.h"
#include "../cmm_about_puzzle.h"
#include "../cmm_overlay_assets.h"
#include "../../bridge/cmm_i18n.h"
#include "../../core/cmm_config.h"
#include "../../core/cmm_log.h"
#include "../../core/cmm_browser_launcher.h"
#include "../../integrations/ini_bridge/runtime.h"
#include "crimson_mod_menu.hpp"
#include <bit>
#include "../../mod_discovery/cmm_numeric_step.h"
#include "audio/cmm_ui_audio.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <limits>

namespace cmm::ui {

// 主菜单控制器是候选绘制与测量的唯一主题来源。
// The main-menu controller is the single theme source for both candidate layout and measurement.
const UiTheme& UiController::SharedTheme() noexcept {
    return OverlayRenderer::Instance().Controller().GetTheme();
}

namespace {
// 图集目录与滚动条几何目前仍是旧矩形结构，而绘制与命中已统一到 gfx::Rect；
// 二者字段语义完全相同，这里统一折算一次，待两个头文件迁移后该助手可直接删除。
// The sprite catalog and the scroll bar still describe geometry with the legacy rect struct while drawing
// and hit testing are unified on gfx::Rect. The fields mean the same thing, so fold them here; the helper
// can be deleted once both headers migrate.
inline gfx::Rect AsGfxRect(const auto& rect) noexcept {
    return gfx::MakeRect(rect.left, rect.top, rect.right, rect.bottom);
}

OverlayAction ShortcutDefaultAction(std::uint32_t code, bool pad) {
    if (pad) {
        switch (code) {
            case XINPUT_GAMEPAD_X: return OverlayAction::Activate;
            case XINPUT_GAMEPAD_B: return OverlayAction::BackOrClose;
            case XINPUT_GAMEPAD_Y: return OverlayAction::ResetDefault;
            case XINPUT_GAMEPAD_A: case XINPUT_GAMEPAD_START: return OverlayAction::SaveSettings;
            case XINPUT_GAMEPAD_LEFT_THUMB: return OverlayAction::OpenModHomepage;
            case XINPUT_GAMEPAD_RIGHT_THUMB: return OverlayAction::Search;
            case XINPUT_GAMEPAD_LEFT_SHOULDER: return OverlayAction::PrevTab;
            case XINPUT_GAMEPAD_RIGHT_SHOULDER: return OverlayAction::NextTab;
            default: return OverlayAction::None;
        }
    }
    // 菜单自身的每个默认键都要在这里登记，模组才能用同一按键覆盖它；Esc 另行保留，见 ProcessTabActions。
    // Every built-in menu key is registered here so a mod can take it over with the same key; Esc stays reserved,
    // which ProcessTabActions enforces.
    switch (code) {
        case 'F': case VK_RETURN: return OverlayAction::Activate;
        case VK_ESCAPE: return OverlayAction::BackOrClose;
        case 'R': return OverlayAction::ResetDefault;
        case VK_SPACE: return OverlayAction::SaveSettings;
        case 'V': return OverlayAction::Search;
        case 'H': return OverlayAction::OpenModHomepage;
        case 'X': return OverlayAction::ToggleIniPlainText;
        case 'T': return OverlayAction::EditPath;
        case VK_DELETE: return OverlayAction::ClearSearch;
        case 'W': case VK_UP: return OverlayAction::NavUp;
        case 'S': case VK_DOWN: return OverlayAction::NavDown;
        case 'A': case VK_LEFT: return OverlayAction::NavLeft;
        case 'D': case VK_RIGHT: return OverlayAction::NavRight;
        case 'Q': case 'Z': case VK_PRIOR: return OverlayAction::PrevTab;
        case 'E': case 'C': case VK_NEXT: return OverlayAction::NextTab;
        default: return OverlayAction::None;
    }
}

bool HasCustomSave(const UiModel& model) {
    return std::any_of(model.tabActions.begin(), model.tabActions.end(), [](const auto& action) {
        return action.enabled && (ShortcutDefaultAction(action.keyboard_vk, false) == OverlayAction::SaveSettings ||
            ShortcutDefaultAction(action.gamepad_button, true) == OverlayAction::SaveSettings);
    });
}

std::string RowTabKey(const UiModel& model, const DisplayRow& row) {
    if (!row.tab_key.empty()) return row.tab_key;
    return row.tab_index < model.tabs.size() ? model.tabs[row.tab_index].tab_key : std::string();
}

// 行快照的下标附带稳定键交给注册表，在锁内校验；页面变化后旧下标不会作用到其他条目。
// Row-snapshot indices go to the registry with their stable keys for verification under its lock; stale indices never hit another item.
bool InteractRow(const UiModel& model, const DisplayRow& row, int direction) {
    const auto tab = RowTabKey(model, row);
    return ModRegistry::Instance().InteractWithItem(row.mod_index, row.tab_index, row.sec_index, row.item_index, direction, nullptr,
                                                    row.mod_id.c_str(), tab.c_str(), row.item.key.c_str(), row.embedded);
}

bool NotifyRowActivated(const UiModel& model, const DisplayRow& row) {
    const auto tab = RowTabKey(model, row);
    return ModRegistry::Instance().NotifyItemActivated(row.mod_index, row.tab_index, row.sec_index, row.item_index,
                                                       row.mod_id.c_str(), tab.c_str(), row.item.key.c_str());
}

bool SetRowText(const UiModel& model, const DisplayRow& row, const std::string& text) {
    const auto tab = RowTabKey(model, row);
    return ModRegistry::Instance().SetItemTextValue(row.mod_index, row.tab_index, row.sec_index, row.item_index, text,
                                                    row.mod_id.c_str(), tab.c_str(), row.item.key.c_str(), row.embedded);
}

// 延迟操作（确认弹窗、文件浏览器）按稳定键重新定位目标；目标消失或控件类型改变时返回 false。
// Deferred actions (confirm modal, file browser) re-resolve their target by stable key; false when it vanished or changed control type.
bool ResolveItemByKey(const std::string& modId, const std::string& tabKey, const std::string& itemKey, CrimsonControlType type,
                      std::size_t& mi, std::size_t& ti, std::size_t& si, std::size_t& ii) {
    const auto mods = ModRegistry::Instance().GetModsSnapshot();
    for (std::size_t m = 0; m < mods.size(); ++m) {
        if (mods[m].mod_id != modId) continue;
        const auto& tabs = mods[m].tabs;
        for (std::size_t t = 0; t < tabs.size(); ++t) {
            if (tabs[t].key != tabKey) continue;
            for (std::size_t sec = 0; sec < tabs[t].sections.size(); ++sec) {
                const auto& items = tabs[t].sections[sec].items;
                for (std::size_t i = 0; i < items.size(); ++i) {
                    if (items[i].key != itemKey) continue;
                    if (items[i].control_type != type) return false;
                    mi = m; ti = t; si = sec; ii = i;
                    return true;
                }
            }
            return false;
        }
        return false;
    }
    return false;
}
}

bool UiController::ProcessTabActions(std::vector<OverlayAction>& actions, MouseState& mouse, ULONGLONG now) {
    auto& input = OverlayInput::Instance();
    const auto presses = input.ConsumeShortcutPresses();
    if (m_model.radialSelection || !m_model.inDetail || m_model.isEditingText || m_model.capturingRowIndex != SIZE_MAX ||
        m_model.savePrompt.active || m_model.confirmModal.active || m_model.fileBrowser.active ||
        m_model.multilineModal.active || m_model.search.active || ModRegistry::Instance().GetActiveCustomPage().UsesCustomCanvas() ||
        m_model.activeTabIndex >= m_model.tabs.size()) return false;
    // 接管保存的页签自行管理编辑状态，宿主默认保存和恢复不得修改模组草稿。
    // Tabs that own Save manage their editing state; host Save and Reset must not modify the mod's draft.
    if (m_model.tabManaged || HasCustomSave(m_model)) {
        std::erase(actions, OverlayAction::SaveSettings);
        std::erase(actions, OverlayAction::ResetDefault);
    }
    std::string selected;
    for (const auto& action : m_model.tabActions) {
        if (!action.enabled || (action.keyboard_vk && input.MatchesToggleKey(action.keyboard_vk))) continue;
        for (const auto& press : presses) if (press.code && press.code == (press.gamepad ? action.gamepad_button : action.keyboard_vk)) {
            selected = action.key;
            // 模组注册的按键优先于菜单默认功能，只有 Esc 例外：返回操作永远由菜单保留。
            // A mod-registered key wins over the menu's default action except for Esc: going back always stays with the menu.
            const auto standard = ShortcutDefaultAction(press.code, press.gamepad);
            if (standard != OverlayAction::None && standard != OverlayAction::BackOrClose) std::erase(actions, standard);
        }
        // 原生确认与保存的按住状态不能穿透到同键的模组操作后面。
        // Native confirm and save hold state must not leak through a mod action sharing the same key.
        for (const auto code : {ShortcutDefaultAction(action.keyboard_vk, false), ShortcutDefaultAction(action.gamepad_button, true)}) {
            if (code == OverlayAction::ResetDefault) m_model.resetHold.Cancel();
            if (code == OverlayAction::SaveSettings) m_model.saveHold.Cancel();
        }
    }
    if (!selected.empty()) {
        for (const auto& guide : m_model.keyguides)
            if (guide.tab_action == selected) Widgets::CaptureKeyguidePress(m_guidePress, guide, now);
    }
    if (mouse.leftClicked) for (const auto& guide : m_model.keyguides)
        if (!guide.tab_action.empty() && Widgets::HitTestKeyguide(guide,mouse.x,mouse.y)) selected = guide.tab_action;
    if (selected.empty()) return false;
    ModRegistry::Instance().InvokeTabAction(m_model.activeModId, m_model.tabs[m_model.activeTabIndex].tab_key, selected);
    // [GameHTML] settingsview.html:205,222,286：已启用的页签动作沿用设置按钮音效。
    // [GameHTML] settingsview.html:205,222,286: enabled tab actions reuse the settings button sound.
    audio::Play(CRIMSON_SOUND_DEFAULT);
    mouse.leftClicked = false;
    return true;
}

std::string UiController::CurrentModHomepageUrl(const std::string& langCode) const {
    if (m_model.inDetail) return ModRegistry::Instance().GetModHomepageUrl(m_model.activeModId, langCode);
    if (m_model.selectedRowIndex >= m_model.rows.size()) return {};
    const auto& row = m_model.rows[m_model.selectedRowIndex];
    if (row.kind != RowKind::ModHeader) return {};
    return ModRegistry::Instance().GetModHomepageUrl(row.mod_id, langCode);
}

void UiController::OpenCurrentModHomepage(const std::string& langCode) {
    const auto url = Utf8ToWide(CurrentModHomepageUrl(langCode));
    if (url.empty()) return;
#ifdef CMM_UNIT_TESTS
    if (m_openHomepageForTests) { m_openHomepageForTests(url); return; }
#endif
    // Present 回调只提交独立请求，浏览器启动不得阻塞游戏渲染线程。
    // The Present callback only submits an independent request; browser startup must not block game rendering.
    OpenBrowserAsync(url);
}

// 初始化控制器：保存自身模块句柄，并加载字体与贴图资源；文本格式由主题按语言字体栈创建
// Initialize the controller: store the module handle, then load fonts and sprite assets; the theme builds
// text formats from the language font stack
bool UiController::Initialize(gfx::Surface* dc, HMODULE selfModule) {
    m_selfModule = selfModule;
    FontLoader::Instance().Initialize(selfModule);
    OverlayAssets::Instance().LoadResources(dc, selfModule);
    return true;
}

// 释放控制器持有的主题资源、贴图资源与 COM 引用
// Release theme resources, sprite assets and COM references held by the controller
void UiController::Release() {
    about_puzzle::ReleaseRenderResources();
    for (auto& exit : m_modalExits) exit = {};
    for (auto* model : {&m_model, &m_dialogModel}) for (auto& row : model->rows) {
        row.icon_bitmap.Reset();
        row.icon_target = nullptr;
        row.icon_bitmap_source.reset();
    }
    m_model.fileBrowser.fontPreview = {};
    m_dialogModel.fileBrowser.fontPreview = {};
    m_clickEffect = {};
    if (m_dialogImage) { m_dialogImage->Release(); m_dialogImage = nullptr; }
    m_radial.ReleaseResources();
    m_theme.Release();
    OverlayAssets::Instance().ReleaseResources();
}

void UiController::BeginRadialSelection() {
    ReturnToModListDirect();
    m_model.radialSelection = true;
    m_radialReturnRequested = false;
    m_model.search = {};
    m_model.lastBuild.revision = 0;
    m_model.SetStatusBanner(I18nManager::Instance().GetText("cmm_radial_selection_hint",
        "Add a mod, or open it to choose a control."));
}

bool UiController::CanAddFocusedToRadial() const {
    if (m_model.selectedRowIndex >= m_model.rows.size()) return false;
    const auto& row = m_model.rows[m_model.selectedRowIndex];
    if (row.kind == RowKind::ModHeader) return !row.mod_disabled;
    return m_model.inDetail && row.tab_index < m_model.tabs.size() && !row.item.key.empty() && !row.item.hidden &&
        IsRadialControlSupported(row.item) && !(row.item.radial_flags & CRIMSON_RADIAL_HIDE);
}

bool UiController::AddFocusedToRadial() {
    if (!CanAddFocusedToRadial()) return false;
    const auto& row = m_model.rows[m_model.selectedRowIndex];
    RadialEntry entry{row.mod_id, {}, {}};
    if (row.kind != RowKind::ModHeader) {
        entry.tab_key = m_model.tabs[row.tab_index].tab_key;
        entry.item_key = row.item.key;
    }
    // 再次解析稳定身份，防止绘制快照过期后添加或移除隐藏、禁用或已注销的目标。
    // Re-resolve stable identities so a stale draw snapshot cannot add or remove a hidden, disabled or unregistered target.
    RegisteredMod mod;
    std::size_t index = 0;
    if (!ModRegistry::Instance().GetModSnapshot(entry.mod_id, index, mod) || !mod.enabled) return false;
    if (!entry.item_key.empty()) {
        bool valid = false;
        for (const auto& tab : mod.tabs) if (tab.key == entry.tab_key)
            for (const auto& section : tab.sections) if (!section.hidden)
                for (const auto& item : section.items) if (item.key == entry.item_key)
                    valid = !item.hidden && IsRadialControlSupported(item) && !(item.radial_flags & CRIMSON_RADIAL_HIDE);
        if (!valid) return false;
    }
    if (HostConfigStore::Instance().HasRadialEntry(entry)) {
        if (!HostConfigStore::Instance().RemoveRadialEntry(entry)) return false;
        audio::Play(CRIMSON_SOUND_CANCEL);
        m_model.SetStatusBanner(I18nManager::Instance().GetText("cmm_radial_removed", "Removed from the wheel."));
        if (m_model.radialSelection) m_radialReturnRequested = true;
        return true;
    }
    if (!HostConfigStore::Instance().AddRadialEntry(entry)) return false;
    audio::Play(CRIMSON_SOUND_CONFIRM);
    m_model.SetStatusBanner(I18nManager::Instance().GetText("cmm_radial_added", "Added to the wheel."));
    if (m_model.radialSelection) m_radialReturnRequested = true;
    return true;
}

// 菜单打开时调用：记录打开动画起始时间并重置所有瞬时交互/弹窗/拖拽状态
// Called when the menu opens: record the open-animation start tick and reset all transient modal/edit/drag states
void UiController::NotifyOpened() {
    m_model.radialSelection = false;
    m_radialReturnRequested = false;
    // [GameCSS] cdcommon.css:7 #MainMenuDimmedView.cpp-show-panel 的打开音效。
    // [GameCSS] cdcommon.css:7 #MainMenuDimmedView.cpp-show-panel opens the menu.
    audio::Play(CRIMSON_SOUND_MENU_OPEN);
    m_clickEffect = {};
    m_guidePress = {};
    m_pressedButtonRowTick = 0;
    m_model.saveHold = {};
    m_model.resetHold = {};
    m_model.holdScope.clear();
    m_model.tooltip.Hide();
    m_model.openAnimStartTick = GetTickCount64();
    // 关闭淡出途中重新打开时保持当前进度继续淡入，避免亮度跳变
    // When reopened mid fade-out keep the current progress so brightness never jumps
    if (!m_model.isClosing) m_model.fadeProgress = 0.0f;
    m_model.fadeLastTick = 0;
    m_model.isClosing = false;
    m_model.menuAboveCustomPage = false;
    m_model.closeAnimStartTick = 0;
    m_model.animModalPrevMask = 0;
    m_model.isDraggingSlider = false;
    m_model.draggedRowIndex = SIZE_MAX;
    m_sliderDragSavePending = false;
    m_model.isDraggingScrollbar = false;
    m_model.isDraggingTextSel = false;
    CancelTextEdit();
    if (m_model.capturingRowIndex != SIZE_MAX) {
        OverlayInput::Instance().CancelKeybindCapture();
        m_model.capturingRowIndex = SIZE_MAX;
    }
    m_model.savePrompt = {};
    m_model.confirmModal = {};
    m_model.fileBrowser.active = false;
    m_model.fileBrowser.dropdown.clear();
    m_model.fileBrowser.matches.clear();
    m_model.fileBrowser.editingFileName = false;
    m_model.fileBrowser.isDraggingScrollbar = false;
    m_model.search.active = false;
    m_model.search.editing = false;
    m_model.multilineModal.active = false;
    m_model.multilineModal.confirmation = {};
    for (auto& exit : m_modalExits) exit = {};
}

// 菜单关闭时调用：记录关闭淡出动画起始节拍（若已在淡出中则保持当前进度，避免重复触发导致闪烁）
// Called when the menu begins closing: record the close fade-out start tick (idempotent if already closing so progress never resets)
void UiController::NotifyClosing() {
    m_model.savePrompt.hostSavePending = false;
    if (m_hostSaveBannerPending) m_model.statusBanner.clear();
    m_hostSaveBannerPending = false;
    ModRegistry::Instance().ResolveTabScroll({}, {}, 0, 0, m_model.tabScrollIdentity,
        m_model.scrollOffset, m_model.targetScrollOffset);
    if (!m_model.focusedCustomRowItemKey.empty()) {
        ModRegistry::Instance().NotifyCustomRowExit(m_model.focusedCustomRowModId, m_model.focusedCustomRowTabKey, m_model.focusedCustomRowItemKey);
        m_model.focusedCustomRowModId.clear();
        m_model.focusedCustomRowTabKey.clear();
        m_model.focusedCustomRowItemKey.clear();
    }
    // [GameCSS] cdcommon.css:8 #MainMenuDimmedView.cpp-hide-panel：只在关闭状态转换时播放。
    // [GameCSS] cdcommon.css:8 #MainMenuDimmedView.cpp-hide-panel: play only on the closing transition.
    if (!m_model.isClosing) audio::Play(CRIMSON_SOUND_MENU_CLOSE);
    m_model.saveHold.Cancel();
    m_model.resetHold.Cancel();
    m_model.tooltip.Hide();
    if (!m_model.isClosing) {
        m_model.isClosing = true;
        m_model.closeAnimStartTick = GetTickCount64();
        m_model.fadeLastTick = m_model.closeAnimStartTick;
    }
    // 拖动中关闭菜单也要保存最终值
    // Closing the menu mid-drag still saves the final value
    EndSliderDrag();
    m_model.isDraggingScrollbar = false;
    m_model.isDraggingTextSel = false;
    m_embeddedDraggingSlider = false;
    m_embeddedCapturing = false;
    m_embeddedEditing = false;
    m_embeddedControls.ClearAll();
    SyncCustomTabLifecycle(std::nullopt, {}, {});
}

// 重建后编辑或录制的目标行已消失时取消该操作，不让旧会话提交到其他行。
// After a rebuild, cancel a text edit or binding capture whose target row vanished so the old session never commits to another row.
void UiController::RebuildModel(const std::string& langCode) {
    const bool rowEdit = m_model.isEditingText && m_model.editingRowIndex != SIZE_MAX;
    const bool capturing = m_model.capturingRowIndex != SIZE_MAX;
    m_model.Rebuild(langCode);
    if (rowEdit && m_model.editingRowIndex == SIZE_MAX) CancelTextEdit();
    if (capturing && m_model.capturingRowIndex == SIZE_MAX) OverlayInput::Instance().CancelKeybindCapture();
}

bool UiController::SelectPageTab(const std::string& modId, const std::string& tabKey, const std::string& langCode) {
    auto& registry = ModRegistry::Instance();
    RegisteredMod mod;
    std::size_t index = 0;
    if (!registry.GetModSnapshot(modId, index, mod) || !mod.enabled) return false;
    registry.EnsureModTabsLoaded(index, langCode);
    if (!registry.GetModSnapshot(modId, index, mod) || !mod.enabled) return false;
    const auto tab = std::find_if(mod.tabs.begin(), mod.tabs.end(), [&](const auto& entry) { return entry.key == tabKey; });
    if (tab == mod.tabs.end()) return false;
    m_model.inDetail = true;
    m_model.activeModId = modId;
    m_model.activeModIndex = index;
    m_model.activeTabIndex = static_cast<std::size_t>(tab - mod.tabs.begin());
    m_model.selectedRowIndex = 0;
    m_model.scrollOffset = m_model.targetScrollOffset = 0.0f;
    m_model.tabs.clear();
    m_model.lastBuild = {};
    return true;
}

void UiController::SyncHostControlsPage(const ActiveCustomPage& page, const std::string& langCode) {
    if (page.UsesHostControls()) {
        if (!m_model.hostControlsPage) {
            m_pageNavigation = {m_model.inDetail, m_model.activeModId,
                m_model.inDetail && m_model.activeTabIndex < m_model.tabs.size()
                    ? m_model.tabs[m_model.activeTabIndex].tab_key : std::string{},
                m_model.selectedRowIndex, m_model.targetScrollOffset};
        }
        if (SelectPageTab(page.mod_id, page.page_id, langCode)) {
            m_model.hostControlsPage = true;
            return;
        }
        ModRegistry::Instance().CloseCustomPage(page.mod_id);
    }
    if (!m_model.hostControlsPage) return;
    m_model.hostControlsPage = false;
    if (!m_pageNavigation.inDetail || !SelectPageTab(m_pageNavigation.modId, m_pageNavigation.tabKey, langCode)) {
        ReturnToModListDirect();
    }
    m_model.selectedRowIndex = m_pageNavigation.selectedRow;
    m_model.scrollOffset = m_model.targetScrollOffset = m_pageNavigation.scroll;
    m_model.lastBuild = {};
    m_pageNavigation = {};
}

bool UiController::LeaveHostControlsPage(bool closeMenu) {
    auto& registry = ModRegistry::Instance();
    const auto page = registry.GetActiveCustomPage();
    if (!page.UsesHostControls()) return true;
    if (!closeMenu && page.return_to_game) return CloseCustomPageForBack();
    registry.CloseCustomPage(page.mod_id);
    return !(closeMenu || page.return_to_game);
}

bool UiController::CloseCustomPageForBack() {
    const auto page = ModRegistry::Instance().GetActiveCustomPage();
    if (page.return_to_game) {
        // mod 在菜单关闭时自行打开的页面：返回直接关闭整个菜单回游戏。
        // 页面留到淡出结束再关闭，淡出期间继续渲染页面自身，避免闪烁模组列表。
        // Page raised by the mod while the menu was closed: back closes the whole menu straight to the
        // game. The page stays up until the fade-out completes and keeps rendering itself meanwhile,
        // so the mod list never flashes in between.
        m_model.returnToGameFade = true;
        return false;
    }
    ModRegistry::Instance().CloseCustomPage();
    return true;
}

// 强制直接从详情页返回模组列表（不触发弹窗，供保存/丢弃后调用）
// Forcibly return from the detail page to the mod list directly (bypassing prompt, used after save/discard)
void UiController::ReturnToModListDirect() {
    CancelTextEdit();
    if (m_model.capturingRowIndex != SIZE_MAX) {
        OverlayInput::Instance().CancelKeybindCapture();
        m_model.capturingRowIndex = SIZE_MAX;
    }
    m_embeddedDraggingSlider = false;
    m_embeddedCapturing = false;
    m_embeddedEditing = false;
    m_embeddedControls.ClearAll();
    SyncCustomTabLifecycle(std::nullopt, {}, {});
    m_model.inDetail = false;
    m_model.selectedRowIndex = m_model.savedListIndex;
    m_model.scrollOffset = 0.0f;
    m_model.targetScrollOffset = 0.0f;
}

// 从详情页返回模组列表：若存在未保存修改且未开启自动保存，弹出保存询问模态框
// Return from the detail page to the mod list: if unsaved changes exist without auto-save, trigger the save prompt modal
void UiController::ReturnToModList() {
    // 收藏选择只改变导航，不保存或放弃此前已有的设置修改。
    // Favorite selection changes navigation without saving or discarding prior setting changes.
    if (m_model.radialSelection) { ReturnToModListDirect(); return; }
    CancelTextEdit();
    if (m_model.capturingRowIndex != SIZE_MAX) {
        OverlayInput::Instance().CancelKeybindCapture();
        m_model.capturingRowIndex = SIZE_MAX;
    }
    if (m_model.inDetail) {
        // 未保存修改拦截：弹出保存询问模态框
        // Intercept unsaved changes: trigger save prompt modal
        if (!HostConfigStore::Instance().GetSnapshot().auto_save &&
            ActiveModHasUnsavedChanges()) {
            m_model.savePrompt = {};
            m_model.savePrompt.active = true;
            m_model.savePrompt.exitTarget = SavePromptExitTarget::ReturnToModList;
            m_model.savePrompt.selectedButton = 0;
            return;
        }
        AutoSaveActiveMod();
        ReturnToModListDirect();
    }
}

// 若开启了自动保存，则保存当前模组并请求异步写盘
// Save the current mod and request an async write when auto-save is enabled
void UiController::AutoSaveActiveMod() {
    if (!HostConfigStore::Instance().GetSnapshot().auto_save) return;
    if (!m_model.inDetail) {
        if (const auto cp = ModRegistry::Instance().GetActiveCustomPage(); cp.active && !cp.mod_id.empty()) {
            if (!ModRegistry::Instance().SaveMod(SIZE_MAX, cp.mod_id.c_str(), true)) {
                m_model.SetStatusBanner(I18nManager::Instance().GetText("cmm_status_save_failed", "Could not save settings. Please try again."));
                return;
            }
            if (cp.mod_id != kHostModId) HostConfigStore::Instance().RequestAsyncSave();
        }
        return;
    }
    if (m_model.tabManaged) return;
    if (!ModRegistry::Instance().SaveMod(m_model.activeModIndex, m_model.activeModId.c_str(), true)) {
        m_model.SetStatusBanner(I18nManager::Instance().GetText("cmm_status_save_failed", "Could not save settings. Please try again."));
        return;
    }
    if (m_model.activeModId != kHostModId) HostConfigStore::Instance().RequestAsyncSave();
}

// 结束滑块拖动：拖动期间不逐帧保存，松开、取消或关闭时按需自动保存一次
// End a slider drag: nothing is saved per frame while dragging; release, cancel or close auto-saves once if needed
void UiController::EndSliderDrag() {
    m_model.isDraggingSlider = false;
    m_model.draggedRowIndex = SIZE_MAX;
    if (!m_sliderDragSavePending) return;
    m_sliderDragSavePending = false;
    // 关闭流程可能已统一保存，已无未保存修改时不重复回调
    // The close path may already have saved everything; skip a duplicate callback when nothing is unsaved
    if (ActiveModHasUnsavedChanges()) AutoSaveActiveMod();
}

// 关闭菜单时只保存确有宿主管理修改的模组，随后请求一次异步写盘。
// On close, save only mods with host-managed changes, then request one asynchronous write.
void UiController::SaveAllModsSilent() {
    const auto mods = ModRegistry::Instance().GetModsSnapshot();
    for (std::size_t i = 0; i < mods.size(); ++i) {
        // 自主管理页签的操作不会产生该标记，也不会额外触发配置回调。
        // Managed tab actions do not set this flag or trigger an extra config callback.
        if (mods[i].has_unsaved_changes) ModRegistry::Instance().SaveMod(i, mods[i].mod_id.c_str(), true);
    }
    HostConfigStore::Instance().RequestAsyncSave();
}

// 执行保存提示弹窗的指定选项（0=保存, 1=不保存, 2=取消）；返回 false 表示关闭菜单
// Execute the selected save-prompt choice (0=Save, 1=Discard, 2=Cancel); returns false to close the menu
bool UiController::ExecuteSavePromptChoice(int choice) {
    // [GameHTML] modalmessage.thtml:258,262,266：确认、丢弃与取消分开绑定。
    // [GameHTML] modalmessage.thtml:258,262,266: confirmation, discard and cancellation have distinct bindings.
    const bool held = choice >= 0 && static_cast<std::size_t>(choice) < m_model.savePrompt.keyguides.size() &&
        m_model.savePrompt.keyguides[choice].holdMs != 0;
    audio::Play(held ? CRIMSON_SOUND_TICK : choice == 0 ? CRIMSON_SOUND_CONFIRM : CRIMSON_SOUND_CANCEL);
    const auto target = m_model.savePrompt.exitTarget;
    if (choice == 0) {
        // 保存当前模组并执行退出目标
        // Save the current mod and execute the exit target
        if (!ModRegistry::Instance().SaveMod(m_model.activeModIndex, m_model.activeModId.c_str())) {
            m_model.savePrompt.pendingChoice = -1;
            m_model.savePrompt.saveFailed = true;
            m_model.SetStatusBanner(I18nManager::Instance().GetText("cmm_status_save_failed", "Could not save settings. Please try again."));
            return true;
        }
        if (m_model.activeModId == kHostModId) {
            m_model.savePrompt.hostSavePending = true;
            m_model.savePrompt.pendingChoice = -1;
            m_model.savePrompt.saveFailed = false;
            return true;
        }
        CaptureModalExit(1);
        m_model.savePrompt.active = false;
        HostConfigStore::Instance().RequestAsyncSave();
        if (target == SavePromptExitTarget::CloseMenu) return false;
        ReturnToModListDirect();
    } else if (choice == 1) {
        // 丢弃当前模组未保存修改并执行退出目标
        // Discard unsaved changes for the current mod and execute the exit target
        if (!ModRegistry::Instance().DiscardModChanges(m_model.activeModIndex, m_model.activeModId.c_str())) {
            m_model.savePrompt.pendingChoice = -1;
            return true;
        }
        if (m_model.activeModId == kHostModId) {
            m_model.savePrompt.hostSavePending = false;
            m_model.savePrompt.saveFailed = false;
            m_hostSaveBannerPending = false;
            m_model.statusBanner.clear();
        }
        CaptureModalExit(1);
        m_model.savePrompt.active = false;
        if (target == SavePromptExitTarget::CloseMenu) return false;
        ReturnToModListDirect();
    }
    // choice == 2 为取消，保留在当前页面。
    // choice == 2 is cancel; remain on the current page.
    if (choice == 2) {
        CaptureModalExit(1);
        m_model.savePrompt.active = false;
        m_model.savePrompt.hostSavePending = false;
    }
    return true;
}

// 执行通用确认弹窗选择（0 = 确认，1 = 取消）
// Execute the generic confirmation modal choice (0 = Confirm/Yes, 1 = Cancel/No)
void UiController::ExecuteConfirmModalChoice(int choice) {
    // [GameHTML] modalmessage.thtml:51,57：只在按键组完成确认后播放，动画不重复触发。
    // [GameHTML] modalmessage.thtml:51,57: play after the action bar confirms, never on animation frames.
    // [GameHTML] modalmessage.thtml:126 的 progress-time 确认使用 tick 事件。
    // [GameHTML] modalmessage.thtml:126 progress-time confirmation uses the tick event.
    const bool held = choice >= 0 && static_cast<std::size_t>(choice) < m_model.confirmModal.keyguides.size() &&
        m_model.confirmModal.keyguides[choice].holdMs != 0;
    audio::Play(held ? CRIMSON_SOUND_TICK : choice == 0 ? CRIMSON_SOUND_CONFIRM : CRIMSON_SOUND_CANCEL);
    CaptureModalExit(2);
    auto cm = m_model.confirmModal;
    m_model.confirmModal.active = false;
    if (choice != 0) return;

    if (cm.purpose == ConfirmModalPurpose::ButtonAction) {
        // 弹窗期间页面可能已变化：按键重新定位按钮，目标消失则取消。
        // The page may have changed while the modal was open: re-resolve the button by key and cancel when it is gone.
        if (!ResolveItemByKey(cm.mod_id, cm.tab_key, cm.item_key, cm.control_type, cm.mod_index, cm.tab_index, cm.sec_index, cm.item_index))
            return;
        ModRegistry::Instance().InteractWithItem(cm.mod_index, cm.tab_index, cm.sec_index, cm.item_index, 0, nullptr,
                                                 cm.mod_id.c_str(), cm.tab_key.c_str(), cm.item_key.c_str());
        AutoSaveActiveMod();
    } else if (cm.purpose == ConfirmModalPurpose::FileOverwrite) {
        CommitFileBrowserPath(cm.pendingFilePath);
    }
}

// 打开游戏设置风格文件浏览 / 文件夹选择 / 文件保存模态框
// Open the game-settings-styled file browser / folder picker / save dialog modal
void UiController::OpenFileBrowserForRow(const DisplayRow& row) {
    auto& fb = m_model.fileBrowser;
    fb.active = true;
    fb.ioRequest.reset();
    fb.ioTask.reset();
    fb.entries.clear();
    fb.confirmation = {};
    fb.mode = row.item.file_dialog_mode;
    fb.confirmOverwrite = (row.item.confirm_overwrite != 0);
    fb.title_utf8 = row.title_utf8;
    fb.filter_utf8 = row.item.file_filter;
    fb.targetModIndex = row.mod_index;
    fb.targetTabIndex = row.tab_index;
    fb.targetSecIndex = row.sec_index;
    fb.targetItemIndex = row.item_index;
    fb.targetModId = row.mod_id;
    fb.targetTabKey = RowTabKey(m_model, row);
    fb.targetItemKey = row.item.key;
    fb.targetControlType = row.item.control_type;
    fb.editingFileName = false;
    fb.editingPath = false;
    fb.selectedEntry = 0;
    fb.scrollOffset = 0.0f;
    fb.targetScrollOffset = 0.0f;
    fb.isDraggingScrollbar = false;
    fb.fileNameBuffer.clear();
    fb.driveMenuOpen = false;
    fb.driveFirstVisible = 0;
    fb.error_utf8.clear();

    fb.drives.clear();
    fb.fontPicker = row.item.control_type == CRIMSON_CONTROL_FONT;
    fb.dropdown.clear();
    fb.matches.clear();
    fb.allowGameFont = fb.fontPicker && std::find(row.item.options.begin(), row.item.options.end(), "Game") != row.item.options.end();
    fb.fontSearch.clear();
    fb.fontPreview = {};
    fb.fontCatalogApplied = false;
    if (row.item.HasOptionPicker()) {
        fb.dropdown = row.item.options;
        fb.currentOption = static_cast<std::uint32_t>(row.item.current_value.int_val);
        fb.currentDir.clear();
        fb.filter_utf8.clear();
        fb.mode = CRIMSON_FILE_OPEN;
        fb.FilterOptions({});
        return;
    }
    if (fb.fontPicker) {
        InitializeSystemFonts();
        fb.fontCatalog = GetSystemFontCatalog();
        fb.currentDir.clear();
        fb.fileNameBuffer = row.item.current_value.str_val;
        fb.mode = CRIMSON_FILE_OPEN;
        RefreshFileBrowserEntries();
        return;
    }
    fb.currentDir = row.item.initial_directory;
    fb.currentDriveIndex = 0;
    FileBrowserRequest request;
    request.operation = FileBrowserOperation::Open;
    request.path = row.item.current_value.str_val;
    request.initialDirectory = row.item.initial_directory;
    QueueFileBrowserIO(std::move(request));
}

// 刷新文件浏览器当前目录的子目录与符合扩展名过滤的文件条目
// Refresh subdirectories and extension-filtered files for the file browser's current directory
void UiController::RefreshFileBrowserEntries() {
    auto& fb = m_model.fileBrowser;
    fb.error_utf8.clear();
    fb.entries.clear();
    fb.selectedEntry = 0;
    fb.scrollOffset = 0.0f;
    fb.targetScrollOffset = 0.0f;
    fb.isDraggingScrollbar = false;
    if (fb.IsDropdown()) {
        fb.FilterOptions(fb.currentDir);
        return;
    }
    if (fb.fontPicker) {
        const auto add = [&](std::string name, std::string value) {
            std::string lower = name, query = fb.fontSearch;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            std::transform(query.begin(), query.end(), query.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (!query.empty() && lower.find(query) == std::string::npos) return;
            FileBrowserEntry entry{}; entry.name_utf8 = std::move(name); entry.full_path_utf8 = std::move(value);
            fb.entries.push_back(std::move(entry));
        };
        add(I18nManager::Instance().GetText("cmm_font_auto"), "Auto");
        if (fb.allowGameFont) add(I18nManager::Instance().GetText("cmm_font_game"), "Game");
        if (const auto* catalog = fb.fontCatalog ? fb.fontCatalog->Get() : nullptr) {
            for (const auto& family : *catalog) add(WideToUtf8(family.c_str()), WideToUtf8(family.c_str()));
            fb.fontCatalogApplied = true;
        }
        for (std::size_t i = 0; i < fb.entries.size(); ++i)
            if (fb.entries[i].full_path_utf8 == fb.fileNameBuffer) fb.selectedEntry = i;
        return;
    }

    QueueFileBrowserIO({FileBrowserOperation::List});
}

// 磁盘访问只提交拥有数据的请求；被替换的结果不会写回新的浏览会话。
// Submit only owning requests for disk access; replaced results never write into a new browsing session.
void UiController::QueueFileBrowserIO(FileBrowserRequest request) {
    auto& fb = m_model.fileBrowser;
    request.directory = fb.currentDir;
    request.filter = fb.filter_utf8;
    request.mode = fb.mode;
    fb.ioTask.reset();
    fb.ioRequest = std::move(request);
    fb.error_utf8 = I18nManager::Instance().GetText("cmm_file_loading", "Loading...");
    PollFileBrowserIO();
}

void UiController::PollFileBrowserIO() {
    auto& fb = m_model.fileBrowser;
    if (!fb.active || fb.UsesSearch()) { fb.ioRequest.reset(); fb.ioTask.reset(); return; }
    if (fb.ioRequest) {
        if (IsBackgroundLaneBusy(BackgroundLane::FileBrowser)) return;
        fb.ioTask = SubmitBackgroundTask<FileBrowserResult>(BackgroundLane::FileBrowser, BackgroundApartment::Mta,
            [request = *fb.ioRequest] { return ReadFileBrowser(request); });
        fb.ioRequest.reset();
        if (!fb.ioTask) {
            fb.error_utf8 = I18nManager::Instance().GetText("cmm_file_unavailable", "The file or folder is unavailable.");
            return;
        }
    }
    if (!fb.ioTask || fb.ioTask->Status() == BackgroundStatus::Pending) return;
    const auto task = std::exchange(fb.ioTask, {});
    const auto* result = task->Get();
    if (result && result->pathEdit && (!fb.editingPath || m_model.Editor().text != result->editorText)) return;
    if (!result || result->error != FileBrowserError::None) {
        fb.error_utf8 = result && result->error == FileBrowserError::InvalidName
            ? I18nManager::Instance().GetText("cmm_file_invalid_name", "Enter a valid file name.")
            : I18nManager::Instance().GetText("cmm_file_unavailable", "The file or folder is unavailable.");
        return;
    }
    if (result->pathEdit) CancelTextEdit();
    fb.error_utf8.clear();
    if (result->operation == FileBrowserOperation::Select &&
        (!result->selectedDirectory || fb.mode == CRIMSON_FILE_SELECT_FOLDER)) {
        if (fb.mode == CRIMSON_FILE_SAVE && fb.confirmOverwrite && result->exists) {
            auto& cm = m_model.confirmModal;
            cm = {};
            cm.active = true;
            cm.purpose = ConfirmModalPurpose::FileOverwrite;
            cm.title_utf8 = I18nManager::Instance().GetText("cmm_file_overwrite_title", "Overwrite File?");
            cm.message_utf8 = I18nManager::Instance().GetText("cmm_file_overwrite_msg", "This file already exists. Overwrite it?") +
                "\n\n" + result->path;
            cm.yes_text_utf8 = I18nManager::Instance().GetText("cmm_file_overwrite_yes", "Overwrite");
            cm.no_text_utf8 = I18nManager::Instance().GetText("cmm_key_cancel", "Cancel");
            cm.selectedButton = 1;
            cm.pendingFilePath = result->path;
        } else CommitFileBrowserPath(result->path);
        return;
    }
    fb.currentDir = result->directory;
    if (result->operation == FileBrowserOperation::Open) {
        fb.drives = result->drives;
        fb.fileNameBuffer = result->fileName;
    } else if (result->operation == FileBrowserOperation::Select) fb.fileNameBuffer.clear();
    const auto root = WideToUtf8(std::filesystem::path(Utf8ToWide(fb.currentDir)).root_name().c_str());
    for (std::size_t i = 0; i < fb.drives.size(); ++i)
        if (_stricmp(root.c_str(), fb.drives[i].c_str()) == 0) { fb.currentDriveIndex = i; break; }
    fb.entries.clear();
    for (const auto& entry : result->entries) fb.entries.push_back({entry.name, entry.path, entry.directory});
    fb.selectedEntry = 0;
    fb.scrollOffset = fb.targetScrollOffset = 0.0f;
    fb.isDraggingScrollbar = false;
    if (result->truncated) fb.error_utf8 = I18nManager::Instance().GetText("cmm_file_truncated", "Too many entries: only part of this folder is shown.");
}

// 执行文件浏览器确认操作：保存模式下若目标文件已存在且启用覆盖确认，则弹出覆盖确认框
// Execute file browser confirmation: in save mode, if target exists and overwrite confirmation is enabled, open confirm modal
void UiController::CommitFileBrowserSelection() {
    auto& fb = m_model.fileBrowser;
    if (!fb.active) return;

    if (!fb.confirmation.approved) { fb.confirmation.requested=true; return; }
    fb.confirmation.approved=false;
    if (fb.IsDropdown()) {
        if (fb.selectedEntry >= fb.matches.size()) return;
        const auto choice = fb.matches[fb.selectedEntry];
        if (choice != fb.currentOption) {
            OwnedSettingValue value;
            value.type = CRIMSON_VALUE_INT;
            value.int_val = static_cast<std::int32_t>(choice);
            if (ModRegistry::Instance().ApplySettingChange(fb.targetModId, fb.targetTabKey, fb.targetItemKey,
                                                          value, &fb.dropdown)) AutoSaveActiveMod();
        }
        CloseFileBrowser();
        return;
    }
    if (fb.fontPicker) {
        if (fb.selectedEntry < fb.entries.size()) CommitFileBrowserPath(fb.entries[fb.selectedEntry].full_path_utf8);
        return;
    }

    if (fb.ioRequest || fb.ioTask) return;
    std::string targetPath;
    if (fb.mode == CRIMSON_FILE_SELECT_FOLDER) targetPath = fb.currentDir;
    else if (!fb.fileNameBuffer.empty()) {
        const auto path = std::filesystem::path(Utf8ToWide(fb.currentDir)) / std::filesystem::path(Utf8ToWide(fb.fileNameBuffer));
        targetPath = WideToUtf8(path.c_str());
    } else if (fb.selectedEntry < fb.entries.size()) targetPath = fb.entries[fb.selectedEntry].full_path_utf8;
    if (targetPath.empty()) {
        fb.error_utf8 = I18nManager::Instance().GetText("cmm_file_enter_name", "Enter a file name.");
        return;
    }
    FileBrowserRequest request;
    request.operation = FileBrowserOperation::Select;
    request.path = std::move(targetPath);
    QueueFileBrowserIO(std::move(request));
}

void UiController::BeginFileNameEdit() {
    BeginFileBrowserTextEdit(false);
}

// 路径与文件名共用编辑会话、选区、滚动和输入法；目录跳转不提交文件选择。
// Paths and filenames share editing sessions, selection, scrolling and IME; directory navigation never submits a file selection.
void UiController::BeginFileBrowserTextEdit(bool path) {
    auto& fb = m_model.fileBrowser;
    if (fb.UsesSearch() && !path) return;
    if (!fb.active || (!path && fb.mode == CRIMSON_FILE_SELECT_FOLDER)) return;
    fb.driveMenuOpen = false;
    fb.ioRequest.reset();
    fb.ioTask.reset();
    fb.error_utf8.clear();
    fb.editingFileName = !path;
    fb.editingPath = path;
    fb.confirmation = {};
    m_model.virtualKeyboard.symbolsOn = m_model.virtualKeyboard.controlOn = false;
    m_model.virtualKeyboard.pressedKey = -1;
    m_model.virtualKeyboard.symbolsOn = m_model.virtualKeyboard.controlOn = false;
    m_model.virtualKeyboard.pressedKey = -1;
    BeginTextEdit(path ? fb.currentDir : fb.fileNameBuffer, SIZE_MAX, false, false, false, true);
}

// 开始内置文本编辑：设置编辑模式与目标行、载入文本并把光标放到末尾、按设备打开虚拟键盘，清空撤销历史与滚动后通知输入层。
// Begin a built-in text edit: configure mode and target, load text, position the caret, initialize keyboard and undo state, then notify input.
// resetKeyboardCursor 为真时同时复位虚拟键盘的 Shift 与选中键。
// When resetKeyboardCursor is true, also reset the virtual keyboard's Shift state and selected key.
void UiController::BeginTextEdit(std::string text, std::size_t rowIndex, bool multiline, bool numeric, bool hexColor,
                                 bool resetKeyboardCursor) {
    m_model.isEditingText = true;
    m_model.editingMultiline = multiline;
    m_model.editingNumeric = numeric;
    m_model.editingIsHexColor = hexColor;
    m_model.editingRowIndex = rowIndex;
    m_model.Editor().text = std::move(text);
    m_model.Editor().caret = m_model.Editor().text.size();
    m_model.Editor().anchor = m_model.Editor().caret;
    m_model.virtualKeyboard.active = (OverlayInput::Instance().GetActiveDevice() == InputDevice::Gamepad) ||
                                     (HostConfigStore::Instance().GetSnapshot().force_gamepad_ui || HostConfigStore::Instance().GetSnapshot().force_virtual_keyboard);
    if (resetKeyboardCursor) {
        m_model.virtualKeyboard.shiftOn = false;
        m_model.virtualKeyboard.selectedRow = 0;
        m_model.virtualKeyboard.selectedCol = m_model.editingNumeric || m_model.editingIsHexColor ? 0 : 1;
    }
    m_model.Editor().ResetHistory();
    m_model.EditScroll() = {};
    OverlayInput::Instance().SetTextEditing(true, m_model.editingMultiline);
}

void UiController::CommitFileBrowserDirectory() {
    auto& fb = m_model.fileBrowser;
    if (fb.UsesSearch()) {
        fb.currentDir = m_model.Editor().text;
        if (fb.fontPicker) fb.fontSearch = fb.currentDir;
        CancelTextEdit(); RefreshFileBrowserEntries(); return;
    }
    auto text = m_model.Editor().text;
    if (text.size() >= 2 && text.front() == '"' && text.back() == '"') text = text.substr(1, text.size() - 2);
    FileBrowserRequest request;
    request.operation = FileBrowserOperation::Directory;
    request.path = std::move(text);
    request.pathEdit = fb.editingPath;
    request.editorText = m_model.Editor().text;
    QueueFileBrowserIO(std::move(request));
}

// 最终将文件路径写入设置项并关闭文件浏览器
// Commit the final file path to the target setting item and close the file browser
void UiController::CommitFileBrowserPath(const std::string& fullPath) {
    auto& fb = m_model.fileBrowser;
    // 浏览期间目标项可能已移动或移除：按键重新定位，目标消失则关闭浏览器而不写入其他条目。
    // The target may have moved or been removed while browsing: re-resolve by key and close without writing another item when gone.
    if (!ResolveItemByKey(fb.targetModId, fb.targetTabKey, fb.targetItemKey, fb.targetControlType,
                          fb.targetModIndex, fb.targetTabIndex, fb.targetSecIndex, fb.targetItemIndex)) {
        CloseFileBrowser();
        return;
    }
    if (!ModRegistry::Instance().SetItemTextValue(
        fb.targetModIndex, fb.targetTabIndex, fb.targetSecIndex, fb.targetItemIndex, fullPath,
        fb.targetModId.c_str(), fb.targetTabKey.c_str(), fb.targetItemKey.c_str())) {
        fb.error_utf8 = I18nManager::Instance().GetText("cmm_file_invalid_name", "Enter a valid file name.");
        return;
    }
    AutoSaveActiveMod();
    CloseFileBrowser();
}

// 用排版命中测试把鼠标坐标精准转换为 UTF-8 字节偏移（支持单行与多行点击定位和拖拽选区）
// Convert mouse coordinates to a UTF-8 byte offset via the layout hit test (for single- and multi-line click/drag selection)
std::size_t UiController::HitTestTextByteOffset(const std::string& utf8, const gfx::Rect& textRect,
                                                float mouseX, float mouseY, float scrollY, bool multiline) const {
    if (utf8.empty()) return 0;
    gfx::TextFormat* fmt = m_model.externalEditor ? m_model.externalEditor->format.Get() : (multiline ? m_theme.FormatEditMultiline() : m_theme.FormatValueLeft());
    if (!fmt) return utf8.size();

    const std::wstring w = Utf8ToWide(utf8);
    const float layoutW = std::max(10.0f, textRect.right - textRect.left);
    const float layoutH = multiline ? 20000.0f : std::max(16.0f, textRect.bottom - textRect.top);
    gfx::TextLayoutView* layout = m_theme.AcquireTextLayout(w, fmt, layoutW, layoutH);
    if (!layout) return utf8.size();

    // 命中结果给出 UTF-16 码元位置；尾随侧需加上该簇长度，与编辑器的 UTF-16 口径一致。
    // The hit reports a UTF-16 code-unit position; the trailing side adds the cluster length, matching the editor's UTF-16 offsets.
    rendering::TextHit hit{};
    const float localX = std::max(0.0f, mouseX - textRect.left + m_model.EditScroll().x);
    const float localY = std::max(0.0f, (mouseY - textRect.top) + scrollY);
    std::uint32_t wPos = static_cast<std::uint32_t>(w.size());
    if (layout->HitTestPoint(localX, localY, hit)) {
        wPos = hit.position + (hit.trailing ? hit.length : 0u);
        if (wPos > w.size()) wPos = static_cast<std::uint32_t>(w.size());
    }
    layout->Release();

    if (wPos == 0) return 0;
    const std::string prefix = WideToUtf8(w.substr(0, wPos).c_str());
    return std::min(prefix.size(), utf8.size());
}

// 打开居中弹窗式设置搜索
// Open the centered spotlight-style settings search modal
void UiController::CaptureModalExit(unsigned id) {
    if (id<1 || id>6 || m_modalExits[id].model) return;
    const auto now=GetTickCount64();
    auto& exit=m_modalExits[id];
    exit.model=std::make_unique<UiModel>();
    auto& snapshot=*exit.model;
    if (id==1) snapshot.savePrompt=m_model.savePrompt;
    if (id==2) snapshot.confirmModal=m_model.confirmModal;
    if (id==3) snapshot.search=m_model.search;
    if (id==4) snapshot.multilineModal=m_model.multilineModal;
    if (id==5 || id==6) snapshot.fileBrowser=m_model.fileBrowser;
    snapshot.textEditor=m_model.Editor();
    snapshot.editScroll=m_model.EditScroll();
    snapshot.isEditingText=m_model.isEditingText;
    snapshot.editingMultiline=m_model.editingMultiline;
    snapshot.keyguides=m_model.keyguides;
    exit.started=now;
    exit.initialAlpha=m_model.animModalStartTicks[id] ? ModalOpacity(now,m_model.animModalStartTicks[id],false) : 1;
    // [GameCSS] keyguide.css:316-329：保留关闭瞬间的 150ms 悬停展开进度，随整个原生弹窗共同淡出。
    // [GameCSS] keyguide.css:316-329: preserve the current 150ms hover reveal and fade it with the entire native modal.
    exit.mouse=m_frameMouse;
    exit.buttonAlpha=m_model.modalBtnAnimTick ? std::clamp(float(now-m_model.modalBtnAnimTick)/150.0f,0.0f,1.0f) : 1;
}

void UiController::CloseFileBrowser() {
    CloseDriveMenu();
    if (m_model.fileBrowser.active) CaptureModalExit(5);
    m_model.fileBrowser.active=false;
    m_model.fileBrowser.dropdown.clear();
    m_model.fileBrowser.matches.clear();
    m_model.fileBrowser.ioRequest.reset();
    m_model.fileBrowser.ioTask.reset();
    m_model.fileBrowser.editingFileName=false;
    m_model.fileBrowser.editingPath=false;
}

void UiController::CloseDriveMenu() {
    if (m_model.fileBrowser.driveMenuOpen) CaptureModalExit(6);
    m_model.fileBrowser.driveMenuOpen = false;
}

void UiController::ClearBrowserSearch() {
    auto& fb = m_model.fileBrowser;
    if (!fb.active || !fb.UsesSearch() || m_model.imeActive || m_model.imeCandidates.visible) return;
    if (fb.editingPath) {
        m_model.Editor().SelectAll();
        m_model.Editor().EraseSelection();
        m_model.EditScroll() = {};
    }
    fb.fontSearch.clear();
    fb.currentDir.clear();
    RefreshFileBrowserEntries();
}

void UiController::ClearSearchQuery() {
    if (!m_model.search.active || m_model.imeActive || m_model.imeCandidates.visible) return;
    m_model.Editor().SelectAll();
    m_model.Editor().EraseSelection();
    m_model.search.query.clear();
    m_model.search.selectedResult=0;
    m_model.search.scrollOffset=0;
    m_model.EditScroll()={};
}

void UiController::OpenSearchModal() {
    m_modalExits[3]={};
    m_model.search.active = true;
    m_model.search.editing = true;
    m_model.search.query.clear();
    m_model.search.selectedResult = 0;
    m_model.search.scrollOffset = 0.0f;
    BeginTextEdit({}, SIZE_MAX, false, false, false, false);
}

// 跳转到搜索弹窗中选中的结果（模组或指定页签的设置项）并关闭搜索弹窗
// Jump to the selected result in the search modal (mod or tab/item) and close the modal
void UiController::JumpToSearchResult(std::size_t resultIndex) {
    CaptureModalExit(3);
    if (resultIndex < m_model.search.results.size()) {
        const auto res = m_model.search.results[resultIndex];
        if (!m_model.inDetail) {
            if (RejectDisabledMod(res.mod_id)) {
                // 禁用的模组留在列表，只提示先启用。
                // A disabled mod stays in the list with only a hint to enable it first.
            } else {
                // 不保存过滤后的结果下标：返回列表时由 Rebuild 按 activeModId 找回真正的显示行
                // Do not save the filtered result index; Rebuild re-finds the true display row by activeModId on return
                m_model.activeModId = res.mod_id;
                m_model.activeModIndex = res.mod_index;
                m_model.activeTabIndex = 0;
                m_model.selectedRowIndex = 0;
                m_model.scrollOffset = 0.0f;
                m_model.targetScrollOffset = 0.0f;
                m_model.inDetail = true;
            }
        } else {
            m_model.activeTabIndex = res.tab_index;
            m_model.search.active = false;
            m_model.search.editing = false;
            m_model.search.query.clear();
            m_model.Rebuild(I18nManager::Instance().GetActiveLanguage());
            for (std::size_t i = 0; i < m_model.rows.size(); ++i) {
                if (m_model.rows[i].item.key == res.item_key) {
                    m_model.selectedRowIndex = i;
                    m_model.ScrollFocusIntoView();
                    break;
                }
            }
        }
    }
    m_model.search.active = false;
    m_model.search.editing = false;
    m_model.search.query.clear();
    CancelTextEdit();
}

// 统一处理关闭菜单请求（详情页存在未保存修改且未开启自动保存时弹出询问弹窗）；返回 false 表示立即关闭菜单
// Unified menu-close request handler (opens save prompt when in details with unsaved changes and auto-save off); returns false to close immediately
bool UiController::RequestCloseMenu() {
    if (m_model.radialSelection) { m_radialReturnRequested = true; return true; }
    if (m_model.inDetail && !HostConfigStore::Instance().GetSnapshot().auto_save &&
        ActiveModHasUnsavedChanges()) {
        // 打开保存提示前取消按键录制与文本编辑，避免录制分支抢先消费模态输入导致保存提示无法响应
        // Cancel keybind capture and text editing before opening the save prompt so the capture
        // branch cannot consume modal input first and leave the save prompt unanswerable
        if (m_model.capturingRowIndex != SIZE_MAX) {
            OverlayInput::Instance().CancelKeybindCapture();
            m_model.capturingRowIndex = SIZE_MAX;
        }
        if (m_model.isEditingText) CancelTextEdit();
        m_model.savePrompt = {};
        m_model.savePrompt.active = true;
        m_model.savePrompt.exitTarget = SavePromptExitTarget::CloseMenu;
        m_model.savePrompt.selectedButton = 0;
        return true;
    }
    return false;
}

// 按稳定的 mod_id 查询当前模组是否有未保存修改；注册表允许工作线程注销模组，
// 快照中的数字下标此后可能指向另一个模组，因此必须按 mod_id 重新定位
// Query unsaved changes for the active mod by its stable mod_id; the registry lets worker threads
// unregister mods, so a snapshot numeric index may since point at a different mod and must be re-resolved by mod_id
bool UiController::ActiveModHasUnsavedChanges() const {
    RegisteredMod mod;
    std::size_t index = 0;
    if (!ModRegistry::Instance().GetModSnapshot(m_model.activeModId, index, mod)) return false;
    return mod.has_unsaved_changes ||
        (mod.mod_id == kHostModId && HostConfigStore::Instance().MenuSaveFailed());
}

// 提交当前文本编辑：按编辑类型（十六进制颜色 / 数值 / 普通文本）把缓冲区写回模组设置
// Commit the active text edit: write the buffer back to the mod setting as hex color, number, or plain text depending on the edit mode
void UiController::CommitTextEdit() {
    if (!m_model.isEditingText) return;
    if (m_model.inputDialog) {
        ModRegistry::Instance().CompleteInputDialog(m_model.inputDialog, CRIMSON_DIALOG_YES, m_model.Editor().text);
        m_model.inputDialog = 0;
        m_model.isEditingText = false;
        m_model.virtualKeyboard.active = false;
        OverlayInput::Instance().SetTextEditing(false);
        audio::Play(CRIMSON_SOUND_CONFIRM);
        return;
    }
    if (m_model.fileBrowser.editingPath) { CommitFileBrowserDirectory(); return; }
    auto* confirmation=m_model.fileBrowser.editingFileName ? &m_model.fileBrowser.confirmation :
        m_model.multilineModal.active ? &m_model.multilineModal.confirmation : nullptr;
    if (confirmation && !confirmation->approved) { confirmation->requested=true; return; }
    if (m_model.externalEditor) {
        if (m_model.externalEditor->original != m_model.Editor().text) m_model.externalEditor->result |= CRIMSON_EDITOR_CHANGED;
        m_model.externalEditor->result |= CRIMSON_EDITOR_COMMITTED;
        m_model.externalEditor.reset();
        CancelTextEdit();
        return;
    }
    if (m_model.search.editing) {
        // 搜索弹窗确认：跳转到当前高亮的搜索结果并关闭弹窗
        // Search modal confirm: jump to the highlighted search result and close the modal
        JumpToSearchResult(m_model.search.selectedResult);
        return;
    }
    if (m_model.fileBrowser.active && m_model.fileBrowser.editingFileName) {
        // 文件名提交与保存共用覆盖检测入口，避免编辑中确认绕过覆盖提示。
        // Filename submission shares the save/overwrite check so confirming during editing cannot bypass the prompt.
        m_model.fileBrowser.fileNameBuffer = m_model.Editor().text;
        m_model.fileBrowser.editingFileName = false;
        CancelTextEdit();
        CommitFileBrowserSelection();
        return;
    }
    if (m_model.editingRowIndex < m_model.rows.size() || m_embeddedEditing) {
        const DisplayRow& row = m_embeddedEditing ? m_embeddedEditRow : m_model.rows[m_model.editingRowIndex];
        const std::string tabKey = m_embeddedEditing
            ? m_embeddedEditRow.tab_key
            : ((row.tab_index < m_model.tabs.size()) ? m_model.tabs[row.tab_index].tab_key : std::string());
        bool applied = false;
        if (m_model.editingIsHexColor) {
            // 十六进制颜色编辑：解析成功才应用
            // Hex color edit: apply only when parsing succeeds
            CrimsonColorRGBA col{};
            const bool rgbOnly = row.item.control_type == CRIMSON_CONTROL_COLOR_RGB;
            if (ParseHexColor(m_model.Editor().text, col, rgbOnly)) {
                OwnedSettingValue val;
                val.type = CRIMSON_VALUE_COLOR;
                val.color_val = col;
                applied = ModRegistry::Instance().ApplySettingChange(row.mod_id, tabKey, row.item.key, val);
            }
        } else if (m_model.editingNumeric) {
            // 数值编辑：去除首尾空白后要求完整消费，先检查有限性与整数范围再取整转换
            // Numeric edit: trim surrounding whitespace and require full consumption; check finiteness
            // and the integer range before rounding and converting
            std::string text = m_model.Editor().text;
            const auto first = text.find_first_not_of(" \t\r\n");
            const auto last = text.find_last_not_of(" \t\r\n");
            text = first == std::string::npos ? std::string() : text.substr(first, last - first + 1);
            float v = 0.0f;
            std::size_t pos = 0;
            bool parsed = false;
            try {
                v = std::stof(text, &pos);
                parsed = pos == text.size();
            } catch (...) {
                parsed = false;
            }
            if (parsed && std::isfinite(v)) {
                // 夹取到取值范围，整数项四舍五入取整
                // Clamp to the allowed range, round for integer items
                v = std::clamp(v, row.item.min_value, row.item.max_value);
                OwnedSettingValue val;
                bool inRange = true;
                if (row.item.is_integer) {
                    // 整数设置项使用 INT 类型存储；取整前先检查 int32 范围，避免 NaN 或越界转换结果不可靠
                    // Store integer settings as CRIMSON_VALUE_INT; check the int32 range before rounding
                    // so NaN or out-of-range conversions never produce unreliable results
                    const double rounded = std::round(static_cast<double>(v));
                    if (rounded >= static_cast<double>(std::numeric_limits<std::int32_t>::min()) &&
                        rounded <= static_cast<double>(std::numeric_limits<std::int32_t>::max())) {
                        val.type = CRIMSON_VALUE_INT;
                        val.int_val = static_cast<std::int32_t>(rounded);
                    } else {
                        inRange = false;
                    }
                } else {
                    val.type = CRIMSON_VALUE_FLOAT;
                    val.float_val = v;
                }
                if (inRange) applied = ModRegistry::Instance().ApplySettingChange(row.mod_id, tabKey, row.item.key, val);
            }
        } else {
            OwnedSettingValue val;
            val.type = CRIMSON_VALUE_STRING;
            val.str_val = m_model.Editor().text;
            applied = ModRegistry::Instance().ApplySettingChange(row.mod_id, tabKey, row.item.key, val);
        }
        if (applied && m_embeddedEditing) {
            m_embeddedControls.AddPendingFlag(row.mod_id, tabKey, row.item.key, CRIMSON_CONTROL_STATE_CHANGED);
        }
        if (applied) {
            AutoSaveActiveMod();
            CancelTextEdit();
        } else {
            // 应用失败：保留编辑会话并显示错误，避免输入被静默丢弃后仍自动保存并关闭编辑器
            // Apply failed: keep the editing session and show an error so the input is not silently
            // discarded while the editor still auto-saves and closes
            m_model.SetStatusBanner(I18nManager::Instance().GetText("cmm_status_apply_failed",
                "Could not apply that value. Check the input and try again."));
        }
        return;
    }
    CancelTextEdit();
}

// 取消文本编辑：清空全部编辑状态（缓冲区、光标、选区、IME）并通知输入层
// Cancel text editing: clear all edit state (buffer, caret, selection, IME) and notify the input layer
void UiController::CancelTextEdit() {
    m_embeddedEditing = false;
    if (m_model.inputDialog) {
        ModRegistry::Instance().CompleteInputDialog(m_model.inputDialog, CRIMSON_DIALOG_NO, {});
        m_model.inputDialog = 0;
        m_model.isEditingText = false;
        m_model.virtualKeyboard.active = false;
        OverlayInput::Instance().SetTextEditing(false);
        audio::Play(CRIMSON_SOUND_CANCEL);
        return;
    }
    if (m_model.search.active) CaptureModalExit(3);
    if (m_model.multilineModal.active) CaptureModalExit(4);
    if (m_model.externalEditor) {
        m_model.externalEditor->editor.text = m_model.externalEditor->original;
        m_model.externalEditor->editor.MoveTo(m_model.externalEditor->editor.text.size());
        m_model.externalEditor->editor.ResetHistory();
        m_model.externalEditor->result |= CRIMSON_EDITOR_CANCELLED;
        m_model.externalEditor.reset();
    }

    const bool wasSearch = m_model.search.editing;
    m_model.isEditingText = false;
    m_model.editingMultiline = false;
    m_model.editingNumeric = false;
    m_model.editingIsHexColor = false;
    m_model.editingRowIndex = SIZE_MAX;
    m_model.Editor().text.clear();
    m_model.Editor().caret = 0;
    m_model.Editor().anchor = 0;
    m_model.imeComposition.clear();
    m_model.imeCursorPos = -1;
    m_model.imeActive = false;
    m_model.imeCandidates = {};
    m_model.multilineModal.active = false;
    m_model.multilineModal.confirmation = {};
    m_model.fileBrowser.editingFileName = false;
    m_model.fileBrowser.editingPath = false;
    m_model.search.active = false;
    m_model.search.editing = false;
    m_model.isDraggingTextSel = false;
    if (wasSearch) {
        m_model.search.query.clear();
        m_model.search.results.clear();
    }
    m_model.virtualKeyboard.active = false;
    m_model.virtualKeyboard.shiftOn = false;
    m_model.virtualKeyboard.symbolsOn = m_model.virtualKeyboard.controlOn = false;
    m_model.virtualKeyboard.pressedKey = -1;
    m_model.virtualKeyboard.selectedRow = 0;
    m_model.virtualKeyboard.selectedCol = m_model.editingNumeric || m_model.editingIsHexColor ? 0 : 1;
    m_model.virtualKeyboard.keys.clear();
    OverlayInput::Instance().SetTextEditing(false, false);
}

// 删除当前选区文本（光标与选区锚点之间的部分），并把光标收拢到删除起点
// Delete the selected text between caret and selection anchor, then collapse the caret to the deletion start
void UiController::DeleteSelectedText() {
    m_model.Editor().EraseSelection();
}

// 在光标处插入 UTF-8 文本（先删除选区），超过长度上限则拒绝插入
// Insert UTF-8 text at the caret (deleting any selection first); reject when it would exceed maxLen
void UiController::InsertTextAtCaret(const std::string& utf8, std::size_t maxLen) {
    m_model.Editor().Insert(utf8, maxLen, m_model.editingMultiline);
}

// 多行编辑中上下移动光标：按字节列对齐到目标行，并回退到 UTF-8 字符边界
// Move the caret up/down one line in multiline editing: align to the same byte column on the target line and backtrack to a UTF-8 character boundary
void UiController::MoveCaretVertical(int lineDelta, bool extendSelection) {
    const auto rect = EditingTextRect();
    const auto w = Utf8ToWide(m_model.Editor().text);
    auto* layout = m_theme.AcquireTextLayout(w, m_model.externalEditor ? m_model.externalEditor->format.Get() : m_theme.FormatEditMultiline(), rect.right - rect.left, 20000.0f);
    if (!layout) return;
    const auto index = static_cast<UINT32>(Utf8ToWide(m_model.Editor().text.substr(0, m_model.Editor().caret)).size());
    float x = 0, y = 0, height = 0;
    bool resolved = false;
    // 绘制目标不提供「按文本位置取光标盒」的查询，改为按行内簇起点还原光标 x 与该行高度，口径与原先一致。
    // The drawing target has no caret-box-from-position query, so the caret x and line height are restored from
    // the line clusters, keeping the previous semantics.
    const auto& lines = layout->Layout().Lines();
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto& line = lines[i];
        const std::uint32_t lineEnd = line.start + line.length + line.trailing + line.newline;
        if (index > lineEnd && i + 1 < lines.size()) continue;
        y = line.top;
        height = line.height;
        x = line.x;
        for (std::size_t c = 0; c < line.clusters.size() && c < line.glyphs.size(); ++c) {
            const auto& cluster = line.clusters[c];
            if (cluster.position > index) break;
            // 光标在簇内时先取尾随侧；下一簇起点恰为光标位置时会被更精确的值覆盖。
            // Take the trailing side inside a cluster; an exact cluster origin at the caret overwrites it below.
            x = line.x + cluster.x + (index > cluster.position ? line.glyphs[c].advance : 0.0f);
            if (cluster.position == index) break;
        }
        resolved = true;
        break;
    }
    if (resolved) {
        auto& preferred = m_model.EditScroll().preferredCaretX;
        if (preferred < 0) preferred = x;
        const float targetY = y + (lineDelta < 0 ? -height * 0.5f : height * 1.5f);
        rendering::TextHit target{};
        if (layout->HitTestPoint(preferred, targetY, target)) {
            const auto offset = std::min<std::size_t>(w.size(), target.position + (target.trailing ? target.length : 0));
            m_model.Editor().MoveTo(WideToUtf8(w.substr(0, offset).c_str()).size(), extendSelection);
        }
    }
    layout->Release();
}

// [GameCSS] cdcommon.css:83-92 .builtin_editbox；与统一绘制器共用内边距，保证选区命中和滚动坐标一致。
// [GameCSS] cdcommon.css:83-92 .builtin_editbox; share renderer insets so selection hits and scrolling use identical coordinates.
gfx::Rect UiController::EditingTextRect() const {
    if (m_model.externalEditor) return m_model.externalEditor->textBounds;
    if (m_model.multilineModal.active) {
        const auto r = m_model.multilineModal.editorBounds;
        // [GameCSS] templatecommon.css:2994 .modal-message-input-text：45px 单行高度完整用于排版。
        // [GameCSS] templatecommon.css:2994 .modal-message-input-text: use the full 45px single-line height for layout.
        if (!m_model.editingMultiline) return {r.left + 14, r.top, r.right - 18, r.bottom};
        return {r.left + 14, r.top + 12, r.right - 18, r.bottom - 12};
    }
    if (m_model.search.active) {
        return m_model.search.TextBounds();
    }
    if (m_model.fileBrowser.editingPath) return m_model.fileBrowser.pathTextBounds;
    if (m_model.fileBrowser.editingFileName) {
        return m_model.fileBrowser.fileNameTextBounds;
    }
    const auto& row = m_embeddedEditing ? m_embeddedEditRow : m_model.rows[m_model.editingRowIndex];
    // [GameCSS] templatecommon.css:2994 .modal-message-input-text：命中区域与设置行编辑框的绘制位置一致。
    // [GameCSS] templatecommon.css:2994 .modal-message-input-text: match the hit-test origin to the rendered editor in the setting row.
    return {std::floor(row.controlBounds.left + 20.0f), std::floor(row.bounds.top + 4.0f),
            std::floor(row.controlBounds.right - 24.0f), std::floor(row.bounds.bottom - 4.0f)};
}

// 构建手柄虚拟键盘按键网格与几何布局：根据数值 / Hex 颜色 / 普通文本模式自动切换紧凑布局
// Build the gamepad virtual keyboard key grid and geometry: auto-switches compact layout for numeric / hex color / plain text modes
void UiController::BuildVirtualKeyboardLayout(const ViewportMetrics& vp) {
    auto& vk = m_model.virtualKeyboard;
    vk.keys.clear();
    if (!vk.active || !m_model.isEditingText) {
        vk.panelBounds = {0, 0, 0, 0};
        vk.previewBounds = {0, 0, 0, 0};
        vk.rowCount = 0;
        vk.choosingInputMethod = false;
        vk.inputMethodPage = 0;
        return;
    }

    const std::wstring lblShift   = Utf8ToWide(I18nManager::Instance().GetText("cmm_vk_shift", "Shift"));
    const std::wstring lblSpace   = Utf8ToWide(I18nManager::Instance().GetText("cmm_vk_space", "Space"));
    const std::wstring lblBksp    = Utf8ToWide(I18nManager::Instance().GetText("cmm_vk_backspace", "Backspace"));
    const std::wstring lblClear   = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_clear", "Clear"));
    const std::wstring lblNewline = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_newline", "Newline"));

    const std::wstring lblConfirm = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_confirm", "Confirm"));
    const std::wstring lblCancel  = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_cancel", "Cancel"));

    auto addCharRow = [&](int rowIdx, const char* const* chars, int count) {
        for (int c = 0; c < count; ++c) {
            VirtualKeyCell cell{};
            cell.kind = VirtualKeyKind::Char;
            cell.insertText = chars[c];
            cell.label = Utf8ToWide(cell.insertText);
            cell.row = rowIdx;
            cell.col = static_cast<float>(c);
            cell.colSpan = 1;
            vk.keys.push_back(std::move(cell));
        }
    };
    auto addActionKey = [&](int rowIdx, float colIdx, float span, VirtualKeyKind kind, const std::wstring& label) {
        VirtualKeyCell cell{};
        cell.kind = kind;
        cell.label = label;
        cell.row = rowIdx;
        cell.col = colIdx;
        cell.colSpan = span;
        vk.keys.push_back(std::move(cell));
    };

    int cols = 10;
    int rows = 5;
    if (m_model.editingNumeric) {
        // 数值模式：4x4 精简小键盘
        // Numeric mode: compact 4x4 numpad
        cols = 4;
        rows = 4;
        static constexpr const char* kR0[] = { "7", "8", "9" };
        static constexpr const char* kR1[] = { "4", "5", "6", "-" };
        static constexpr const char* kR2[] = { "1", "2", "3", "." };
        addCharRow(0, kR0, 3);
        addActionKey(0, 3, 1, VirtualKeyKind::Backspace, lblBksp);
        addCharRow(1, kR1, 4);
        addCharRow(2, kR2, 4);
        static constexpr const char* kZero[] = { "0" };
        addCharRow(3, kZero, 1);
        addActionKey(3, 1, 1, VirtualKeyKind::Clear, lblClear);
        addActionKey(3, 2, 1, VirtualKeyKind::Cancel, lblCancel);
        addActionKey(3, 3, 1, VirtualKeyKind::Confirm, lblConfirm);
    } else if (m_model.editingIsHexColor) {
        // Hex 颜色模式：5x4 十六进制小键盘
        // Hex color mode: compact 5x4 hex keypad
        cols = 5;
        rows = 4;
        static constexpr const char* kR0[] = { "0", "1", "2", "3", "A" };
        static constexpr const char* kR1[] = { "4", "5", "6", "7", "B" };
        static constexpr const char* kR2[] = { "8", "9", "C", "D", "E" };
        static constexpr const char* kR3[] = { "F", "#" };
        addCharRow(0, kR0, 5);
        addCharRow(1, kR1, 5);
        addCharRow(2, kR2, 5);
        addCharRow(3, kR3, 2);
        addActionKey(3, 2, 1, VirtualKeyKind::Backspace, lblBksp);
        addActionKey(3, 3, 1, VirtualKeyKind::Clear, lblClear);
        addActionKey(3, 4, 1, VirtualKeyKind::Confirm, lblConfirm);
    } else {
        // [GameCSS] settingsview.css:64-67 独立按钮材质；用户微软触摸键盘参考：13 单位宽、三排错位字母和顶部数字副标签。
        // [GameCSS] settingsview.css:64-67 independent button material; user Microsoft touch-keyboard reference: 13-unit width, staggered letters and upper digit legends.
        cols = 13;
        rows = 4;
        auto chars = [&](int row, float start, const char* text, const char* alternate = nullptr) {
            int index = 0;
            for (const char* ch = text; *ch; ++ch, ++index) {
                VirtualKeyCell cell{};
                cell.row = row; cell.col = start + index;
                char value = *ch;
                if (vk.shiftOn && value >= 'a' && value <= 'z') value = static_cast<char>(value - 'a' + 'A');
                else if (vk.shiftOn) {
                    const std::string plain = "1234567890-=[];'/,\\.";
                    const std::string shifted = "!@#$%^&*()_+{}:\"?<|>";
                    const auto position = plain.find(value);
                    if (position != std::string::npos) value = shifted[position];
                }
                cell.insertText.assign(1, value); cell.label = Utf8ToWide(cell.insertText);
                if (vk.controlOn) {
                    const bool chinese = I18nManager::Instance().GetActiveLanguage().starts_with("zho");
                    switch (*ch) {
                        case 'a': cell.label = chinese ? L"全选" : L"Select all"; break;
                        case 'c': cell.label = chinese ? L"复制" : L"Copy"; break;
                        case 'x': cell.label = chinese ? L"剪切" : L"Cut"; break;
                        case 'v': cell.label = chinese ? L"粘贴" : L"Paste"; break;
                        case 'z': cell.label = chinese ? L"撤销" : L"Undo"; break;
                        case 'y': cell.label = chinese ? L"重做" : L"Redo"; break;
                        default: break;
                    }
                }
                if (alternate && !vk.controlOn) cell.alternateText.assign(1, alternate[index]);
                vk.keys.push_back(std::move(cell));
            }
        };
        addActionKey(0, 0, 1, VirtualKeyKind::Cancel, L"Esc");
        chars(0, 1, vk.symbolsOn ? "1234567890" : "qwertyuiop", vk.symbolsOn ? nullptr : "1234567890");
        addActionKey(0, 11, 2, VirtualKeyKind::Backspace, lblBksp);
        addActionKey(1, 0, 1.5f, VirtualKeyKind::Tab, L"Tab");
        chars(1, 1.5f, vk.symbolsOn ? "@#$%&*()-+" : "asdfghjkl'", vk.symbolsOn ? nullptr : "         \"");
        addActionKey(1, 11.5f, 1.5f, m_model.editingMultiline ? VirtualKeyKind::Newline : VirtualKeyKind::Confirm,
                     m_model.editingMultiline ? lblNewline : lblConfirm);
        addActionKey(2, 0, 2, VirtualKeyKind::Shift, lblShift);
        chars(2, 2, vk.symbolsOn ? "[]=<>/\\:;" : "zxcvbnm,.", vk.symbolsOn ? "         " : "       ;:");
        addActionKey(2, 11, 2, VirtualKeyKind::Shift, lblShift);
        addActionKey(3, 0, 1.5f, VirtualKeyKind::Symbols, vk.symbolsOn ? L"ABC" : L"&123");
        addActionKey(3, 1.5f, 1.5f, VirtualKeyKind::Control, L"Ctrl");
        const auto inputMethods = TsfImeManager::Instance().GetInputMethods();
        std::wstring inputMethodName;
        for (const auto& profile : inputMethods) if (profile.active) inputMethodName = profile.name;
        addActionKey(3, 3, 1.5f, VirtualKeyKind::ToggleIme, inputMethodName);
        addActionKey(3, 4.5f, 5.5f, VirtualKeyKind::Space, lblSpace);
        addActionKey(3, 10, 1, VirtualKeyKind::MoveLeft, L"←");
        addActionKey(3, 11, 1, VirtualKeyKind::MoveRight, L"→");
        addActionKey(3, 12, 1, VirtualKeyKind::Confirm, lblConfirm);
    }

    const auto candidates = TsfImeManager::Instance().GetSnapshot();
    const bool hasCandidates = candidates.visible && !candidates.candidates.empty();
    // [GameCSS] cdcommon.css:88-92 编辑框单层边线；按用户微软参考把候选嵌入键盘工具栏。
    // [GameCSS] cdcommon.css:88-92 editbox single border; embed candidates in the keyboard toolbar following the user's Microsoft reference.
    const auto inputMethods = vk.choosingInputMethod ? TsfImeManager::Instance().GetInputMethods() : std::vector<InputMethodChoice>{};
    const bool showInputMethods = vk.choosingInputMethod && !inputMethods.empty();
    // [GameCSS] settingsview.css:64-67 独立按钮；系统名称每页最多四项，复用原生翻页提示避免多语言名称挤在一起。
    // [GameCSS] settingsview.css:64-67 independent buttons; show up to four system names per page with native paging hints to keep multilingual names readable.
    constexpr int methodsPerPage = 4;
    const int methodPages = (static_cast<int>(inputMethods.size()) + methodsPerPage - 1) / methodsPerPage;
    vk.inputMethodPage = std::clamp(vk.inputMethodPage, 0, std::max(0, methodPages - 1));
    const int methodStart = vk.inputMethodPage * methodsPerPage;
    const int methodCount = std::min(methodsPerPage, static_cast<int>(inputMethods.size()) - methodStart);
    const int toolbarCount = showInputMethods ? methodCount + (methodPages > 1 ? 2 : 0) : 0;
    if (showInputMethods) {
        if (methodPages > 1) addActionKey(rows, 0, 1, VirtualKeyKind::PreviousInputMethodPage, L"");
        for (int i = 0; i < methodCount; ++i) {
            const auto& method = inputMethods[methodStart + i];
            addActionKey(rows, static_cast<float>(i + (methodPages > 1 ? 1 : 0)), 1, VirtualKeyKind::InputMethod, method.name);
            vk.keys.back().candidateIndex = method.id;
        }
        if (methodPages > 1) addActionKey(rows, static_cast<float>(toolbarCount - 1), 1, VirtualKeyKind::NextInputMethodPage, L"");
    }
    vk.candidatesVisible = hasCandidates || showInputMethods;
    vk.rowCount = rows + (vk.candidatesVisible ? 1 : 0);
    vk.selectedRow = std::clamp(vk.selectedRow, 0, std::max(0, vk.rowCount - 1));
    // [GameCSS] gamecommon.css:9,31-34 .fit-all/.bottom/.left/.right；用户要求的触摸键盘式屏幕全宽贴底布局。
    // [GameCSS] gamecommon.css:9,31-34 .fit-all/.bottom/.left/.right; user-requested touch keyboard docks across the full screen bottom.
    // [GameCSS] settingsview.css:14 height:48px；templatecommon.css:2973 padding-top/bottom:10px，沿用原生行尺度。
    // [GameCSS] settingsview.css:14 height:48px; templatecommon.css:2973 padding-top/bottom:10px, retaining native row sizing.
    // [GameCSS] selection.css:47 .slider-disabled-action-layer-grid：沿用原生材质；72px 键高和留白按用户参考键盘适配。
    // [GameCSS] selection.css:47 .slider-disabled-action-layer-grid: retain native material; adapt 72px keys and spacing to the user reference.
    const float keyH = 72.0f, gap = 8.0f, padX = 20.0f, padTop = 16.0f, padBot = 16.0f;
    const float toolbarH = 36.0f;
    const float panelLeft = -vp.originX / vp.scale;
    const float panelW = vp.renderW / vp.scale;
    const float panelH = padTop + toolbarH + gap + rows * (keyH + gap) - gap + padBot;
    const float panelBottom = (vp.renderH - vp.originY) / vp.scale;
    const float panelTop = panelBottom - panelH;
    vk.panelBounds = gfx::MakeRect(panelLeft, panelTop, panelLeft + panelW, panelBottom);
    vk.previewBounds = {};
    const float gridW = std::min({panelW - padX * 2.0f, vp.viewW - padX * 2.0f, 1500.0f});
    const float keyW = (gridW - (cols - 1) * gap) / cols;
    const float gridLeft = (vp.viewW - gridW) * 0.5f;
    const float gridTop = panelTop + padTop;
    for (auto& k : vk.keys) {
        if (k.row == rows) {
            const float width = (gridW - gap * (toolbarCount - 1)) / toolbarCount;
            const float left = gridLeft + k.col * (width + gap);
            k.bounds = {left, gridTop, left + width, gridTop + toolbarH};
            continue;
        }
        const float x0 = gridLeft + static_cast<float>(k.col) * (keyW + gap);
        const float w = static_cast<float>(k.colSpan) * keyW + static_cast<float>(k.colSpan - 1) * gap;
        const float y0 = gridTop + toolbarH + gap + static_cast<float>(k.row) * (keyH + gap);
        k.bounds = gfx::MakeRect(x0, y0, x0 + w, y0 + keyH);
    }
    if (hasCandidates && !showInputMethods) {
        // [GameCSS] gamecommon.css:9,33-35 .fit-all/.left/.right/.row；按用户要求候选在键盘内容容器内排列，先扣除翻页按钮及间距。
        // [GameCSS] gamecommon.css:9,33-35 .fit-all/.left/.right/.row; requested candidates stay inside the keyboard content container after reserving paging buttons and gaps.
        // [GameCSS] templatecommon.css:364 .interaction-keyguide-group-icon 的 27px 图标；翻页键适配为两倍工具栏行高的宽度以容纳宽按键图标。
        // [GameCSS] templatecommon.css:364 .interaction-keyguide-group-icon uses 27px icons; paging keys adapt to twice the toolbar height to accommodate wide key icons.
        const float left = gridLeft;
        const float right = gridLeft + gridW;
        // IME 写入的按键坐标也会被命中测试读取，统一使用当前视口的设计坐标。
        // Hit testing also reads IME key coordinates, so use design coordinates consistently in the current viewport.
        const auto translate = m_model.imeCandidates.visible ? vp.originX / vp.scale : 0.0f;
        const float pageKeyW = toolbarH * 2.0f;
        const float candidateLeft = left + pageKeyW + gap + translate;
        const float candidateRight = right - pageKeyW - gap + translate;
        // 直接使用原生第一页及当前页候选，不做后台补取或逐帧宽度重算。
        // Use the native first/current candidate page directly without background refills or per-frame width probing.
        auto items = Widgets::LayoutImeCandidates(m_theme, candidates, candidateRight - candidateLeft, false, gap);
        // [GameCSS] cdcommon_font.css:26 .font-text-minor-white；用户要求每个键盘候选在自己的容器中居中，保留现有 8px 键间距。
        // [GameCSS] cdcommon_font.css:26 .font-text-minor-white; the requested keyboard candidates center within their own containers while retaining existing 8px key gaps.
        float usedWidth = items.empty() ? 0.0f : gap * static_cast<float>(items.size() - 1);
        for (const auto& item : items) usedWidth += item.width;
        const float spareWidth = std::max(0.0f, candidateRight - candidateLeft - usedWidth);
        if (!items.empty()) for (auto& item : items) {
            item.width += spareWidth / static_cast<float>(items.size());
            item.inset = std::max(0.0f, (item.width - item.textWidth) * 0.5f);
        }
        addActionKey(rows, 0, 1, VirtualKeyKind::PreviousCandidatePage, L"");
        vk.keys.back().bounds = {left + translate, gridTop, left + pageKeyW + translate, gridTop + toolbarH};
        if (!items.empty()) vk.keys.back().candidateIndex = items.front().index > items.size()
            ? items.front().index - static_cast<std::uint32_t>(items.size()) : 0u;
        float x = candidateLeft;
        int column = 1;
        for (const auto& item : items) {
            addActionKey(rows, static_cast<float>(column++), 1, VirtualKeyKind::Candidate, item.label);
            vk.keys.back().candidateIndex = item.index;
            vk.keys.back().bounds = {x, gridTop, &item == &items.back() ? candidateRight : x + item.width, gridTop + toolbarH};
            x += item.width + gap;
        }
        addActionKey(rows, static_cast<float>(column), 1, VirtualKeyKind::NextCandidatePage, L"");
        vk.keys.back().bounds = {right - pageKeyW + translate, gridTop, right + translate, gridTop + toolbarH};
        if (!items.empty()) vk.keys.back().candidateIndex = items.back().index + 1u;
    }
    // 可见候选数随内容变化，布局完成后再夹紧手柄焦点。
    // Visible candidate counts depend on content, so clamp gamepad focus after layout.
    const int rowKeyCount = static_cast<int>(std::count_if(vk.keys.begin(), vk.keys.end(),
        [&](const auto& key) { return key.row == vk.selectedRow; }));
    vk.selectedCol = std::clamp(vk.selectedCol, 0, std::max(0, rowKeyCount - 1));
}

// 激活虚拟键盘中的单个按键：输入字符或执行 Shift / 空格 / 退格 / 换行 / 清空 / 确认 / 取消
// Activate a single key on the virtual keyboard: insert char or execute Shift / Space / Backspace / Newline / Clear / Confirm / Cancel
void UiController::ActivateVirtualKey(const VirtualKeyCell& cell, std::size_t maxLen) {
    auto& input = OverlayInput::Instance();
    const bool composing = m_model.imeActive || m_model.imeCandidates.visible;
    if (m_model.imeCandidates.visible && (cell.kind == VirtualKeyKind::MoveLeft || cell.kind == VirtualKeyKind::MoveRight)) {
        const auto kind = cell.kind == VirtualKeyKind::MoveLeft ? VirtualKeyKind::PreviousCandidatePage : VirtualKeyKind::NextCandidatePage;
        for (const auto& key : m_model.virtualKeyboard.keys) if (key.kind == kind) {
            input.BrowseImeCandidate(key.candidateIndex, kind == VirtualKeyKind::PreviousCandidatePage);
            return;
        }
    }
    if (composing) {
        UINT key = 0;
        switch (cell.kind) {
            case VirtualKeyKind::Backspace: key = VK_BACK; break;
            case VirtualKeyKind::Space: key = VK_SPACE; break;
            case VirtualKeyKind::Confirm: case VirtualKeyKind::Newline: key = VK_RETURN; break;
            case VirtualKeyKind::Cancel: key = VK_ESCAPE; break;
            case VirtualKeyKind::MoveLeft: key = m_model.imeCandidates.visible ? VK_PRIOR : VK_LEFT; break;
            case VirtualKeyKind::MoveRight: key = m_model.imeCandidates.visible ? VK_NEXT : VK_RIGHT; break;
            default: break;
        }
        if (key && input.QueueVirtualKey(key)) return;
    }
    switch (cell.kind) {
        case VirtualKeyKind::Char:
            if (m_model.virtualKeyboard.controlOn) {
                const auto c = static_cast<char>(std::tolower(static_cast<unsigned char>(cell.insertText[0])));
                VirtualKeyCell command;
                switch (c) {
                    case 'a': command.kind = VirtualKeyKind::SelectAll; break;
                    case 'c': command.kind = VirtualKeyKind::Copy; break;
                    case 'x': command.kind = VirtualKeyKind::Cut; break;
                    case 'v': command.kind = VirtualKeyKind::Paste; break;
                    case 'z': command.kind = m_model.virtualKeyboard.shiftOn ? VirtualKeyKind::Redo : VirtualKeyKind::Undo; break;
                    case 'y': command.kind = VirtualKeyKind::Redo; break;
                    default: m_model.virtualKeyboard.controlOn = false; return;
                }
                m_model.virtualKeyboard.controlOn = false;
                ActivateVirtualKey(command, maxLen);
                break;
            }
            if (!m_model.editingNumeric && !m_model.editingIsHexColor && !cell.insertText.empty() &&
                input.VirtualImeEnabled() && input.QueueVirtualCharacter(static_cast<unsigned char>(cell.insertText[0]))) break;
            InsertTextAtCaret(cell.insertText, maxLen);
            break;
        case VirtualKeyKind::ToggleIme:
            m_model.virtualKeyboard.choosingInputMethod = !m_model.virtualKeyboard.choosingInputMethod;
            m_model.virtualKeyboard.inputMethodPage = 0;
            input.RefreshInputMethods();
            if (m_model.virtualKeyboard.choosingInputMethod) {
                m_model.virtualKeyboard.selectedRow = 4;
                m_model.virtualKeyboard.selectedCol = 0;
            }
            break;
        case VirtualKeyKind::InputMethod:
            input.SelectInputMethod(cell.candidateIndex);
            m_model.virtualKeyboard.choosingInputMethod = false;
            m_model.virtualKeyboard.selectedRow = 0;
            m_model.virtualKeyboard.selectedCol = 1;
            break;
        case VirtualKeyKind::PreviousInputMethodPage:
        case VirtualKeyKind::NextInputMethodPage:
            m_model.virtualKeyboard.inputMethodPage += cell.kind == VirtualKeyKind::PreviousInputMethodPage ? -1 : 1;
            break;
        case VirtualKeyKind::Candidate:
            input.SelectImeCandidate(cell.candidateIndex);
            break;
        case VirtualKeyKind::PreviousCandidatePage:
        case VirtualKeyKind::NextCandidatePage:
            // 预读候选按实际可见词数继续翻页；不支持索引选择的输入法保留原生翻页路径。
            // Continue prefetched candidates after the visible entries; IMEs without indexed selection retain native paging.
            input.BrowseImeCandidate(cell.candidateIndex, cell.kind == VirtualKeyKind::PreviousCandidatePage);
            break;
        case VirtualKeyKind::Shift:
            m_model.virtualKeyboard.shiftOn = !m_model.virtualKeyboard.shiftOn;
            break;
        case VirtualKeyKind::Space:
            if (input.VirtualImeEnabled() && input.QueueVirtualCharacter(L' ')) break;
            InsertTextAtCaret(" ", maxLen);
            break;
        case VirtualKeyKind::Backspace:
            if (input.VirtualImeEnabled() && input.QueueVirtualKey(VK_BACK)) break;
            m_model.Editor().Erase(true);
            break;
        case VirtualKeyKind::Clear:
            m_model.Editor().SelectAll();
            m_model.Editor().EraseSelection();
            break;
        case VirtualKeyKind::Newline:
            if (!m_model.editingIsHexColor && !m_model.editingNumeric) {
                InsertTextAtCaret("\n", maxLen);
            }
            break;
        case VirtualKeyKind::Symbols: m_model.virtualKeyboard.symbolsOn = !m_model.virtualKeyboard.symbolsOn; break;
        case VirtualKeyKind::Tab: InsertTextAtCaret("    ", maxLen); break;
        case VirtualKeyKind::Control:
            m_model.virtualKeyboard.controlOn = !m_model.virtualKeyboard.controlOn;
            m_model.virtualKeyboard.symbolsOn = false;
            break;
        case VirtualKeyKind::MoveLeft: m_model.Editor().MoveHorizontal(true, m_model.virtualKeyboard.shiftOn, m_model.virtualKeyboard.controlOn); break;
        case VirtualKeyKind::MoveRight: m_model.Editor().MoveHorizontal(false, m_model.virtualKeyboard.shiftOn, m_model.virtualKeyboard.controlOn); break;
        case VirtualKeyKind::SelectAll: m_model.Editor().SelectAll(); break;
        case VirtualKeyKind::Undo: m_model.Editor().Undo(); break;
        case VirtualKeyKind::Redo: m_model.Editor().Redo(); break;
        case VirtualKeyKind::Copy:
        case VirtualKeyKind::Cut:
            if (m_model.Editor().HasSelection() && OverlayInput::WriteClipboardUtf8(OverlayInput::Instance().GetAttachedWindow(), m_model.Editor().SelectedText()) && cell.kind == VirtualKeyKind::Cut)
                m_model.Editor().EraseSelection();
            break;
        case VirtualKeyKind::Paste: InsertTextAtCaret(OverlayInput::ReadClipboardUtf8(OverlayInput::Instance().GetAttachedWindow()), maxLen); break;
        case VirtualKeyKind::Confirm:
            if ((m_model.fileBrowser.editingFileName || m_model.fileBrowser.editingPath || m_model.multilineModal.active) && !composing) {
                CommitTextEdit();
                break;
            }
            if (input.VirtualImeEnabled() && input.QueueVirtualKey(VK_TAB)) break;
            CommitTextEdit();
            break;
        case VirtualKeyKind::Cancel:
            if (input.VirtualImeEnabled() && input.QueueVirtualKey(VK_ESCAPE)) break;
            CancelTextEdit();
            break;
    }
}

// 构建可点击的虚拟手柄测试面板几何布局（锚定在右下角按键提示栏上方）
// Build the clickable virtual gamepad test panel layout (anchored above the bottom-right keyguide bar)
void UiController::BuildVirtualGamepadLayout(const ViewportMetrics& vp) {
    auto& gp = m_model.virtualGamepad;
    gp.buttons.clear();
    gp.active = HostConfigStore::Instance().GetSnapshot().virtual_gamepad_overlay;
    if (!gp.active) {
        gp.panelBounds = {0, 0, 0, 0};
        return;
    }

    // [GameCSS] templatecommon.css:364、settingsview.css:64-68：原生图标与独立按钮；按用户要求扩展为完整手柄测试布局。
    // [GameCSS] templatecommon.css:364 and settingsview.css:64-68: native icons and independent buttons; expand to the requested complete controller test layout.
    const float panelW = 496.0f, panelH = 208.0f;
    const float right = vp.viewW - 44.0f;
    const float bottom = m_model.virtualKeyboard.active && m_model.isEditingText
        ? m_model.virtualKeyboard.panelBounds.top - 8.0f : vp.KeyguideY() - 18.0f;
    const float left = right - panelW, top = bottom - panelH;
    gp.panelBounds = {left, top, right, bottom};
    auto add = [&](VirtualPadButtonId id, unsigned bit, float x, float y, float width, float height) -> VirtualPadButton& {
        gp.buttons.push_back({id, bit, {left+x, top+y, left+x+width, top+y+height}});
        return gp.buttons.back();
    };
    // [GameCSS] cdcommon.css:250-251 .keyguide-ps5-select 使用 40px 图标，测试面板在同一行均分空间。
    // [GameCSS] cdcommon.css:250-251 .keyguide-ps5-select uses a 40px box. Share the test panel row evenly.
    using Id = VirtualPadButtonId;
    const bool ps = HostConfigStore::Instance().GetGamepadIconStyle() == GamepadIconStyle::PlayStation;
    const float step = (panelW - 16.0f) / (ps ? 9.0f : 8.0f);
    const std::pair<Id, unsigned> topKeys[] = {{Id::LT,16}, {Id::LB,8}, {Id::View,5}, {Id::LS,6},
        {Id::Touchpad,18}, {Id::RS,7}, {Id::Start,4}, {Id::RB,9}, {Id::RT,17}};
    for (const auto& [id, bit] : topKeys) {
        if (!ps && id == Id::Touchpad) continue;
        add(id, bit, 12.0f + gp.buttons.size() * step, 12, step - 8.0f, 40);
    }
    auto cross = [&](float x, const VirtualPadButtonId* ids, const unsigned* bits, int stick) {
        const float offsets[4][2] = {{36,0},{36,72},{0,36},{72,36}};
        for (int i = 0; i < 4; ++i) {
            auto& button = add(ids[i], bits[i], x+offsets[i][0], 80+offsets[i][1], 36, 36);
            if (stick) {
                const short axisX = i == 2 ? -32767 : i == 3 ? 32767 : 0;
                const short axisY = i == 0 ? 32767 : i == 1 ? -32767 : 0;
                if (stick == 1) { button.leftX = axisX; button.leftY = axisY; }
                else { button.rightX = axisX; button.rightY = axisY; }
            }
        }
    };
    const VirtualPadButtonId dpad[] = {VirtualPadButtonId::Up, VirtualPadButtonId::Down, VirtualPadButtonId::Left, VirtualPadButtonId::Right};
    const VirtualPadButtonId ls[] = {VirtualPadButtonId::LeftStickUp, VirtualPadButtonId::LeftStickDown, VirtualPadButtonId::LeftStickLeft, VirtualPadButtonId::LeftStickRight};
    const VirtualPadButtonId rs[] = {VirtualPadButtonId::RightStickUp, VirtualPadButtonId::RightStickDown, VirtualPadButtonId::RightStickLeft, VirtualPadButtonId::RightStickRight};
    const VirtualPadButtonId face[] = {VirtualPadButtonId::Y, VirtualPadButtonId::A, VirtualPadButtonId::X, VirtualPadButtonId::B};
    const unsigned directions[] = {0,1,2,3}, leftStick[] = {6,6,6,6}, rightStick[] = {7,7,7,7}, faces[] = {15,12,14,13};
    cross(12, dpad, directions, 0); cross(132, ls, leftStick, 1);
    cross(252, rs, rightStick, 2); cross(372, face, faces, 0);

}

// 处理虚拟手柄测试面板的鼠标点击：把点击翻译为与真实手柄一致的动作或编辑操作；返回 true 表示点击已被消费
// Handle mouse clicks on the virtual gamepad test panel: translate clicks into exact gamepad actions/edits; returns true when consumed
bool UiController::HandleVirtualGamepadClick(const MouseState& mouse, std::vector<OverlayAction>& actions) {
    const auto& gp = m_model.virtualGamepad;
    auto& input = OverlayInput::Instance();
    const bool inside = gp.active && mouse.valid && PointInRect(mouse.x, mouse.y, gp.panelBounds);
    XINPUT_GAMEPAD state{};
    bool touchpad = false;
    if (inside && (mouse.leftDown || mouse.leftClicked)) {
        for (const auto& button : gp.buttons) {
            if (!PointInRect(mouse.x, mouse.y, button.bounds)) continue;
            state.sThumbLX = button.leftX; state.sThumbLY = button.leftY;
            state.sThumbRX = button.rightX; state.sThumbRY = button.rightY;
            if (!(state.sThumbLX || state.sThumbLY || state.sThumbRX || state.sThumbRY)) {
                if (button.padIconBit == 16) state.bLeftTrigger = 255;
                else if (button.padIconBit == 17) state.bRightTrigger = 255;
                else if (button.padIconBit == 18) touchpad = true;
                else state.wButtons = static_cast<WORD>(1u << button.padIconBit);
            }
            break;
        }
    }
    input.SetVirtualGamepadState(state, touchpad);
    if (inside && (mouse.leftDown || mouse.leftClicked || mouse.leftReleased)) input.SetActiveDevice(InputDevice::Gamepad);
    auto generated = input.ConsumePendingActions();
    actions.insert(actions.end(), generated.begin(), generated.end());
    return inside;

}

// 处理文本编辑状态下的输入：同时兼容手柄虚拟键盘、物理键盘与鼠标交互
// Handle input while text editing: supports gamepad virtual keyboard, physical keyboard and mouse interaction together
void UiController::ProcessTextEditInput(const ViewportMetrics& vp, const std::vector<OverlayAction>& actions, const MouseState& mouse) {
    // 编辑长度上限：优先取设置项自身的 max_length，否则多行 1024、单行 128
    // Edit length cap: prefer the item's own max_length, else 1024 for multiline, 128 for single-line
    const std::size_t maxLen = m_model.inputDialog ? m_model.inputDialogMaxBytes :
        m_model.fileBrowser.editingPath ? (m_model.fileBrowser.IsDropdown() ? 128u : 131072u) :
        m_model.externalEditor ? m_model.externalEditor->maxBytes :
        m_model.editingRowIndex < m_model.rows.size() && m_model.rows[m_model.editingRowIndex].item.max_length > 0
            ? m_model.rows[m_model.editingRowIndex].item.max_length : (m_model.editingMultiline ? 1024u : 128u);

    // 候选命中来自上一张已显示的帧；先记录它，再读取 IME 更新，避免点击落入底层编辑框。
    // Candidate bounds belong to the displayed frame; capture the hit before reading IME updates so clicks cannot reach the editor below.
    std::uint32_t clickedCandidate=UINT32_MAX;
    if (mouse.valid && mouse.leftClicked && m_model.imeCandidates.visible && !m_model.virtualKeyboard.active)
        for (const auto& [bounds,index]:m_model.imeCandidateHits)
            if (PointInRect(mouse.x,mouse.y,bounds)) { clickedCandidate=index; break; }
    const auto previousCandidates=clickedCandidate!=UINT32_MAX ? m_model.imeCandidates : ImeCandidateSnapshot{};
    const auto ev = OverlayInput::Instance().ConsumeTextEditEvents();
    const std::string beforeEdit = m_model.Editor().text;
    m_model.imeComposition = ev.imeComposition;
    m_model.imeCursorPos = ev.imeCursorPos;
    m_model.imeActive = ev.imeActive;
    m_model.imeCandidates = ev.imeCandidates;

    for (const auto& ke : ev.keyEvents) {
        auto& editor = m_model.Editor();
        if (ke.action != TextKeyAction::MoveUp && ke.action != TextKeyAction::MoveDown) m_model.EditScroll().preferredCaretX = -1;
        switch (ke.action) {
            case TextKeyAction::InsertText: InsertTextAtCaret(ke.text, maxLen); break;
            case TextKeyAction::Backspace: editor.Erase(true, ke.ctrlHeld); break;
            case TextKeyAction::Delete:
                if (m_model.search.active) ClearSearchQuery();
                else if (m_model.fileBrowser.active && m_model.fileBrowser.UsesSearch() && m_model.fileBrowser.editingPath) ClearBrowserSearch();
                else editor.Erase(false, ke.ctrlHeld);
                break;
            case TextKeyAction::MoveLeft: editor.MoveHorizontal(true, ke.shiftHeld, ke.ctrlHeld); break;
            case TextKeyAction::MoveRight: editor.MoveHorizontal(false, ke.shiftHeld, ke.ctrlHeld); break;
            case TextKeyAction::MoveUp: if (m_model.editingMultiline) MoveCaretVertical(-1, ke.shiftHeld); break;
            case TextKeyAction::MoveDown: if (m_model.editingMultiline) MoveCaretVertical(1, ke.shiftHeld); break;
            case TextKeyAction::Home: editor.MoveTo(ke.ctrlHeld ? 0 : editor.LineAt(editor.caret).first, ke.shiftHeld); break;
            case TextKeyAction::End: editor.MoveTo(ke.ctrlHeld ? editor.text.size() : editor.LineAt(editor.caret).second, ke.shiftHeld); break;
            case TextKeyAction::SelectAll: editor.SelectAll(); break;
            case TextKeyAction::Undo: editor.Undo(); break;
            case TextKeyAction::Redo: editor.Redo(); break;
            case TextKeyAction::Copy:
            case TextKeyAction::Cut:
                if (editor.HasSelection() && OverlayInput::WriteClipboardUtf8(
                        OverlayInput::Instance().GetAttachedWindow(), editor.SelectedText()) && ke.action == TextKeyAction::Cut)
                    editor.EraseSelection();
                break;
            case TextKeyAction::Paste:
                InsertTextAtCaret(OverlayInput::ReadClipboardUtf8(OverlayInput::Instance().GetAttachedWindow()), maxLen);
                break;
            case TextKeyAction::InsertNewline:
                if (m_model.editingMultiline) InsertTextAtCaret("\n", maxLen);
                break;
            case TextKeyAction::Confirm:
                if (m_model.externalEditor && beforeEdit != m_model.Editor().text) m_model.externalEditor->result |= CRIMSON_EDITOR_CHANGED;
                CommitTextEdit(); return;
            case TextKeyAction::Cancel: CancelTextEdit(); return;
        }
    }
    if (m_model.search.active) {
        // 搜索弹窗实时同步查询词，并用上下方向键切换高亮结果
        // Sync search modal query live and allow Up/Down arrows to navigate results
        m_model.search.query = m_model.Editor().text;
        for (const auto& ke : ev.keyEvents) {
            if (ke.action == TextKeyAction::MoveDown && !m_model.search.results.empty()) {
                if (m_model.search.selectedResult + 1 < m_model.search.results.size()) {
                    ++m_model.search.selectedResult;
                }
            } else if (ke.action == TextKeyAction::MoveUp && m_model.search.selectedResult > 0) {
                --m_model.search.selectedResult;
            }
        }
    }
    if (m_model.externalEditor && beforeEdit != m_model.Editor().text) m_model.externalEditor->result |= CRIMSON_EDITOR_CHANGED;

    if (clickedCandidate!=UINT32_MAX) {
        if (m_model.imeCandidates.visible && previousCandidates.pageStart==m_model.imeCandidates.pageStart &&
            previousCandidates.candidates==m_model.imeCandidates.candidates)
            OverlayInput::Instance().SelectImeCandidate(clickedCandidate);
        return;
    }

    // 手柄驱动虚拟键盘（若在编辑态下收到手柄方向键/A键且虚拟键盘未打开，自动唤出）
    // Gamepad drives the virtual keyboard (auto-opens if a gamepad nav/activate action arrives while editing)
    for (OverlayAction act : actions) {
        if (m_model.search.active && act==OverlayAction::ResetDefault) { ClearSearchQuery(); continue; }
        if (m_model.fileBrowser.active && m_model.fileBrowser.UsesSearch() &&
            (act == OverlayAction::ResetDefault || act == OverlayAction::ClearSearch)) { ClearBrowserSearch(); continue; }
        if (!m_model.virtualKeyboard.active &&
            (act == OverlayAction::NavUp || act == OverlayAction::NavDown ||
             act == OverlayAction::NavLeft || act == OverlayAction::NavRight ||
             act == OverlayAction::Activate)) {
            m_model.virtualKeyboard.active = true;
            m_model.virtualKeyboard.selectedRow = 0;
            m_model.virtualKeyboard.selectedCol = m_model.editingNumeric || m_model.editingIsHexColor ? 0 : 1;
            BuildVirtualKeyboardLayout(vp);
            continue;
        }
        if (act == OverlayAction::BackOrClose && m_model.virtualKeyboard.choosingInputMethod) {
            m_model.virtualKeyboard.choosingInputMethod = false;
            BuildVirtualKeyboardLayout(vp);
            continue;
        }
        if (act == OverlayAction::BackOrClose || act == OverlayAction::ToggleOpen || act == OverlayAction::SaveSettings) {
            VirtualKeyCell key;
            key.kind = act == OverlayAction::SaveSettings ? VirtualKeyKind::Confirm : VirtualKeyKind::Cancel;
            ActivateVirtualKey(key, maxLen);
            return;
        }
        if (act == OverlayAction::VirtualBackspace) {
            VirtualKeyCell key; key.kind = VirtualKeyKind::Backspace;
            ActivateVirtualKey(key, maxLen);
        }
        if (act == OverlayAction::ImePreviousPage || act == OverlayAction::ImeNextPage) {
            if (m_model.virtualKeyboard.choosingInputMethod) m_model.virtualKeyboard.inputMethodPage += act == OverlayAction::ImePreviousPage ? -1 : 1;
            else if (m_model.imeCandidates.visible) {
                const auto kind = act == OverlayAction::ImePreviousPage ? VirtualKeyKind::PreviousCandidatePage : VirtualKeyKind::NextCandidatePage;
                const auto& keys = m_model.virtualKeyboard.keys;
                const auto key = std::find_if(keys.begin(), keys.end(), [&](const auto& item) { return item.kind == kind; });
                if (m_model.virtualKeyboard.active && key != keys.end()) ActivateVirtualKey(*key, maxLen);
                else OverlayInput::Instance().QueueVirtualKey(act == OverlayAction::ImePreviousPage ? VK_PRIOR : VK_NEXT);
            }
            else m_model.virtualKeyboard.symbolsOn = !m_model.virtualKeyboard.symbolsOn;
            BuildVirtualKeyboardLayout(vp);
        }
        if (!m_model.virtualKeyboard.active) continue;

        auto& vk = m_model.virtualKeyboard;
        auto countColsInRow = [&](int r) -> int {
            int cnt = 0;
            for (const auto& k : vk.keys) if (k.row == r) ++cnt;
            return cnt;
        };
        switch (act) {
            case OverlayAction::NavUp:
            case OverlayAction::NavDown: {
                float center = 0;
                int index = 0;
                for (const auto& key : vk.keys) if (key.row == vk.selectedRow) {
                    if (index++ == vk.selectedCol) { center = (key.bounds.left + key.bounds.right) * 0.5f; break; }
                }
                const int visualRow = vk.candidatesVisible ? (vk.selectedRow == vk.rowCount - 1 ? 0 : vk.selectedRow + 1) : vk.selectedRow;
                const int next = (visualRow + (act == OverlayAction::NavUp ? vk.rowCount - 1 : 1)) % vk.rowCount;
                vk.selectedRow = vk.candidatesVisible ? (next == 0 ? vk.rowCount - 1 : next - 1) : next;
                float distance = FLT_MAX;
                index = 0;
                for (const auto& key : vk.keys) if (key.row == vk.selectedRow) {
                    const float d = std::fabs((key.bounds.left + key.bounds.right) * 0.5f - center);
                    if (d < distance) { distance = d; vk.selectedCol = index; }
                    ++index;
                }
                break;
            }
            case OverlayAction::NavLeft: {
                const int cnt = countColsInRow(vk.selectedRow);
                if (cnt > 0) vk.selectedCol = (vk.selectedCol + cnt - 1) % cnt;
                break;
            }
            case OverlayAction::NavRight: {
                const int cnt = countColsInRow(vk.selectedRow);
                if (cnt > 0) vk.selectedCol = (vk.selectedCol + 1) % cnt;
                break;
            }
            case OverlayAction::ResetDefault:
                // 手柄 Y 键：文本模式切换大小写并立即刷新键面，数值/Hex 模式清空输入
                // Gamepad Y button: toggles Shift in text mode and refreshes keys immediately; clears input in numeric/hex mode
                if (!m_model.editingNumeric && !m_model.editingIsHexColor) {
                    vk.shiftOn = !vk.shiftOn;
                    BuildVirtualKeyboardLayout(vp);
                } else {
                    m_model.Editor().SelectAll();
                    m_model.Editor().EraseSelection();
                }
                break;
            case OverlayAction::VirtualAlternate:
            case OverlayAction::Activate: {
                int idxInRow = 0;
                for (const auto& k : vk.keys) {
                    if (k.row != vk.selectedRow) continue;
                    if (idxInRow == vk.selectedCol) {
                        auto key = k;
                        if (act == OverlayAction::VirtualAlternate) {
                            if (key.alternateText.empty() || key.alternateText == " ") break;
                            key.insertText = key.alternateText;
                        }
                        ActivateVirtualKey(key, maxLen);
                        if (!m_model.isEditingText) return;
                        BuildVirtualKeyboardLayout(vp);
                        break;
                    }
                    ++idxInRow;
                }
                break;
            }
            default:
                break;
        }
    }

    auto& scroll = m_model.EditScroll();
    if (mouse.leftReleased || !mouse.leftDown) scroll.dragging = false;
    // 只命中实际绘制出来的滚动条：仅多行文本框绘制纵向滑块，单行输入框没有横向滚动条，
    // 其轨道几何虽仍由 UpdateBar 计算（位于输入框下方），但不得响应点击，否则会出现不可见的拖动热区。
    // Only hit-test the scrollbar that is actually drawn: only multiline fields draw the vertical thumb.
    // Single-line fields have no horizontal scrollbar; although UpdateBar still computes its track geometry
    // (below the input box), it must not respond to clicks, or an invisible drag hotzone would remain.
    const bool scrollBarVisible = scroll.vertical && scroll.maxY > 0.0f;
    if (mouse.leftClicked && scrollBarVisible && PointInRect(mouse.x, mouse.y, AsGfxRect(scroll.track))) {
        const float position = scroll.vertical ? mouse.y : mouse.x;
        const bool onThumb = PointInRect(mouse.x, mouse.y, AsGfxRect(scroll.thumb));
        scroll.dragOffset = onThumb ? position - (scroll.vertical ? scroll.thumb.top : scroll.thumb.left)
                                  : (scroll.vertical ? scroll.thumb.bottom - scroll.thumb.top : scroll.thumb.right - scroll.thumb.left) * 0.5f;
        scroll.dragging = mouse.leftDown;
        scroll.Drag(position);
        return;
    }
    if (scroll.dragging && scrollBarVisible) { scroll.Drag(scroll.vertical ? mouse.y : mouse.x); return; }
    if (mouse.wheelDelta != 0 && PointInRect(mouse.x, mouse.y, AsGfxRect(scroll.viewport))) {
        UINT lines = 3;
        SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
        // 字体栈不可用时文本样式可能为空；回退固定行高，避免空指针调用导致游戏进程崩溃
        // Text formats may be null when the font stack is unavailable; fall back to a fixed line height
        // so the wheel branch never makes a null call that could crash the game process
        const gfx::TextFormat* valueFormat = m_theme.FormatValueLeft();
        const float lineHeight = valueFormat ? valueFormat->GetFontSize() : 19.0f;
        const float amount = lines == WHEEL_PAGESCROLL ? scroll.viewport.bottom - scroll.viewport.top : static_cast<float>(lines) * lineHeight;
        if (scroll.vertical) scroll.y -= mouse.wheelDelta * amount;
        else scroll.x -= mouse.wheelDelta * amount;
        scroll.Clamp(); scroll.UpdateBar();
    }
    if (mouse.rightClicked) {
        return;
    }
    const std::wstring lblNewline = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_newline", "Newline"));
    auto& keyboard = m_model.virtualKeyboard;
    if (keyboard.pressedKey >= 0 && keyboard.pressedKey < static_cast<int>(keyboard.keys.size())) {
        auto key = keyboard.keys[keyboard.pressedKey];
        const bool held = mouse.leftDown && !key.alternateText.empty() && GetTickCount64() - keyboard.pressedTick >= GetDoubleClickTime();
        if (held || mouse.leftReleased) {
            keyboard.pressedKey = -1;
            if (PointInRect(mouse.x, mouse.y, key.bounds)) {
                if (held) { key.insertText = key.alternateText; key.kind = VirtualKeyKind::Char; }
                ActivateVirtualKey(key, maxLen);
                if (m_model.isEditingText) BuildVirtualKeyboardLayout(vp);
            }
            return;
        }
        if (!mouse.leftDown) keyboard.pressedKey = -1;
    }
    if (mouse.leftClicked) {
        // 若虚拟键盘处于开启态，优先命中虚拟键盘按键
        // When the virtual keyboard is active, prioritize virtual keyboard key hits
        if (m_model.virtualKeyboard.active) {
            for (const auto& k : m_model.virtualKeyboard.keys) {
                if (PointInRect(mouse.x, mouse.y, k.bounds)) {
                    if (mouse.leftDown) {
                        keyboard.pressedKey = static_cast<int>(&k - keyboard.keys.data());
                        keyboard.pressedTick = GetTickCount64();
                    } else {
                        const auto key = k;
                        ActivateVirtualKey(key, maxLen);
                        if (m_model.isEditingText) BuildVirtualKeyboardLayout(vp);
                    }
                    return;
                }
            }
            if (PointInRect(mouse.x, mouse.y, m_model.virtualKeyboard.panelBounds)) {
                return;
            }
        }
        if (m_model.imeActive) return;
        // 弹窗与普通输入共享底栏路由，避免弹窗外部点击逻辑吞掉取消或换行动作。
        // Modals and ordinary fields share footer routing so outside-click handling cannot swallow cancel or newline actions.
        for (const auto& guide : m_model.keyguides) {
            if (!Widgets::HitTestKeyguide(guide,mouse.x,mouse.y)) continue;
            if (guide.action == OverlayAction::ClearSearch) ClearBrowserSearch();
            else if (guide.label == lblNewline) InsertTextAtCaret("\n", maxLen);
            else if (guide.action == OverlayAction::BackOrClose) CancelTextEdit();
            else if (guide.action == OverlayAction::Activate || guide.action == OverlayAction::SaveSettings) CommitTextEdit();
            return;
        }
        if (m_model.externalEditor) {
            if (PointInRect(mouse.x, mouse.y, m_model.externalEditor->bounds)) {
                const auto pos = HitTestTextByteOffset(m_model.Editor().text, EditingTextRect(), mouse.x, mouse.y, m_model.EditScroll().y, m_model.editingMultiline);
                m_model.Editor().BeginSelection(pos, std::max(1u, mouse.clickCount), mouse.shiftHeld);
                m_model.isDraggingTextSel = mouse.leftDown;
            } else CommitTextEdit();
            return;
        }
        // 多行文本编辑模态框按钮与点击命中（支持鼠标精准定位光标与拖拽选区）
        // Multiline text editor modal button and area hit-testing (supports mouse click-to-caret and drag selection)
        if (m_model.multilineModal.active) {
            if (PointInRect(mouse.x, mouse.y, m_model.multilineModal.confirmBtnBounds)) {
                CommitTextEdit();
                return;
            }
            if (PointInRect(mouse.x, mouse.y, m_model.multilineModal.cancelBtnBounds)) {
                CancelTextEdit();
                return;
            }
            if (PointInRect(mouse.x, mouse.y, m_model.multilineModal.editorBounds)) {
                const auto& eb = m_model.multilineModal.editorBounds;
                const gfx::Rect tr = gfx::MakeRect(eb.left + 14.0f, eb.top + 12.0f, eb.right - 18.0f, eb.bottom - 12.0f);
                const std::size_t off = HitTestTextByteOffset(m_model.Editor().text, EditingTextRect(), mouse.x, mouse.y, m_model.EditScroll().y, m_model.editingMultiline);
                m_model.Editor().BeginSelection(off, std::max(1u, mouse.clickCount), mouse.shiftHeld);
                m_model.isDraggingTextSel = true;
                return;
            }
            if (PointInRect(mouse.x, mouse.y, m_model.multilineModal.panelBounds)) {
                return;
            }
            if (!m_model.inputDialog) CommitTextEdit();
            return;
        }
        // 搜索弹窗编辑时的点击处理（点击清空按钮、输入框或直接点击结果项跳转）
        // Click handling while the search modal is active (clear button, input box or clicking a result to jump)
        if (m_model.search.active) {
            for (const auto& key : m_model.search.actions.keyguides) if (Widgets::HitTestKeyguide(key,mouse.x,mouse.y)) {
                if (key.action==OverlayAction::ResetDefault) ClearSearchQuery();
                else CancelTextEdit();
                return;
            }
            if (PointInRect(mouse.x, mouse.y, m_model.search.barBounds)) {
                const std::size_t off = HitTestTextByteOffset(m_model.Editor().text, EditingTextRect(), mouse.x, mouse.y, 0.0f, false);
                m_model.Editor().BeginSelection(off, std::max(1u, mouse.clickCount), mouse.shiftHeld);
                m_model.isDraggingTextSel = true;
                return;
            }
            if (PointInRect(mouse.x, mouse.y, m_model.search.listBounds)) {
                for (std::size_t i = 0; i < m_model.search.results.size(); ++i) {
                    if (PointInRect(mouse.x, mouse.y, m_model.search.results[i].bounds)) {
                        JumpToSearchResult(i);
                        return;
                    }
                }
                return;
            }
            if (!PointInRect(mouse.x, mouse.y, m_model.search.panelBounds)) {
                CancelTextEdit();
                return;
            }
            return;
        }
        // 文件浏览器路径与文件名统一命中、选区及切换焦点。
        // File browser paths and filenames share hit testing, selection and focus transitions.
        if (m_model.fileBrowser.active && (m_model.fileBrowser.editingFileName || m_model.fileBrowser.editingPath)) {
            auto& fb = m_model.fileBrowser;
            const bool path = fb.editingPath;
            const bool hitPath = PointInRect(mouse.x, mouse.y, fb.pathBounds);
            const bool hitName = !fb.UsesSearch() && fb.mode != CRIMSON_FILE_SELECT_FOLDER && PointInRect(mouse.x, mouse.y, fb.fileNameBounds);
            if (hitPath || hitName) {
                if (path != hitPath) {
                    if (!path) fb.fileNameBuffer = m_model.Editor().text;
                    CancelTextEdit();
                    BeginFileBrowserTextEdit(hitPath);
                }
                const auto tr = EditingTextRect();
                const std::size_t off = HitTestTextByteOffset(m_model.Editor().text, tr, mouse.x, mouse.y, 0.0f, false);
                m_model.Editor().BeginSelection(off, std::max(1u, mouse.clickCount), mouse.shiftHeld);
                m_model.isDraggingTextSel = true;
                return;
            }
            if (PointInRect(mouse.x, mouse.y, fb.confirmBtnBounds)) { CommitTextEdit(); return; }
            if (PointInRect(mouse.x, mouse.y, fb.cancelBtnBounds)) { CloseFileBrowser(); CancelTextEdit(); return; }
            // 点击空白仅结束编辑；只有保存动作才提交路径与触发覆盖确认。
            // Clicking outside only ends editing; only a save action submits the path and triggers overwrite confirmation.
            if (!path) fb.fileNameBuffer = m_model.Editor().text;
            // 点击实时结果时保留屏幕上的筛选条件，避免下一帧重新定位到原选择。
            // Preserve the displayed filter when a click leaves the editor for a live result.
            if (fb.IsDropdown()) fb.currentDir = fb.optionQuery;
            CancelTextEdit();
            if (path) ProcessInputs(vp, {}, mouse, "");
            return;
        }
        const bool validRow = m_embeddedEditing || (m_model.editingRowIndex < m_model.rows.size());
        if (!validRow) {
            CommitTextEdit();
            return;
        }
        const auto& row = m_embeddedEditing ? m_embeddedEditRow : m_model.rows[m_model.editingRowIndex];
        if (!PointInRect(mouse.x, mouse.y, row.controlBounds)) {
            CommitTextEdit();
            return;
        }
        // 点击单行输入框内部：使用排版命中测试定位光标并开启拖拽选区
        // Clicking inside a single-line input box: position caret via the layout hit test and start drag selection
        const std::size_t off = HitTestTextByteOffset(m_model.Editor().text, EditingTextRect(), mouse.x, mouse.y, 0.0f, false);
        m_model.Editor().BeginSelection(off, std::max(1u, mouse.clickCount), mouse.shiftHeld);
        m_model.isDraggingTextSel = true;
    }

    if (mouse.leftReleased || !mouse.leftDown) {
        m_model.isDraggingTextSel = false;
    } else if (m_model.isDraggingTextSel && mouse.valid && !m_model.imeActive) {
        const auto tr = EditingTextRect();
        auto& scroll = m_model.EditScroll();
        // [GameCSS] cdcommon.css:72 .builtin-scroll-container：选择越过可见边缘时移动视区，速率与帧时间相关。
        // [GameCSS] cdcommon.css:72 .builtin-scroll-container: move the viewport when selection crosses an edge, using elapsed frame time.
        const float dx = mouse.x < tr.left ? mouse.x - tr.left : mouse.x > tr.right ? mouse.x - tr.right : 0;
        const float dy = mouse.y < tr.top ? mouse.y - tr.top : mouse.y > tr.bottom ? mouse.y - tr.bottom : 0;
        scroll.x += dx * m_frameSeconds * 8.0f;
        scroll.y += dy * m_frameSeconds * 8.0f;
        scroll.Clamp();
        m_model.Editor().DragSelection(HitTestTextByteOffset(m_model.Editor().text, tr, mouse.x, mouse.y, scroll.y, m_model.editingMultiline));
    }

    if (m_model.search.active && std::fabs(mouse.wheelDelta) > 0.01f &&
        PointInRect(mouse.x, mouse.y, m_model.search.listBounds)) {
        m_model.search.scrollOffset = std::max(0.0f, m_model.search.scrollOffset - mouse.wheelDelta * 100.0f);
    }
    // 搜索结果高亮边框仅随键盘选择或点击切换，鼠标悬停仅保留行内斜纹反馈。
    // Search result focus border follows keyboard selection or click; mouse hover keeps its own diagonal sweep.




}

// 把当前详情页（当前页签）的设置重置为默认值，成功时显示状态横幅
// Reset the current detail page (active tab) settings to defaults and show a status banner on success
void UiController::ResetCurrentPageDefaults(const std::string& langCode) {
    (void)langCode;
    if (!m_model.inDetail || m_model.tabManaged) return;
    // [GameHTML] settingsview.html:205 #OptionPresetKeyguideRestoreSet trigger-sound。
    // [GameHTML] settingsview.html:205 #OptionPresetKeyguideRestoreSet trigger-sound.
    audio::Play(CRIMSON_SOUND_DEFAULT);
    const char* tabKey = m_model.activeTabIndex < m_model.tabs.size() ? m_model.tabs[m_model.activeTabIndex].tab_key.c_str() : nullptr;
    if (ModRegistry::Instance().ResetToDefaults(m_model.activeModIndex, static_cast<int>(m_model.activeTabIndex),
                                                m_model.activeModId.c_str(), tabKey)) {
        AutoSaveActiveMod();
        m_model.SetStatusBanner(I18nManager::Instance().GetText("cmm_status_reset", "Default settings restored."));
    }
}

// 列表中切换焦点模组的启停；宿主自身与非模组行不响应。
// Toggle the focused mod in the list; the host itself and non-mod rows do not respond.
bool UiController::ToggleFocusedModEnabled() {
    if (m_model.inDetail || m_model.selectedRowIndex >= m_model.rows.size()) return false;
    const auto& row = m_model.rows[m_model.selectedRowIndex];
    if (row.kind != RowKind::ModHeader || !ModRegistry::CanDisableMod(row.mod_id)) return false;
    // 以保存的选择为准切换，待重启的模组也能撤销选择。
    // Toggle the stored choice so a restart-pending mod can revert it as well.
    const bool enable = !HostConfigStore::Instance().IsModEnabled(row.mod_id);
    audio::Play(CRIMSON_SOUND_DEFAULT);
    const std::string modId = row.mod_id;
    if (!ModRegistry::Instance().SetModEnabled(modId, enable)) return false;
    // 需要重启的模组由重启提示弹窗说明，其余显示状态横幅。
    // Restart-only mods are explained by the restart notice; others show a status banner.
    if (ModRegistry::Instance().IsModEnabled(modId) == enable) {
        m_model.SetStatusBanner(enable ? I18nManager::Instance().GetText("cmm_status_mod_enabled", "Mod enabled.")
                                       : I18nManager::Instance().GetText("cmm_status_mod_disabled", "Mod disabled."));
    }
    return true;
}

bool UiController::RejectDisabledMod(const std::string& modId) {
    if (ModRegistry::Instance().IsModEnabled(modId)) return false;
    m_model.SetStatusBanner(I18nManager::Instance().GetText("cmm_status_mod_disabled_open",
        "This mod is disabled. Enable it to open its settings."));
    return true;
}

// 保存当前模组的设置并请求异步写盘，同时显示状态横幅
// Save the current mod's settings, request an async write, and show a status banner
void UiController::SaveCurrentMod(const std::string& langCode) {
    (void)langCode;
    if (!m_model.inDetail || m_model.tabManaged) return;
    // [GameHTML] settingsview.html:222 #OptionPresetKeyguideApplySet trigger-sound。
    // [GameHTML] settingsview.html:222 #OptionPresetKeyguideApplySet trigger-sound.
    audio::Play(CRIMSON_SOUND_DEFAULT);
    if (!ModRegistry::Instance().SaveMod(m_model.activeModIndex, m_model.activeModId.c_str())) {
        m_model.SetStatusBanner(I18nManager::Instance().GetText("cmm_status_save_failed", "Could not save settings. Please try again."));
        return;
    }
    if (m_model.activeModId == kHostModId) {
        m_hostSaveBannerPending = true;
        return;
    }
    HostConfigStore::Instance().RequestAsyncSave();
    m_model.SetStatusBanner(I18nManager::Instance().GetText("cmm_status_saved", "Settings saved."));
}

// 左右方向键调整行值：颜色通道按 5 步进、日期/时间按选中段循环、其余交给注册表交互
// Adjust a row's value with left/right keys: color channels step by 5, date/time cycle the active segment, others delegate to the registry
void UiController::AdjustRowValue(DisplayRow& row, int direction) {
    if (m_model.radialSelection) return;
    if (row.item.read_only) return;
    // [GameHTML] selection.thtml:226,228：有效的离散控件输入使用默认声，自绘行由模组决定。
    // [GameHTML] selection.thtml:226,228: discrete control input uses the default sound; mods own custom rows.
    switch (row.kind) {
        case RowKind::Toggle: case RowKind::Slider: case RowKind::Number: case RowKind::Dropdown:
        case RowKind::ReorderItem: case RowKind::ColorChannel: case RowKind::Date: case RowKind::Time:
        case RowKind::MultiSelectOption: case RowKind::RangeSlider:
            audio::Play(CRIMSON_SOUND_DEFAULT); break;
        default: break;
    }
    if (row.kind == RowKind::ReorderItem) {
        // 如果是叠加层项，直接调用 MoveOverlayLayerOrder 并让焦点跟随移动
        // If this is an overlay layer item, call MoveOverlayLayerOrder directly and keep focus following the moved row
        if (row.item.key.starts_with("Overlay.Layer:")) {
            const auto rest = row.item.key.substr(14);
            const auto sep = rest.find(':');
            if (sep != std::string::npos) {
                const std::string modId = rest.substr(0, sep);
                const std::string layerId = rest.substr(sep + 1);
                if (ModRegistry::Instance().MoveOverlayLayerOrder(modId, layerId, direction)) {
                    const int nextRow = static_cast<int>(m_model.selectedRowIndex) + (direction < 0 ? -1 : 1);
                    if (nextRow >= 0 && static_cast<std::size_t>(nextRow) < m_model.rows.size() &&
                        m_model.rows[static_cast<std::size_t>(nextRow)].kind == RowKind::ReorderItem) {
                        m_model.selectedRowIndex = static_cast<std::size_t>(nextRow);
                        m_model.ScrollFocusIntoView();
                    }
                    AutoSaveActiveMod();
                }
                return;
            }
        }
        InteractRow(m_model, row, direction);
        AutoSaveActiveMod();
        return;
    }

    if (row.kind == RowKind::ColorChannel) {
        auto val = row.item.current_value;
        val.type = CRIMSON_VALUE_COLOR;
        std::uint8_t* chPtr = nullptr;
        // sub_index 0/1/2/3 分别对应 R/G/B/A 通道
        // sub_index 0/1/2/3 maps to the R/G/B/A channel
        switch (row.sub_index) {
            case 0: chPtr = &val.color_val.r; break;
            case 1: chPtr = &val.color_val.g; break;
            case 2: chPtr = &val.color_val.b; break;
            default: chPtr = &val.color_val.a; break;
        }
        *chPtr = static_cast<std::uint8_t>(std::clamp(static_cast<int>(*chPtr) + direction * 5, 0, 255));
        const std::string tabKey = (row.tab_index < m_model.tabs.size()) ? m_model.tabs[row.tab_index].tab_key : std::string();
        ModRegistry::Instance().ApplySettingChange(row.mod_id, tabKey, row.item.key, val);
        AutoSaveActiveMod();
        return;
    }

    if (row.kind == RowKind::Date) {
        // 日期编辑：activeSegment 决定当前调整 年/月/日 哪一段
        // Date edit: activeSegment decides which segment (year/month/day) is adjusted
        int y = 2026, m = 1, d = 1;
        std::sscanf(row.item.current_value.str_val.c_str(), "%d-%d-%d", &y, &m, &d);
        const std::uint8_t seg = m_model.activeSegment % 3u;
        if (seg == 0) y = std::clamp(y + direction, 1900, 2100);
        else if (seg == 1) m = ((m - 1 + direction + 12) % 12) + 1;
        // 闰年判定：能被 4 整除且不能被 100 整除，或能被 400 整除
        // Leap year rule: divisible by 4 and not by 100, or divisible by 400
        const bool leap = (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0));
        const int mdays[] = { 31, leap ? 29 : 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
        const int maxD = mdays[std::clamp(m, 1, 12) - 1];
        if (seg == 2) d = ((d - 1 + direction + maxD) % maxD) + 1;
        d = std::clamp(d, 1, maxD);
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", y, m, d);
        SetRowText(m_model, row, buf);
        AutoSaveActiveMod();
        return;
    }

    if (row.kind == RowKind::Time) {
        // 时间编辑：activeSegment 决定当前调整 时/分/秒 哪一段
        // Time edit: activeSegment decides which segment (hour/minute/second) is adjusted
        int hh = 12, mm = 0, ss = 0;
        std::sscanf(row.item.current_value.str_val.c_str(), "%d:%d:%d", &hh, &mm, &ss);
        const std::uint8_t seg = m_model.activeSegment % 3u;
        if (seg == 0) hh = (hh + direction + 24) % 24;
        else if (seg == 1) mm = (mm + direction + 60) % 60;
        else ss = (ss + direction + 60) % 60;
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", hh, mm, ss);
        SetRowText(m_model, row, buf);
        AutoSaveActiveMod();
        return;
    }

    if (row.kind == RowKind::CustomRow) return;

    if (row.kind == RowKind::MultiSelectOption) {
        auto val = row.item.current_value;
        val.type = CRIMSON_VALUE_INT;
        if (row.sub_index < 32u) {
            val.int_val = static_cast<std::int32_t>(static_cast<std::uint32_t>(val.int_val) ^ (1u << row.sub_index));
            const std::string tabKey = (row.tab_index < m_model.tabs.size()) ? m_model.tabs[row.tab_index].tab_key : std::string();
            ModRegistry::Instance().ApplySettingChange(row.mod_id, tabKey, row.item.key, val);
            AutoSaveActiveMod();
        }
        return;
    }

    if (row.kind == RowKind::RangeSlider) {
        float lo = row.item.min_value;
        float hi = row.item.max_value;
        crimson::ParseRangeValue(row.item.current_value.str_val, lo, hi);
        const float step = row.item.step;
        if (m_model.activeRangeThumb == 0) {
            lo = std::clamp(AdvanceNumericStep(lo,row.item.min_value,row.item.max_value,step,direction), row.item.min_value, hi);
        } else {
            hi = std::clamp(AdvanceNumericStep(hi,row.item.min_value,row.item.max_value,step,direction), lo, row.item.max_value);
        }
        const std::string formatted = crimson::FormatRangeValue(lo, hi, row.item.is_integer);
        SetRowText(m_model, row, formatted);
        AutoSaveActiveMod();
        return;
    }

    if (row.kind == RowKind::Toggle || row.kind == RowKind::Slider || row.kind == RowKind::Number ||
        row.kind == RowKind::Dropdown) {
        InteractRow(m_model, row, direction);
        AutoSaveActiveMod();
    }
}

// 根据虚拟鼠标 X 坐标设置滑块/颜色通道值（0..1 比例映射到取值范围，并按步长对齐）
// Set a slider/color-channel value from the virtual mouse X (map the 0..1 ratio into the value range, snapped to step)
void UiController::SetSliderFromMouseX(DisplayRow& row, float virtualMouseX) {
    if (row.item.read_only) return;
    const float trackW = row.sliderTrackBounds.right - row.sliderTrackBounds.left;
    if (trackW <= 1.0f) return;
    const float ratio = std::clamp((virtualMouseX - row.sliderTrackBounds.left) / trackW, 0.0f, 1.0f);
    const std::string tabKey = (row.tab_index < m_model.tabs.size()) ? m_model.tabs[row.tab_index].tab_key : std::string();

    if (row.kind == RowKind::ColorChannel) {
        auto val = row.item.current_value;
        val.type = CRIMSON_VALUE_COLOR;
        const auto v = static_cast<std::uint8_t>(std::lround(ratio * 255.0f));
        if (row.sub_index == 0) val.color_val.r = v;
        else if (row.sub_index == 1) val.color_val.g = v;
        else if (row.sub_index == 2) val.color_val.b = v;
        else val.color_val.a = v;
        // [GameHTML] selection.thtml:226,228：拖动只在离散值变化时发声，保持静止不会每帧触发。
        // [GameHTML] selection.thtml:226,228: dragging sounds only when the discrete value changes, never on idle frames.
        // 数值未变化时不回调、不保存；保存推迟到拖动结束
        // Unchanged values fire no callback and no save; saving is deferred to the end of the drag
        if (row.item.current_value.type == CRIMSON_VALUE_COLOR &&
            std::memcmp(&val.color_val, &row.item.current_value.color_val, sizeof(val.color_val)) == 0) return;
        audio::Play(CRIMSON_SOUND_DEFAULT);
        if (ModRegistry::Instance().ApplySettingChange(row.mod_id, tabKey, row.item.key, val)) m_sliderDragSavePending = true;
        return;
    }

    if (row.kind == RowKind::Slider) {
        const float range = row.item.max_value - row.item.min_value;
        const float v=SnapNumericStep(row.item.min_value+ratio*range,row.item.min_value,row.item.max_value,row.item.step);
        auto newVal = row.item.current_value;
        if (row.item.is_integer) {
            newVal.type = CRIMSON_VALUE_INT;
            newVal.int_val = static_cast<std::int32_t>(std::lround(v));
        } else {
            newVal.type = CRIMSON_VALUE_FLOAT;
            newVal.float_val = v;
        }
        // [GameHTML] selection.thtml:226,228：鼠标与方向输入共享音效，步长未变化时静音。
        // [GameHTML] selection.thtml:226,228: mouse and axis input share sound, with unchanged steps silent.
        // 步长未变化时也不回调、不保存
        // An unchanged step fires no callback and no save either
        const auto& cur = row.item.current_value;
        if (newVal.type == cur.type && ((newVal.type == CRIMSON_VALUE_INT && newVal.int_val == cur.int_val) ||
            (newVal.type == CRIMSON_VALUE_FLOAT && newVal.float_val == cur.float_val))) return;
        audio::Play(CRIMSON_SOUND_DEFAULT);
        if (ModRegistry::Instance().ApplySettingChange(row.mod_id, tabKey, row.item.key, newVal)) m_sliderDragSavePending = true;
        return;
    }

    if (row.kind == RowKind::RangeSlider) {
        float lo = row.item.min_value;
        float hi = row.item.max_value;
        crimson::ParseRangeValue(row.item.current_value.str_val, lo, hi);
        const float range = row.item.max_value - row.item.min_value;
        const float v=SnapNumericStep(row.item.min_value+ratio*range,row.item.min_value,row.item.max_value,row.item.step);
        if (m_model.draggedRangeThumb == 0) {
            lo = std::clamp(v, row.item.min_value, hi);
        } else {
            hi = std::clamp(v, lo, row.item.max_value);
        }
        const std::string formatted = crimson::FormatRangeValue(lo, hi, row.item.is_integer);
        // [GameHTML] selection.thtml:226,228：范围滑块沿用离散变更声。
        // [GameHTML] selection.thtml:226,228: range sliders reuse discrete change feedback.
        if (formatted == row.item.current_value.str_val) return;
        audio::Play(CRIMSON_SOUND_DEFAULT);
        if (SetRowText(m_model, row, formatted))
            m_sliderDragSavePending = true;
    }
}

// 交互自绘行先处理归一化动作；未识别或未消费的动作继续由宿主解释。
// Interactive custom rows handle normalized actions first; unrecognized or unconsumed actions continue through the host.
bool UiController::DispatchFocusedCustomRowAction(OverlayAction action) {
    if (m_model.isClosing || m_model.selectedRowIndex >= m_model.rows.size()) return false;
    const auto& row = m_model.rows[m_model.selectedRowIndex];
    if (row.kind != RowKind::CustomRow || !row.IsFocusable()) return false;
    CrimsonCustomInputEvent event{};
    event.kind = CRIMSON_INPUT_ACTION;
    switch (action) {
        case OverlayAction::NavUp: event.action = CRIMSON_NAV_UP; break;
        case OverlayAction::NavDown: event.action = CRIMSON_NAV_DOWN; break;
        case OverlayAction::NavLeft: event.action = CRIMSON_NAV_LEFT; break;
        case OverlayAction::NavRight: event.action = CRIMSON_NAV_RIGHT; break;
        case OverlayAction::Activate: event.action = CRIMSON_NAV_ACTIVATE; break;
        case OverlayAction::BackOrClose: event.action = CRIMSON_NAV_BACK; break;
        case OverlayAction::ResetDefault: event.action = CRIMSON_NAV_RESET; break;
        default: return false;
    }
    const std::string tabKey = row.tab_index < m_model.tabs.size() ? m_model.tabs[row.tab_index].tab_key : std::string();
    return ModRegistry::Instance().DispatchCustomRowInput(row.mod_id, tabKey, row.item.key, event);
}

// 激活（确认）当前行：模组头进入详情页，其余按行类型触发对应的交互与编辑模式。
// Activate the current row: a mod header enters its detail page and other rows trigger their interaction or editing mode.
void UiController::ActivateRow(DisplayRow& row, bool dispatchCustomInput) {
    if (m_model.radialSelection && row.kind != RowKind::ModHeader && row.kind != RowKind::Section) {
        AddFocusedToRadial();
        return;
    }
    // [GameHTML] settingsview.html:217,286,376：激活有效设置控件；只读项、文字和自绘行不补播。
    // [GameHTML] settingsview.html:217,286,376: activate valid settings controls; read-only, text and custom rows stay silent.
    switch (row.kind) {
        case RowKind::ModHeader: case RowKind::Section:
            audio::Play(CRIMSON_SOUND_DEFAULT); break;
        case RowKind::Button: case RowKind::EnumButton: case RowKind::Toggle: case RowKind::Dropdown: case RowKind::ReorderItem:
        case RowKind::Keybind: case RowKind::GamepadBind: case RowKind::ColorHeader:
        case RowKind::MultiSelectHeader: case RowKind::RangeSlider: case RowKind::FilePath:
        case RowKind::Text: case RowKind::Number: case RowKind::ColorHex:
            if (!row.item.read_only) audio::Play(CRIMSON_SOUND_DEFAULT);
            break;
        default: break;
    }
    if (row.kind == RowKind::ModHeader) {
        if (RejectDisabledMod(row.mod_id)) return;
        m_model.savedListIndex = m_model.selectedRowIndex;
        if (const auto modPage = ModRegistry::Instance().GetModCustomPage(row.mod_id)) {
            if (ModRegistry::Instance().OpenCustomPageFromBinding(row.mod_id, *modPage, false)) {
                m_model.menuAboveCustomPage = false;
                return;
            }
        }
        m_model.activeModId = row.mod_id;
        m_model.activeModIndex = row.mod_index;
        m_model.activeTabIndex = 0;
        m_model.selectedRowIndex = 0;
        m_model.scrollOffset = 0.0f;
        m_model.targetScrollOffset = 0.0f;
        m_model.inDetail = true;
        return;
    }
    if (row.kind == RowKind::Section && row.collapsible) {
        const auto mods = ModRegistry::Instance().GetModsSnapshot();
        // 按稳定键重新定位模组、页签与分区；任一身份不匹配就拒绝操作，仅通过边界检查的旧下标不得切换其他分区
        // Re-locate the mod, tab and section by stable keys; reject on any identity mismatch so a stale
        // index that merely passes bounds checks cannot toggle another section
        const auto modIt = std::find_if(mods.begin(), mods.end(), [&](const RegisteredMod& m) { return m.mod_id == row.mod_id; });
        if (modIt != mods.end()) {
            const auto tabIt = std::find_if(modIt->tabs.begin(), modIt->tabs.end(), [&](const RegisteredTab& t) { return t.key == row.tab_key; });
            if (tabIt != modIt->tabs.end()) {
                const auto secIt = std::find_if(tabIt->sections.begin(), tabIt->sections.end(), [&](const RegisteredSection& s) { return s.key == row.section_key; });
                if (secIt != tabIt->sections.end()) {
                    const std::string secKey = row.mod_id + ":" + tabIt->key + ":" + secIt->key;
                    if (m_model.toggledSections.contains(secKey)) m_model.toggledSections.erase(secKey);
                    else m_model.toggledSections.insert(secKey);
                }
            }
        }
        return;
    }
    if (row.item.read_only) return;

    switch (row.kind) {
        case RowKind::Button:
            if (!row.item.confirm_message.empty()) {
                // 按钮配置了确认弹窗属性：弹出原生风格自定义确认框，用户确认后再执行回调
                // Button has confirm_message configured: open native custom confirm modal before firing callbacks
                auto& cm = m_model.confirmModal;
                cm = {};
                cm.active = true;
                cm.purpose = ConfirmModalPurpose::ButtonAction;
                cm.title_utf8 = row.item.confirm_title.empty() ? row.title_utf8 : row.item.confirm_title;
                cm.message_utf8 = row.item.confirm_message;
                cm.yes_text_utf8 = row.item.confirm_yes_text;
                cm.no_text_utf8 = row.item.confirm_no_text;
                cm.selectedButton = 0;
                cm.mod_index = row.mod_index;
                cm.tab_index = row.tab_index;
                cm.sec_index = row.sec_index;
                cm.item_index = row.item_index;
                cm.mod_id = row.mod_id;
                cm.tab_key = RowTabKey(m_model, row);
                cm.item_key = row.item.key;
                cm.control_type = row.item.control_type;
                cm.pendingFilePath.clear();
                break;
            }
            InteractRow(m_model, row, 0);
            AutoSaveActiveMod();
            break;

        case RowKind::Dropdown:
            if (row.item.HasOptionPicker()) {
                NotifyRowActivated(m_model, row);
                OpenFileBrowserForRow(row);
                break;
            }
            [[fallthrough]];
        case RowKind::Toggle:
        case RowKind::EmptyRow:
        case RowKind::ReorderItem:
            if (row.item.key.starts_with("Overlay.Layer:")) {
                const auto rest = row.item.key.substr(14);
                const auto sep = rest.find(':');
                if (sep != std::string::npos) {
                    const std::string modId = rest.substr(0, sep);
                    const std::string layerId = rest.substr(sep + 1);
                    const bool nextEn = !row.item.current_value.bool_val;
                    ModRegistry::Instance().SetOverlayLayerEnabled(modId, layerId, nextEn);
                    AutoSaveActiveMod();
                    break;
                }
            }
            InteractRow(m_model, row, 0);
            AutoSaveActiveMod();
            break;

        case RowKind::Keybind:
            // 键盘绑定：进入仅键盘的录制捕获模式
            // Keyboard binding: start capture in keyboard-only mode
            NotifyRowActivated(m_model, row);
            m_model.capturingRowIndex = m_model.selectedRowIndex;
            OverlayInput::Instance().StartKeybindCapture(KeybindCaptureMode::KeyboardOnly,
                ModRegistry::Instance().GetBindingFilter(row.mod_id,RowTabKey(m_model, row),row.item.key));
            break;

        case RowKind::GamepadBind:
            // 手柄绑定：进入仅手柄的录制捕获模式
            // Gamepad binding: start capture in gamepad-only mode
            NotifyRowActivated(m_model, row);
            m_model.capturingRowIndex = m_model.selectedRowIndex;
            OverlayInput::Instance().StartKeybindCapture(KeybindCaptureMode::GamepadOnly,
                ModRegistry::Instance().GetBindingFilter(row.mod_id,RowTabKey(m_model, row),row.item.key));
            break;

        case RowKind::CustomRow: {
            // 底栏点击复用确认分发；键盘及手柄已经预先分发，避免单次确认执行两次。
            // Footer clicks reuse activation dispatch; keyboard and gamepad actions were dispatched first and must not execute twice.
            if (dispatchCustomInput) DispatchFocusedCustomRowAction(OverlayAction::Activate);
            break;
        }

        case RowKind::ColorHeader: {
            NotifyRowActivated(m_model, row);
            const std::string key = row.mod_id + ":" + row.item.key;
            // 展开/收起该颜色的 RGBA 通道子行
            // Toggle the expanded RGBA channel sub-rows of this color
            if (m_model.expandedColors.contains(key)) m_model.expandedColors.erase(key);
            else m_model.expandedColors.insert(key);
            break;
        }

        case RowKind::MultiSelectHeader: {
            NotifyRowActivated(m_model, row);
            const std::string key = row.mod_id + ":" + row.item.key;
            if (m_model.expandedMultiSelects.contains(key)) m_model.expandedMultiSelects.erase(key);
            else m_model.expandedMultiSelects.insert(key);
            break;
        }

        case RowKind::MultiSelectOption:
            AdjustRowValue(row, 1);
            break;

        case RowKind::RangeSlider:
            // 键盘/手柄按确认键切换当前调节的下界 (min) / 上界 (max) 游标
            // Keyboard/gamepad activate switches between adjusting the low (min) and high (max) thumb
            m_model.activeRangeThumb = (m_model.activeRangeThumb == 0u) ? 1u : 0u;
            break;

        case RowKind::FilePath:
            NotifyRowActivated(m_model, row);
            OpenFileBrowserForRow(row);
            break;

        case RowKind::Number:
            NotifyRowActivated(m_model, row);
            BeginTextEdit(FormatItemValueText(row.item), m_model.selectedRowIndex, false, true, false, true);
            break;

        case RowKind::Date:
        case RowKind::Time:
            NotifyRowActivated(m_model, row);
            // 手柄/键盘按下确认键：循环切换 年/月/日 或 时/分/秒 当前调节的分段（绝非文本输入框，保证手柄完全可控）
            // Gamepad/keyboard activate: cycle the active segment (Year/Month/Day or Hour/Minute/Second) (never an edit box, fully gamepad-controllable)
            m_model.activeSegment = (m_model.activeSegment + 1u) % 3u;
            break;

        case RowKind::Text:
            NotifyRowActivated(m_model, row);
            m_model.multilineModal.active = row.is_multiline_text;
            m_model.multilineModal.title_utf8 = row.title_utf8;
            BeginTextEdit(row.item.current_value.str_val, m_model.selectedRowIndex, row.is_multiline_text, false, false, true);
            break;

        case RowKind::ColorHex:
            BeginTextEdit(FormatItemValueText(row.item), m_model.selectedRowIndex, false, false, true, true);
            break;

        default:
            break;
    }
}

// 计算一帧的全部布局：页签栏、行列表（含视口裁剪剔除）、滚动条与底部按键提示栏的包围盒
// Compute the full frame layout: tab bar, row list (with viewport culling), scrollbar and bottom keyguide bar bounds
void UiController::ComputeLayout(const ViewportMetrics& vp, InputDevice dev, const std::string& langCode) {
    auto& browser = m_model.fileBrowser;
    if (browser.active && browser.IsDropdown()) {
        const auto& query = browser.editingPath ? m_model.Editor().text : browser.currentDir;
        if (browser.optionQuery != query) browser.FilterOptions(query);
    }
    if (browser.active && browser.fontPicker && !browser.fontCatalogApplied) {
        if (!browser.fontCatalog) { InitializeSystemFonts(); browser.fontCatalog = GetSystemFontCatalog(); }
        if (browser.fontCatalog && browser.fontCatalog->Get()) {
            // 清单到达时沿用当前选择与搜索条件，避免后台完成把焦点跳回初始值。
            // Preserve the current selection and search when the catalog arrives so completion cannot reset focus.
            const auto selected = browser.selectedEntry < browser.entries.size()
                ? browser.entries[browser.selectedEntry].full_path_utf8 : browser.fileNameBuffer;
            RefreshFileBrowserEntries();
            for (std::size_t i = 0; i < browser.entries.size(); ++i)
                if (browser.entries[i].full_path_utf8 == selected) { browser.selectedEntry = i; break; }
        }
    }
    m_model.visibleListHeight = vp.ListHeight();
    m_model.prevTabGuideBounds = {0, 0, 0, 0};
    m_model.nextTabGuideBounds = {0, 0, 0, 0};

    const bool showTabNavGuides = (dev == InputDevice::Gamepad) && m_model.inDetail && m_model.tabs.size() > 1u;
    // [GameCSS] templatecommon.css:4368,4371 .sub-item-list-wrap left:50px + #TabbarItemListWrap left:15px + margin-left:20px = 85px。
    // [GameCSS] templatecommon.css:4368,4371 .sub-item-list-wrap left:50px + #TabbarItemListWrap left:15px + margin-left:20px = 85px.
    float tabX = 85.0f;
    if (showTabNavGuides) {
        // [GameCSS] tabbar.css:50,93-94：容器 top=78，按键 translate-y=7px。
        // [GameCSS] tabbar.css:50,93-94: container top=78 and keyguide translate-y=7px.
        const float guideY = 85.0f;
        m_model.prevTabGuideBounds = gfx::MakeRect(Layout::kTabbarLeft, guideY,
                                                 Layout::kTabbarLeft + Layout::kTabKeyguideSize, guideY + Layout::kTabKeyguideSize);
        // [GameCSS] templatecommon.css:4414 .sub-tabbar-leftKeyGuide 绝对定位，不挤动页签容器。
        // [GameCSS] templatecommon.css:4414 .sub-tabbar-leftKeyGuide is absolutely positioned and does not shift the tab container.
    }

    for (auto& tab : m_model.tabs) {
        const std::wstring wt = Utf8ToWide(tab.display_title);
        const float measured = m_theme.MeasureTextWidth(wt, m_theme.FormatTab(), Layout::kTabMaxWidth);
        // [GameCSS] templatecommon.css:4406 .sub-tabbar-header-text width:160px；超长模组标题扩宽是项目扩展。
        // [GameCSS] templatecommon.css:4406 .sub-tabbar-header-text width:160px; expanding long mod titles is a project extension.
        const float tw = std::clamp(std::max(160.0f, measured + 28.0f), 160.0f, Layout::kTabMaxWidth);
        if (tabX + tw > vp.viewW - 180.0f) {
            // 超出右侧 180px 边界的页签直接隐藏（包围盒置空）
            // Tabs overflowing the right 180px margin are hidden (bounds zeroed)
            tab.bounds = {0, 0, 0, 0};
            continue;
        }
        tab.bounds = gfx::MakeRect(tabX, Layout::kTabbarTop, tabX + tw, Layout::kTabbarTop + Layout::kTabbarHeight);
        // [GameCSS] templatecommon.css:4368,4369,4406 页签 flex 容器和 header 未指定额外 gap 或项间 margin。
        // [GameCSS] templatecommon.css:4368,4369,4406 the tab flex container and headers specify no extra gap or inter-item margin.
        tabX += tw;
    }

    if (showTabNavGuides) {
        // [GameCSS] tabbar.css:50,93-94：容器 top=78，按键 translate-y=7px。
        // [GameCSS] tabbar.css:50,93-94: container top=78 and keyguide translate-y=7px.
        const float guideY = 85.0f;
        m_model.nextTabGuideBounds = gfx::MakeRect(tabX - 15.0f, guideY,
                                                 tabX - 15.0f + Layout::kTabKeyguideSize, guideY + Layout::kTabKeyguideSize);
    }

    // 真实精确计算长文本排版高度（严格使用绘制目标的排版度量，杜绝字符估算误差；计算后缓存避免每帧重复创建）
    // Accurately measure true layout height of long text (strictly the drawing target's layout metrics, cached to avoid recreating every frame)
    float contentTop = 0.0f;
    for (auto& row : m_model.rows) {
        if (row.kind == RowKind::Table && m_theme.FormatTable()) {
            // [GameCSS] settingsview.css:60,64：53px 为最小行高，25px 与 15px 为文字边距；超长正文按实际字体换行扩展。
            // [GameCSS] settingsview.css:60,64: use a 53px minimum height and 25px, 15px text margins; expand wrapped text using actual font metrics.
            const bool headers = !row.item.table_headers.empty();
            const std::size_t count = row.item.table_row_count + (headers ? 1u : 0u);
            const auto cols = std::max(1u, row.item.table_column_count);
            const float width = std::max(1.0f, Layout::kListWidth / cols - Layout::kTableCellLeft - Layout::kTableCellRight);
            if (row.table_width != width || row.table_format_revision != m_theme.TextFormatRevision() || row.table_heights.size() != count) {
                row.table_width = width;
                row.table_format_revision = m_theme.TextFormatRevision();
                row.table_heights.assign(count, Layout::kTableRowHeight);
                row.table_measured.assign(count, 0);
                row.table_offsets.resize(count + 1);
                for (std::size_t i = 0; i <= count; ++i) row.table_offsets[i] = i * Layout::kTableRowHeight;
                row.table_next_measure = 0;
            }
            const bool visible = contentTop <= m_model.scrollOffset + vp.ListHeight() &&
                contentTop + row.table_offsets.back() >= m_model.scrollOffset;
            if (visible) {
                // [GameCSS] settingsview.css:33 overflow-y:scroll：优先度量可见行，再分帧补齐，避免大表首次展开时集中排版。
                // [GameCSS] settingsview.css:33 overflow-y:scroll: measure visible rows first, then fill the cache across frames to avoid a large initial layout burst.
                std::size_t budget = 64;
                bool updated = false;
                const auto measure = [&](std::size_t line) {
                    if (!budget || row.table_measured[line]) return;
                    --budget;
                    updated = true;
                    float height = Layout::kTableRowHeight;
                    bool complete = true;
                    for (std::uint32_t c = 0; c < cols; ++c) {
                        const auto index = (headers && line ? line - 1 : line) * cols + c;
                        const std::string* text = headers && !line
                            ? (c < row.item.table_headers.size() ? &row.item.table_headers[c] : nullptr)
                            : (index < row.item.table_cells.size() ? &row.item.table_cells[index] : nullptr);
                        if (!text || text->empty()) continue;
                        const auto wide = Utf8ToWide(*text);
                        // 排版结果由主题缓存并在用后释放；高度直接取绘制目标的度量。
                        // The theme caches the layout and hands out a reference; the height comes straight from the drawing target's metrics.
                        gfx::TextLayoutView* layout = m_theme.AcquireTextLayout(wide, m_theme.FormatTable(), width, 16777216.0f);
                        if (layout) {
                            const auto& metrics = layout->GetMetrics();
                            height = std::max(height,
                                std::ceil(metrics.height) + Layout::kTableRowHeight - m_theme.FormatTable()->GetFontSize());
                            layout->Release();
                        } else complete = false;
                    }
                    row.table_heights[line] = height;
                    row.table_measured[line] = complete ? 1u : 0u;
                };
                const float localTop = std::max(0.0f, m_model.scrollOffset - contentTop);
                const auto at = std::upper_bound(row.table_offsets.begin(), row.table_offsets.end(), localTop);
                const std::size_t first = at == row.table_offsets.begin() ? 0 : static_cast<std::size_t>(at - row.table_offsets.begin() - 1);
                const std::size_t visibleCount = static_cast<std::size_t>(std::ceil(vp.ListHeight() / Layout::kTableRowHeight)) + 2;
                for (std::size_t i = first; i < count && i < first + visibleCount; ++i) measure(i);
                while (budget && row.table_next_measure < count) {
                    const auto line = row.table_next_measure++;
                    measure(line);
                }
                if (updated) {
                    const float oldAnchor = first < count ? row.table_offsets[first] : 0.0f;
                    row.table_offsets[0] = 0;
                    for (std::size_t i = 0; i < count; ++i) row.table_offsets[i + 1] = row.table_offsets[i] + row.table_heights[i];
                    // [GameCSS] settingsview.html:261 focus-scroll-mode="follow"：补齐上方行高时保持当前可见内容的位置。
                    // [GameCSS] settingsview.html:261 focus-scroll-mode="follow": keep visible content anchored while measuring preceding rows.
                    if (localTop > 0 && first < count) {
                        const float shift = row.table_offsets[first] - oldAnchor;
                        m_model.scrollOffset += shift;
                        m_model.targetScrollOffset += shift;
                    }
                }
            }
            row.row_height = std::max(Layout::kTableRowHeight, row.table_offsets.back());
        }
        if (row.kind == RowKind::LongText && !row.chart &&
            (!row.long_layout || row.long_format_revision != m_theme.TextFormatRevision())) {
            std::wstring combined = Utf8ToWide(row.title_utf8);
            const std::wstring body = Utf8ToWide(row.desc_utf8);
            if (!body.empty()) {
                if (!combined.empty()) combined += L"\n\n";
                combined += body;
            }
            const float textW = Layout::kListWidth - 48.0f;
            if (m_theme.FormatDescBody()) {
                // 布局指针由模型持有，绘制与度量共用同一份排版。
                // The model owns the layout pointer so drawing and measuring share one layout.
                gfx::TextLayoutView* layout = m_theme.AcquireTextLayout(combined, m_theme.FormatDescBody(), textW, 10000000.0f);
                if (layout) {
                    const auto& tm = layout->GetMetrics();
                    // 真实排版计算高度 + 上下各 16px 内边距（最小 53px）
                    // True formatted layout height + 16px top/bottom padding (min 53px)
                    row.row_height = std::max(53.0f, std::ceil(tm.height) + 32.0f);
                    row.height_computed = true;
                    // [GameHTML] settingsview.html:261 #SettingContainer：长正文保留完整高度供滚动，不截断到固定视口。
                    // [GameHTML] settingsview.html:261 #SettingContainer: retain full body height for scrolling instead of truncating to a fixed viewport.
                    row.long_text = std::move(combined);
                    row.long_layout = layout;
                    row.long_format_revision = m_theme.TextFormatRevision();
                    layout->Release();
                }
            }
        }
        if ((row.item.presentation || row.HasLeadingIconSlot()) && !row.height_computed) {
            // [GameCSS] settingsview.css:60,64：保持53px最小高度与25px留白，说明采用实际字体度量自适应换行。
            // [GameCSS] settingsview.css:60,64: keep the 53px minimum and 25px inset, measuring wrapped descriptions with the actual font.
            const bool whole = row.kind == RowKind::Button && (row.item.presentation & CRIMSON_PRESENTATION_ACTION_ROW);
            // [GameCSS] settingsview.css:64 与 templatecommon.css:364：真实图标与显式空位共用文字缩进，并与绘制宽度一致。
            const float width = Layout::kListWidth - (whole ? 15.0f : Layout::kControlColW + 16.0f) -
                row.TitleTextInset();
            const auto measure = [&](const std::string& text, gfx::TextFormat* format) {
                const auto wide = Utf8ToWide(text);
                float result = 0;
                if (auto* layout = m_theme.AcquireTextLayout(wide, format, width, 20000)) {
                    result = std::ceil(layout->GetMetrics().height);
                    layout->Release();
                }
                return result;
            };
            row.presentation_title_height = measure(row.title_utf8, m_theme.FormatTable());
            row.row_height = std::max(Layout::kRowHeight, row.presentation_title_height +
                ((row.item.presentation & CRIMSON_PRESENTATION_DESCRIPTION_BELOW) ? measure(row.desc_utf8, m_theme.FormatDescBody()) : 0.0f) + 20.0f);
            row.height_computed = true;
        }
        contentTop += row.row_height + Layout::kRowGap;
    }

    m_model.totalContentHeight = 0.0f;
    for (const auto& row : m_model.rows) {
        m_model.totalContentHeight += row.row_height + Layout::kRowGap;
    }
    const float listTop = vp.ListTop();
    const float listBottom = vp.ListBottom() - m_model.keyguideExtraHeight;
    const float listHeight = std::max(Layout::kRowHeight, listBottom - listTop);
    m_model.visibleListHeight = listHeight;
    const float maxScroll = std::max(0.0f, m_model.totalContentHeight - listHeight);
    // [GameHTML] settingsview.html:261 #SettingContainer 的跟随滚动；先测量新增正文，再应用模组请求及用户位置。
    // [GameHTML] settingsview.html:261 #SettingContainer follow scrolling: measure new content before applying mod requests and user position.
    const bool tabScrollVisible = m_model.inDetail && !m_model.isClosing && !m_model.search.active &&
        m_model.activeTabIndex < m_model.tabs.size() &&
        (!ModRegistry::Instance().GetActiveCustomPage().UsesCustomCanvas() || m_model.menuAboveCustomPage);
    ModRegistry::Instance().ResolveTabScroll(tabScrollVisible ? m_model.activeModId : std::string{},
        tabScrollVisible ? m_model.tabs[m_model.activeTabIndex].tab_key : std::string{}, listHeight, maxScroll,
        m_model.tabScrollIdentity, m_model.scrollOffset, m_model.targetScrollOffset);
    m_model.targetScrollOffset = std::clamp(m_model.targetScrollOffset, 0.0f, maxScroll);
    m_model.scrollOffset = std::clamp(m_model.scrollOffset, 0.0f, maxScroll);
    if (m_model.isEditingText && !m_model.multilineModal.active && m_model.editingRowIndex < m_model.rows.size()) {
        float top = 0;
        for (std::size_t i = 0; i < m_model.editingRowIndex; ++i) top += m_model.rows[i].row_height + Layout::kRowGap;
        const float bottom = top + m_model.rows[m_model.editingRowIndex].row_height;
        if (top < m_model.scrollOffset) m_model.scrollOffset = top;
        if (bottom > m_model.scrollOffset + listHeight) m_model.scrollOffset = bottom - listHeight;
        m_model.targetScrollOffset = m_model.scrollOffset;
    }

    float y = std::floor(listTop - m_model.scrollOffset);
    for (auto& row : m_model.rows) {
        const float h = row.row_height;
        const gfx::Rect full = gfx::MakeRect(Layout::kListLeft, y, Layout::kListLeft + Layout::kListWidth, y + h);
        y += h + Layout::kRowGap;

        if (full.bottom < listTop || full.top > listBottom) {
            // 视口外的行直接剔除（包围盒置空，渲染时跳过）
            // Rows outside the viewport are culled (bounds zeroed, skipped when rendering)
            row.bounds = {0, 0, 0, 0};
            row.controlBounds = {0, 0, 0, 0};
            row.leftArrowBounds = {0, 0, 0, 0};
            row.rightArrowBounds = {0, 0, 0, 0};
            row.sliderTrackBounds = {0, 0, 0, 0};
            row.inlineBtnBounds = {0, 0, 0, 0};
            row.upArrowBounds = {0, 0, 0, 0};
            row.downArrowBounds = {0, 0, 0, 0};
            row.toggleBounds = {0, 0, 0, 0};
            continue;
        }

        row.bounds = full;
        LayoutRowControlBounds(row);
    }

    // 收集屏幕视口内可见设置项快照，供 Mod 通过 CrimsonModMenu_GetVisibleItems 实时查询
    // Collect visible setting items within the viewport for mods querying via CrimsonModMenu_GetVisibleItems
    {
        std::vector<VisibleItemRecord> visibleRecs;
        const std::string curTabKey = (m_model.activeTabIndex < m_model.tabs.size()) ? m_model.tabs[m_model.activeTabIndex].tab_key : "";
        // 悬停行与渲染帧的命中规则一致：鼠标所在的第一个可聚焦行
        // The hovered row follows the render frame's hit rule: the first focusable row under the mouse
        std::size_t hoveredRow = SIZE_MAX;
        if (m_frameMouse.valid) {
            for (std::size_t i = 0; i < m_model.rows.size(); ++i) {
                if (m_model.rows[i].IsFocusable() && PointInRect(m_frameMouse.x, m_frameMouse.y, m_model.rows[i].bounds)) {
                    hoveredRow = i;
                    break;
                }
            }
        }
        for (std::size_t i = 0; i < m_model.rows.size(); ++i) {
            const auto& r = m_model.rows[i];
            if (r.bounds.bottom > r.bounds.top && r.bounds.bottom >= listTop && r.bounds.top <= listBottom) {
                visibleRecs.push_back({
                    curTabKey,
                    r.item.key,
                    r.bounds.top,
                    r.bounds.bottom,
                    (i == m_model.selectedRowIndex),
                    (i == hoveredRow)
                });
            }
        }
        ModRegistry::Instance().UpdateVisibleItemsSnapshot(m_model.activeModId, std::move(visibleRecs));

        // 跟踪自绘行焦点进入与离开生命周期事件
        // Track custom-row focus enter and exit lifecycle events
        std::string newFocusedModId;
        std::string newFocusedTabKey;
        std::string newFocusedItemKey;
        if (m_model.selectedRowIndex < m_model.rows.size()) {
            const auto& sr = m_model.rows[m_model.selectedRowIndex];
            if (sr.kind == RowKind::CustomRow && sr.IsFocusable() && !m_model.isClosing) {
                newFocusedModId = sr.mod_id;
                newFocusedTabKey = curTabKey;
                newFocusedItemKey = sr.item.key;
            }
        }
        if (m_model.focusedCustomRowItemKey != newFocusedItemKey || m_model.focusedCustomRowModId != newFocusedModId ||
            m_model.focusedCustomRowTabKey != newFocusedTabKey) {
            if (!m_model.focusedCustomRowItemKey.empty()) {
                ModRegistry::Instance().NotifyCustomRowExit(m_model.focusedCustomRowModId, m_model.focusedCustomRowTabKey, m_model.focusedCustomRowItemKey);
            }
            m_model.focusedCustomRowModId = newFocusedModId;
            m_model.focusedCustomRowTabKey = newFocusedTabKey;
            m_model.focusedCustomRowItemKey = newFocusedItemKey;
            if (!m_model.focusedCustomRowItemKey.empty()) {
                ModRegistry::Instance().NotifyCustomRowEnter(m_model.focusedCustomRowModId, m_model.focusedCustomRowTabKey, m_model.focusedCustomRowItemKey);
            }
        }
    }

    // 居中弹窗式搜索面板布局（与主列表/页签完全解耦）
    // Centered spotlight search modal layout (completely decoupled from list and tabbar)
    if (m_model.search.active) {
        auto& sb = m_model.search;
        const float mw = 780.0f;
        const float mh = m_model.virtualKeyboard.active ? 340.0f : 520.0f;
        const float cx = std::floor(vp.viewW * 0.5f);
        const float top = std::floor((vp.ContentHeight() - mh) * 0.38f);
        const float left = std::floor(cx - mw * 0.5f);
        sb.panelBounds = gfx::MakeRect(left, top, left + mw, top + mh);
        sb.barBounds = gfx::MakeRect(left + 22.0f, top + 20.0f, left + mw - 22.0f, top + 66.0f);
        // [GameCSS] templatecommon.css:2971 .modal-message-keyguide-section：结果列表为底部 60px 按键区留出空间。
        // [GameCSS] templatecommon.css:2971 .modal-message-keyguide-section: reserve the bottom 60px action strip beneath results.
        sb.listBounds = gfx::MakeRect(left + 22.0f, sb.barBounds.bottom + 22.0f, left + mw - 22.0f, top + mh - 70.0f);

        const float rowH = 48.0f;
        const float rowStride = rowH + 4.0f;
        const float visH = std::max(40.0f, sb.listBounds.bottom - sb.listBounds.top);
        const float maxS = std::max(0.0f, static_cast<float>(sb.results.size()) * rowStride - visH);
        const float selTop = static_cast<float>(sb.selectedResult) * rowStride;
        if (selTop < sb.scrollOffset) sb.scrollOffset = selTop;
        else if (selTop + rowH > sb.scrollOffset + visH) sb.scrollOffset = selTop + rowH - visH;
        sb.scrollOffset = std::clamp(sb.scrollOffset, 0.0f, maxS);

        float ry = std::floor(sb.listBounds.top - sb.scrollOffset);
        for (auto& r : sb.results) {
            r.bounds = gfx::MakeRect(sb.listBounds.left, ry, sb.listBounds.right, ry + rowH);
            ry += rowStride;
        }
    } else {
        m_model.search.panelBounds = {0, 0, 0, 0};
        m_model.search.barBounds = {0, 0, 0, 0};
        m_model.search.listBounds = {0, 0, 0, 0};
    }

    // 多行文本编辑模态框几何布局（对齐游戏 ModalMessageView 宽幅横带布局）
    // Multiline text editor modal geometry layout (aligned with game ModalMessageView wide ribbon layout)
    if (m_model.multilineModal.active) {
        const float mw = 1100.0f;
        const float mh = m_model.virtualKeyboard.active ? 350.0f : 480.0f;
        const float cx = std::floor(vp.viewW * 0.5f);
        const float top = std::floor((vp.ContentHeight() - mh) * 0.48f);
        const float left = std::floor(cx - mw * 0.5f);
        m_model.multilineModal.panelBounds = gfx::MakeRect(left, top, left + mw, top + mh);
        m_model.multilineModal.editorBounds = gfx::MakeRect(cx - 410.0f, top + 66.0f, cx + 410.0f, top + mh - 74.0f);

    }

    // [GameHTML] modalmessage.thtml:28-60；[GameCSS] templatecommon.css:2849,2857,2865,2974,3167：两类弹窗共用内容尺寸与按键组件。
    // [GameHTML] modalmessage.thtml:28-60; [GameCSS] templatecommon.css:2849,2857,2865,2974,3167: both modal types share content sizing and keyguides.
    auto text=[](const char* key,const char* fallback) { return I18nManager::Instance().GetText(key,fallback); };
    if (m_model.confirmModal.active) {
        auto& modal=m_model.confirmModal;
        Widgets::LayoutMessageModal(m_theme,vp,dev,modal,modal.panelBounds,modal.message_utf8,
            {modal.yes_text_utf8.empty() ? text("cmm_key_confirm","Confirm") : modal.yes_text_utf8,
             modal.no_text_utf8.empty() ? text("cmm_key_cancel","Cancel") : modal.no_text_utf8},false);
    }
    if (m_model.savePrompt.active) {
        auto& modal=m_model.savePrompt;
        Widgets::LayoutMessageModal(m_theme,vp,dev,modal,modal.panelBounds,modal.saveFailed
                ? text("cmm_status_save_failed","Could not save settings. Please try again.")
                : text("cmm_prompt_unsaved_body","You have unsaved changes. Do you want to save them before leaving?"),
            {text("cmm_key_save","Save"),text("cmm_prompt_discard","Discard"),text("cmm_prompt_cancel","Cancel")},true);
    }

    // 文件浏览器采用顶部路径与两栏布局，盘符作为独立弹窗。
    // The file browser uses a top path and two columns, with drives in a separate modal.
    if (m_model.fileBrowser.active) {
        auto& fb = m_model.fileBrowser;
        fb.panelBounds = gfx::MakeRect(0.0f, 0.0f, vp.viewW, vp.ContentHeight());

        // [GameCSS] settingsview.css:14,64、templatecommon.css:364：沿用导航高度与列表图标中心，按用户要求移除重复盘符按钮。
        // [GameCSS] settingsview.css:14,64, templatecommon.css:364: retain navigation height and list icon alignment, removing the duplicate drive button as requested.
        const float headerTop = Layout::kTabbarTop;
        const float headerH = Layout::kTabbarHeight;
        // [GameCSS] settingsview.css:68 .setting-button-item-name 的 25px 左留白与 templatecommon.css:364 的 27px 图标；用户要求返回在前并对齐列表图标中心。
        // [GameCSS] settingsview.css:68 .setting-button-item-name supplies 25px left spacing and templatecommon.css:364 uses 27px icons; requested back-first layout aligns with list icon centers.
        const float iconCenterX = Layout::kListLeft + 25.0f + 27.0f * 0.5f;
        fb.upBtnBounds = {iconCenterX - headerH * 0.5f, headerTop, iconCenterX + headerH * 0.5f, headerTop + headerH};
        // [GameCSS] cdcommon.css:88-92 .builtin_editbox；用户要求可编辑路径，沿用文件名框的 14px 横向和 2px 纵向内边距。
        // [GameCSS] cdcommon.css:88-92 .builtin_editbox; requested editable path retains the filename field's 14px horizontal and 2px vertical insets.
        fb.pathBounds = {fb.upBtnBounds.right + 16.0f, headerTop, Layout::kListLeft + Layout::kListWidth, headerTop + headerH};
        fb.pathTextBounds = {fb.pathBounds.left + 14.0f, headerTop + 2.0f, fb.pathBounds.right - 14.0f, fb.pathBounds.bottom - 2.0f};
        const std::filesystem::path directory(fb.UsesSearch() ? std::wstring{} : Utf8ToWide(fb.currentDir));
        fb.canGoParent = directory.has_parent_path() && directory.parent_path() != directory;
        if (fb.UsesSearch()) fb.canGoParent = false;
        // [GameCSS] templatecommon.css:2849,2865,2972：居中弹窗、60px 标题及操作区；按用户要求复用搜索的 780px 宽度和 520px 最大高度。
        // [GameCSS] templatecommon.css:2849,2865,2972: centered modal with 60px title and action areas; share search's 780px width and 520px maximum height as requested.
        const float driveStride = Layout::kRowHeight + Layout::kRowGap;
        const float maxDriveHeight = std::min(520.0f, vp.ContentHeight());
        const std::size_t visibleDrives = std::min(fb.drives.size(), static_cast<std::size_t>(std::max(1.0f, std::floor((maxDriveHeight - 120.0f) / driveStride))));
        if (fb.highlightedDrive < fb.driveFirstVisible) fb.driveFirstVisible = fb.highlightedDrive;
        if (fb.highlightedDrive >= fb.driveFirstVisible + visibleDrives && visibleDrives > 0) fb.driveFirstVisible = fb.highlightedDrive - visibleDrives + 1;
        const float driveHeight = visibleDrives * driveStride + 120.0f;
        const float driveLeft = std::floor((vp.viewW - 780.0f) * 0.5f);
        const float driveTop = std::floor((vp.ContentHeight() - driveHeight) * 0.5f);
        fb.driveMenuBounds = {driveLeft, driveTop, driveLeft + 780.0f, driveTop + driveHeight};
        fb.driveListBounds = {driveLeft + 22.0f, driveTop + 60.0f, driveLeft + 758.0f, driveTop + driveHeight - 60.0f};
        // [GameCSS] settingsview.css:64 height:53px、margin:2px：独立盘符行与文件行共用高度，滚动时保留可见焦点。
        // [GameCSS] settingsview.css:64 height:53px, margin:2px: drive and file rows share their height and keep focus visible while scrolling.
        fb.driveOptionBounds.assign(fb.drives.size(), gfx::Rect{});
        for (std::size_t i = fb.driveFirstVisible; i < fb.drives.size() && i < fb.driveFirstVisible + visibleDrives; ++i) {
            const float y = fb.driveListBounds.top + (i - fb.driveFirstVisible) * driveStride;
            fb.driveOptionBounds[i] = {fb.driveListBounds.left, y, fb.driveListBounds.right, y + Layout::kRowHeight};
        }

        // 左栏主体：与主设置列表完全一致的 y = listTop..listBottom 区域 + 平滑滚动 + 原生可拖拽滚动条
        // Left list body: identical y = listTop..listBottom bounds as settings list + smooth scroll + draggable native scrollbar
        fb.listBounds = gfx::MakeRect(Layout::kListLeft, listTop, Layout::kListLeft + Layout::kListWidth, listBottom);
        const float itemH = Layout::kRowHeight;
        const float itemStride = itemH + Layout::kRowGap;
        const float totalH = static_cast<float>(fb.EntryCount()) * itemStride;
        const float maxFbScroll = std::max(0.0f, totalH - listHeight);
        fb.targetScrollOffset = std::clamp(fb.targetScrollOffset, 0.0f, maxFbScroll);
        fb.scrollOffset = std::clamp(fb.scrollOffset, 0.0f, maxFbScroll);
        // 下拉列表无需创建文件行，绘制和命中时再计算可见行的位置。
        // Dropdowns never allocate file entries. Drawing and hit testing compute only the visible bounds.
        for (std::size_t i = 0; i < fb.entries.size(); ++i) fb.entries[i].bounds = fb.EntryBounds(i);

        if (totalH > listHeight) {
            const float thumbH = std::max(44.0f, std::floor(listHeight * (listHeight / totalH)));
            const float thumbY = std::floor(listTop + (maxFbScroll > 0.0f ? (fb.scrollOffset / maxFbScroll) * (listHeight - thumbH) : 0.0f));
            // [GameHTML] settingsview.html:261；[GameCSS] widgets/builtincontroller.css:6、cdcommon.css:75：文件列表复用设置页的自动滚动条。
            // [GameHTML] settingsview.html:261; [GameCSS] widgets/builtincontroller.css:6,cdcommon.css:75: the file list reuses settings' automatic scrollbar.
            const auto track = Layout::SettingsScrollTrack(fb.listBounds);
            fb.scrollbarTrackBounds = Layout::SettingsScrollHitBounds(track);
            fb.scrollbarThumbBounds = Layout::SettingsScrollThumb(track, thumbY, thumbH);
        } else {
            fb.scrollbarTrackBounds = {0, 0, 0, 0};
            fb.scrollbarThumbBounds = {0, 0, 0, 0};
        }

        // [GameCSS] settingsview.css:35 width:455px；keyguide.css:398,402 的 bottom 锚定作为 top:auto 布局参考。
        // [GameCSS] settingsview.css:35 width:455px; keyguide.css:398,402 bottom anchoring references the requested top:auto layout.
        const float dLeft = vp.DescLeft();
        const float dW = Layout::kDescWidth;
        const float dRight = dLeft + dW;
        const bool showFileName = !fb.UsesSearch() && fb.mode != CRIMSON_FILE_SELECT_FOLDER;
        const float btnW = std::floor((dW - 16.0f) * 0.5f);
        const float btnY = listBottom - Layout::kKeyguideBarH;
        fb.confirmBtnBounds = {dLeft, btnY, dLeft + btnW, listBottom};
        fb.cancelBtnBounds = {dLeft + btnW + 16.0f, btnY, dRight, listBottom};
        // [GameHTML] modalmessage.thtml:1745 的独立输入框；[GameCSS] cdcommon.css:86-92 的输入材质；按用户要求随键盘占位向上移动。
        // [GameHTML] modalmessage.thtml:1745 separate input; [GameCSS] cdcommon.css:86-92 input material; move above the keyboard inset as requested.
        fb.fileNameBounds = showFileName ? gfx::MakeRect(dLeft, btnY - 76.0f, dRight, btnY - 30.0f) : gfx::Rect{};
        // [GameHTML] modalmessage.thtml:1745 #ModalMessageInputText：按用户要求移除键盘入口，左右复用统一输入框的 14px 留白。
        // [GameHTML] modalmessage.thtml:1745 #ModalMessageInputText: remove the keyboard affordance as requested and reuse the unified input's 14px inset on both sides.
        fb.fileNameTextBounds = showFileName ? gfx::MakeRect(dLeft + 14.0f, fb.fileNameBounds.top + 2.0f, dRight - 14.0f, fb.fileNameBounds.bottom - 2.0f) : gfx::Rect{};

    }

    // [GameHTML] settingsview.html:35,261 自动滚动；[GameCSS] widgets/builtincontroller.css:6、cdcommon.css:75 的滑块相对轨道右缘定位。
    // [GameHTML] settingsview.html:35,261 uses automatic scrolling; [GameCSS] widgets/builtincontroller.css:6,cdcommon.css:75 anchors the thumb to the track's right edge.
    if (m_model.totalContentHeight > listHeight) {
        // 滑块高度按可见比例计算，最小 44px
        // Thumb height scales with the visible ratio, minimum 44px
        const float thumbH = std::max(44.0f, std::floor(listHeight * (listHeight / m_model.totalContentHeight)));
        const float thumbY = std::floor(listTop + (maxScroll > 0.0f ? (m_model.scrollOffset / maxScroll) * (listHeight - thumbH) : 0.0f));
        const auto track = Layout::SettingsScrollTrack(
            gfx::MakeRect(Layout::kListLeft, listTop, Layout::kListLeft + Layout::kListWidth, listBottom));
        m_model.scrollbarTrackBounds = Layout::SettingsScrollHitBounds(track);
        m_model.scrollbarThumbBounds = Layout::SettingsScrollThumb(track, thumbY, thumbH);
    } else {
        m_model.scrollbarTrackBounds = {0, 0, 0, 0};
        m_model.scrollbarThumbBounds = {0, 0, 0, 0};
    }

    // 手柄虚拟键盘与虚拟手柄测试面板布局
    // Gamepad virtual keyboard and virtual gamepad test panel layouts
    BuildVirtualKeyboardLayout(vp);
    BuildVirtualGamepadLayout(vp);

    // 底部按键提示栏（锚定到视口底部 vp.KeyguideY()；支持录制热键、编辑文本与常规浏览全场景标准化按键按钮）
    // Bottom keyguide bar (anchored to vp.KeyguideY() at the viewport bottom; supports standardized buttons for capture, text edit and browsing)
    m_model.keyguides.clear();
    const bool pad = (dev == InputDevice::Gamepad);
    // 生成按键图标（手柄设备取手柄图集位，否则取键盘图集位）
    // Build a key icon rect (gamepad atlas bit for pads, keyboard atlas entry for VK codes)
    auto makeKey = [&](unsigned vk, unsigned padBit) {
        if (pad) {
            const KeyIconRect r = PadIconRectForBit(padBit);
            return std::make_pair(AtlasId::Keyguide00, gfx::MakeRect(r.x, r.y, r.x + r.w, r.y + r.h));
        }
        const KeyIconRect r = KeyIconRectForVK(vk);
        return std::make_pair(AtlasId::Keyguide01, gfx::MakeRect(r.x, r.y, r.x + r.w, r.y + r.h));
    };

    const std::wstring lblSelect  = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_select", "Select"));
    const std::wstring lblToggle  = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_toggle", "Toggle"));
    const std::wstring lblReorder = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_reorder", "Reorder"));
    const std::wstring lblRestore = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_restore", "Restore"));
    const std::wstring lblSave    = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_save", "Save"));
    const std::wstring lblBack    = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_back", "Back"));
    const std::wstring lblClose   = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_close", "Close"));
    const std::wstring lblClear   = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_clear", "Clear"));
    const std::wstring lblCancel  = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_cancel", "Cancel"));
    const std::wstring lblConfirm = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_confirm", "Confirm"));
    const std::wstring lblNewline = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_newline", "Newline"));

    // [GameHTML] settingsview.html:196 #KeyMapKeyGuide、keyguide.thtml:49-63 #KeyGuideButtonIcon 与 #KeyGuideButtonText：按主页网址动态加入独立原生提示，H 与 L3 为模组扩展映射。
    // [GameHTML] settingsview.html:196 #KeyMapKeyGuide, keyguide.thtml:49-63 #KeyGuideButtonIcon and #KeyGuideButtonText: add a native guide when a homepage URL exists; H and L3 are mod-specific mappings.
    auto addHomepageGuide = [&] {
        if (CurrentModHomepageUrl(langCode).empty()) return;
        const auto icon = makeKey('H', 6);
        const auto label = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_open_homepage", "Mod Page"));
        m_model.keyguides.push_back({icon.first, icon.second, label, OverlayAction::OpenModHomepage, {}});
    };

    if (m_model.savePrompt.active || m_model.confirmModal.active) {
        // 保存询问弹窗激活时，快捷键直接呈现在弹窗各按钮内，底部不再重复显示主页面提示
        // While the save-prompt modal is active, hotkeys are shown directly on modal buttons; suppress main-page keyguides
    } else if (m_model.capturingRowIndex != SIZE_MAX) {
        // [GameHTML] inputcustomizingview.html:270,285 热键录制态：显示标准化的 清除 与 取消 按钮
        // [GameHTML] inputcustomizingview.html:270,285 Keybind capture state: show standardized Clear and Cancel buttons
        // 手柄绑定录制时手柄按键都会被记录为绑定值，此时显示键盘 Delete 与 Esc，避免误导。
        // During gamepad-bind capture every controller button is recorded as a binding, so display keyboard Delete and Esc to avoid misleading prompts.
        const bool capturingPadBind = m_embeddedCapturing
            ? (m_embeddedCaptureRow.kind == RowKind::GamepadBind)
            : (m_model.capturingRowIndex < m_model.rows.size() &&
               m_model.rows[m_model.capturingRowIndex].kind == RowKind::GamepadBind);
        auto makeCaptureKey = [&](unsigned vk, unsigned padBit) {
            if (capturingPadBind) {
                const KeyIconRect r = KeyIconRectForVK(vk);
                return std::make_pair(AtlasId::Keyguide01, gfx::MakeRect(r.x, r.y, r.x + r.w, r.y + r.h));
            }
            return makeKey(vk, padBit);
        };
        const auto kClr = makeCaptureKey(VK_DELETE, 15);
        const auto kBck = makeCaptureKey(VK_ESCAPE, 13);
        m_model.keyguides.push_back({ kClr.first, kClr.second, lblClear, OverlayAction::ResetDefault, {} });
        m_model.keyguides.push_back({ kBck.first, kBck.second, lblCancel, OverlayAction::BackOrClose, {} });
    } else if (m_model.search.active) {
        // [GameHTML] keyguide.thtml:49-63；[GameCSS] templatecommon.css:2971-2977：搜索自己的清空与退出提示可点击，键盘清空用 Delete，手柄用 Y。
        // [GameHTML] keyguide.thtml:49-63; [GameCSS] templatecommon.css:2971-2977: clickable search clear/exit guides use Delete on keyboard and Y on gamepad.
        const auto clear=makeKey(VK_DELETE,15),close=makeKey(VK_ESCAPE,13);
        auto& bar=m_model.search.actions;
        bar.keyguides={{clear.first,clear.second,lblClear,OverlayAction::ResetDefault,{}},
            {close.first,close.second,lblClose,OverlayAction::BackOrClose,{}}};
        Widgets::LayoutModalKeyguides(m_theme,bar,m_model.search.panelBounds);
    } else if (m_model.fileBrowser.active) {
        // [GameHTML] settingsview.html:196 #KeyMapKeyGuide、keyguide.thtml:49-63：保留导航提示，仅省略与右侧重复的确认和取消。
        // [GameHTML] settingsview.html:196 #KeyMapKeyGuide, keyguide.thtml:49-63: retain navigation guides and omit only confirmation and cancellation duplicated on the right.
        auto& fb = m_model.fileBrowser;
        fb.driveActions.keyguides.clear();
        if (fb.driveMenuOpen) {
            const auto select = makeKey(VK_RETURN, 12), cancel = makeKey(VK_ESCAPE, 13);
            fb.driveActions.keyguides = {{select.first, select.second, lblSelect, OverlayAction::Activate, {}},
                {cancel.first, cancel.second, lblCancel, OverlayAction::BackOrClose, {}}};
            Widgets::LayoutModalKeyguides(m_theme, fb.driveActions, fb.driveMenuBounds);
        } else {
            if (!m_model.isEditingText) {
                const auto search = makeKey('V', 7);
                const auto searchLabel = Utf8ToWide(I18nManager::Instance().GetText(fb.IsDropdown() ? "cmm_key_search" :
                    fb.fontPicker ? "cmm_font_search" : "cmm_file_drives"));
                m_model.keyguides.push_back({search.first, search.second, searchLabel, OverlayAction::Search, {}});
                if (!fb.UsesSearch()) {
                    const auto parent = makeKey('A', 2), path = makeKey('T', 6), select = makeKey('F', 14);
                    m_model.keyguides.push_back({parent.first, parent.second,
                        Utf8ToWide(I18nManager::Instance().GetText("cmm_key_parent", "Parent Folder")), OverlayAction::NavLeft, {}});
                    m_model.keyguides.push_back({path.first, path.second,
                        Utf8ToWide(I18nManager::Instance().GetText("cmm_file_path", "Path")), OverlayAction::EditPath, {}});
                    m_model.keyguides.push_back({select.first, select.second, lblSelect, OverlayAction::Activate, {}});
                    if (fb.mode != CRIMSON_FILE_SELECT_FOLDER) {
                        const auto name = makeKey('R', 15);
                        m_model.keyguides.push_back({name.first, name.second,
                            Utf8ToWide(I18nManager::Instance().GetText("cmm_file_name", "File Name")), OverlayAction::ResetDefault, {}});
                    }
                }
            } else if (m_model.virtualKeyboard.active) {
                const auto input = makeKey(VK_RETURN, 12), backspace = makeKey(VK_BACK, 14);
                m_model.keyguides.push_back({input.first, input.second,
                    Utf8ToWide(I18nManager::Instance().GetText("cmm_vk_input", "Input")), OverlayAction::None, {}});
                m_model.keyguides.push_back({backspace.first, backspace.second,
                    Utf8ToWide(I18nManager::Instance().GetText("cmm_vk_backspace", "Backspace")), OverlayAction::None, {}});
                if (!fb.UsesSearch()) {
                    const auto shift = makeKey(VK_SHIFT, 15);
                    m_model.keyguides.push_back({shift.first, shift.second,
                        Utf8ToWide(I18nManager::Instance().GetText("cmm_vk_shift", "Shift")), OverlayAction::None, {}});
                }
            }
            // [GameHTML] keyguide.thtml:49-63 #KeyGuideButtonIcon：选择器搜索与 V 搜索共用 Del、手柄 Y 及可点击清空提示。
            // [GameHTML] keyguide.thtml:49-63 #KeyGuideButtonIcon: picker search shares Del, gamepad Y and a clickable clear guide with V search.
            if (fb.UsesSearch()) {
                const auto clear = makeKey(VK_DELETE, 15);
                m_model.keyguides.push_back({clear.first, clear.second, lblClear, OverlayAction::ClearSearch, {}});
            }
        }
    } else if (m_model.isEditingText) {
        // 文本编辑态：虚拟键盘激活时显示完整手柄操作提示，否则显示标准保存/换行/取消
        // Text editing state: show full gamepad virtual-keyboard prompts when active, else standard save/newline/cancel
        const auto kBck = makeKey(VK_ESCAPE, 13);
        if (m_model.virtualKeyboard.active) {
            const std::wstring lblInput = Utf8ToWide(I18nManager::Instance().GetText("cmm_vk_input", "Input"));
            const std::wstring lblBksp  = Utf8ToWide(I18nManager::Instance().GetText("cmm_vk_backspace", "Backspace"));
            const std::wstring lblShift = Utf8ToWide(I18nManager::Instance().GetText("cmm_vk_shift", "Shift"));
            const auto kInp = makeKey(VK_RETURN, 12);
            const auto kBsp = makeKey(VK_BACK, 14);
            const auto kShf = makeKey(VK_SHIFT, 15);
            // [GameHTML] keyguide.thtml:49-63 #KeyGuideButtonIcon：复用原生图标，按用户要求多行保存提示改为 Tab。
            // [GameHTML] keyguide.thtml:49-63 #KeyGuideButtonIcon: reuse native icons and show Tab for multiline saving as requested.
            const auto kCfm = makeKey(m_model.editingMultiline ? VK_TAB : VK_RETURN, 4);
            m_model.keyguides.push_back({ kInp.first, kInp.second, lblInput, OverlayAction::None, {} });
            m_model.keyguides.push_back({ kBsp.first, kBsp.second, lblBksp, OverlayAction::None, {} });
            m_model.keyguides.push_back({ kShf.first, kShf.second,
                (!m_model.editingNumeric && !m_model.editingIsHexColor) ? lblShift : lblClear, OverlayAction::None, {} });
            m_model.keyguides.push_back({ kCfm.first, kCfm.second, m_model.fileBrowser.editingFileName ? lblSave : lblConfirm, OverlayAction::SaveSettings, {} });
            m_model.keyguides.push_back({ kBck.first, kBck.second, lblCancel, OverlayAction::BackOrClose, {} });
        } else if (m_model.editingMultiline) {
            // [GameHTML] keyguide.thtml:49-63 #KeyGuideButtonIcon：Enter 换行与 Tab 保存分别提示，手柄保存仍为 Start。
            // [GameHTML] keyguide.thtml:49-63 #KeyGuideButtonIcon: distinguish Enter newline from Tab save; gamepad save remains Start.
            const auto kSav = makeKey(VK_TAB, 4);
            const auto kNewLine = makeKey(VK_RETURN, 14);
            m_model.keyguides.push_back({ kNewLine.first, kNewLine.second, lblNewline, OverlayAction::Activate, {} });
            m_model.keyguides.push_back({ kSav.first, kSav.second, lblSave, OverlayAction::SaveSettings, {} });
            m_model.keyguides.push_back({ kBck.first, kBck.second, lblCancel, OverlayAction::BackOrClose, {} });
        } else {
            const auto kSel = makeKey(VK_RETURN, 14);
            m_model.keyguides.push_back({ kSel.first, kSel.second, m_model.fileBrowser.editingFileName ? lblSave : lblConfirm, OverlayAction::Activate, {} });
            m_model.keyguides.push_back({ kBck.first, kBck.second, lblCancel, OverlayAction::BackOrClose, {} });
        }
    } else if (const auto page = ModRegistry::Instance().GetActiveCustomPage();
               page.UsesCustomCanvas() && !m_model.menuAboveCustomPage) {
        // [GameHTML] subsettingsview.html:128-140 预览页面在捕获后绘制自己的提示栏。
        // [GameHTML] subsettingsview.html:128-140 preview pages supply their own footer after capture.
        if (page.flags & CRIMSON_PAGE_PREVIEW) return;
        // [GameHTML] subsettingsview.html:128-140 #OptionPresetKeyguideCloseSet：模组提示保留发布顺序，原生返回提示收尾。
        // [GameHTML] subsettingsview.html:128-140 #OptionPresetKeyguideCloseSet: keep mod hints in published order and end with the native Back guide.
        for (const auto& hint : ModRegistry::Instance().GetModKeyHints(page.mod_id)) {
            const auto code = pad ? hint.gamepad_button : hint.keyboard_vk;
            if (!code || ShortcutDefaultAction(code, pad) == OverlayAction::BackOrClose) continue;
            KeyguideButton guide{};
            guide.label = Utf8ToWide(hint.label);
            if (Widgets::SetKeyguideIcons(guide, pad, code)) m_model.keyguides.push_back(std::move(guide));
        }
        const auto kBck = makeKey(VK_ESCAPE, 13);
        m_model.keyguides.push_back({ kBck.first, kBck.second, lblBack, OverlayAction::BackOrClose, {} });
    } else if (!m_model.inDetail) {
        // 一级模组列表：选择 = F / X，搜索 = V / RS，关闭 = Esc / B
        // Level 1 mod list: Select = F / X, Search = V / RS, Close = Esc / B
        const auto kSel = makeKey('F', 14);
        const auto kSch = makeKey('V', 7);
        const auto kCls = makeKey(VK_ESCAPE, 13);
        const std::wstring lblSearch = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_search", "Search"));
        m_model.keyguides.push_back({ kSel.first, kSel.second, lblSelect, OverlayAction::Activate, {} });
        m_model.keyguides.push_back({ kSch.first, kSch.second, lblSearch, OverlayAction::Search, {} });
        addHomepageGuide();
        // 焦点模组可启停时以 R / Y 切换，标签显示切换后的动作。
        // When the focused mod can be toggled, R / Y switches it and the label names the resulting action.
        if (m_model.selectedRowIndex < m_model.rows.size() && m_model.rows[m_model.selectedRowIndex].kind == RowKind::ModHeader &&
            ModRegistry::CanDisableMod(m_model.rows[m_model.selectedRowIndex].mod_id)) {
            const auto kTgl = makeKey('R', 15);
            const bool stored = HostConfigStore::Instance().IsModEnabled(m_model.rows[m_model.selectedRowIndex].mod_id);
            const std::wstring lblMod = Utf8ToWide(stored ? I18nManager::Instance().GetText("cmm_key_mod_disable", "Disable")
                                                          : I18nManager::Instance().GetText("cmm_key_mod_enable", "Enable"));
            m_model.keyguides.push_back({ kTgl.first, kTgl.second, lblMod, OverlayAction::ResetDefault, {} });
        }
        m_model.keyguides.push_back({ kCls.first, kCls.second, lblClose, OverlayAction::BackOrClose, {} });
    } else {
        // [GameHTML] settingsview.html:205-229 #OptionPresetKeyguideApplySet：控件操作使用 X，保存使用空格与 A，恢复使用 R 与 Y。
        // [GameHTML] settingsview.html:205-229 #OptionPresetKeyguideApplySet: controls use X, saving uses Space and A, restoring uses R and Y.
        const auto kRes = makeKey('R', 15);
        const auto kSel = makeKey('F', 14);
        const auto kSch = makeKey('V', 7);
        const auto kSav = makeKey(VK_SPACE, 12);
        const auto kBck = makeKey(VK_ESCAPE, 13);
        const SpriteInfo lrSp = GetSpriteInfo(pad ? SpriteId::Pad_Dpad_LeftRight : SpriteId::Key_A_D);

        const std::wstring lblSearch = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_search", "Search"));
        const std::wstring lblAdjust = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_adjust", "Adjust"));
        const std::wstring lblEdit   = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_edit", "Edit"));
        const std::wstring lblBrowse = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_browse", "Browse"));
        const std::wstring lblExpand = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_expand", "Expand"));
        const std::wstring lblRecord = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_record", "Record"));
        const std::wstring lblSwitch = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_switch_thumb", "Min & Max"));

        if (m_model.selectedRowIndex < m_model.rows.size()) {
            const auto& row = m_model.rows[m_model.selectedRowIndex];
            switch (row.kind) {
                case RowKind::ReorderItem:
                    m_model.keyguides.push_back({ lrSp.atlas, AsGfxRect(lrSp.rect), lblReorder, OverlayAction::None, {} });
                    m_model.keyguides.push_back({ kSel.first, kSel.second, lblToggle, OverlayAction::Activate, {} });
                    break;
                case RowKind::Toggle:
                case RowKind::Dropdown:
                    m_model.keyguides.push_back({ lrSp.atlas, AsGfxRect(lrSp.rect), lblAdjust, OverlayAction::None, {} });
                    if (row.item.HasOptionPicker())
                        m_model.keyguides.push_back({ kSel.first, kSel.second, lblSelect, OverlayAction::Activate, {} });
                    break;
                case RowKind::Slider:
                case RowKind::ColorChannel:
                    m_model.keyguides.push_back({ lrSp.atlas, AsGfxRect(lrSp.rect), lblAdjust, OverlayAction::None, {} });
                    break;
                case RowKind::Number:
                    m_model.keyguides.push_back({ lrSp.atlas, AsGfxRect(lrSp.rect), lblAdjust, OverlayAction::None, {} });
                    m_model.keyguides.push_back({ kSel.first, kSel.second, lblEdit, OverlayAction::Activate, {} });
                    break;
                case RowKind::RangeSlider:
                    m_model.keyguides.push_back({ lrSp.atlas, AsGfxRect(lrSp.rect), lblAdjust, OverlayAction::None, {} });
                    m_model.keyguides.push_back({ kSel.first, kSel.second, lblSwitch, OverlayAction::Activate, {} });
                    break;
                case RowKind::Date:
                case RowKind::Time:
                    m_model.keyguides.push_back({ lrSp.atlas, AsGfxRect(lrSp.rect), lblAdjust, OverlayAction::None, {} });
                    m_model.keyguides.push_back({ kSel.first, kSel.second, lblSelect, OverlayAction::Activate, {} });
                    break;
                case RowKind::Section:
                case RowKind::ColorHeader:
                case RowKind::MultiSelectHeader:
                    m_model.keyguides.push_back({ kSel.first, kSel.second, lblExpand, OverlayAction::Activate, {} });
                    break;
                case RowKind::MultiSelectOption:
                    m_model.keyguides.push_back({ kSel.first, kSel.second, lblToggle, OverlayAction::Activate, {} });
                    break;
                case RowKind::Text:
                case RowKind::ColorHex:
                    m_model.keyguides.push_back({ kSel.first, kSel.second, lblEdit, OverlayAction::Activate, {} });
                    break;
                case RowKind::Keybind:
                case RowKind::GamepadBind:
                    m_model.keyguides.push_back({ kSel.first, kSel.second, lblRecord, OverlayAction::Activate, {} });
                    break;
                case RowKind::FilePath:
                    m_model.keyguides.push_back({ kSel.first, kSel.second, lblBrowse, OverlayAction::Activate, {} });
                    break;
                case RowKind::Button:
                case RowKind::EmptyRow:
                    m_model.keyguides.push_back({ kSel.first, kSel.second, lblSelect, OverlayAction::Activate, {} });
                    break;
                case RowKind::CustomRow:
                    // [GameHTML] settingsview.html:217 确认提示：仅交互自绘行复用原生选择按钮。
                    // [GameHTML] settingsview.html:217 activation guide: only interactive custom rows reuse the native Select button.
                    // 关于页 Logo 按用户要求作为无提示彩蛋，不显示额外选择引导。
                    // The About logo is a hidden interaction by user request and has no extra Select guide.
                    if (row.IsFocusable() && !(row.mod_id == "CrimsonModMenu" && row.tab_index < m_model.tabs.size() &&
                        about_puzzle::Matches(m_model.tabs[row.tab_index].tab_key.c_str(), row.item.key.c_str())))
                        m_model.keyguides.push_back({ kSel.first, kSel.second, lblSelect, OverlayAction::Activate, {} });
                    break;
                default:
                    break;
            }
        }
        if (!m_model.hostControlsPage) {
            m_model.keyguides.push_back({ kSch.first, kSch.second, lblSearch, OverlayAction::Search, {} });
            addHomepageGuide();
            m_model.keyguides.push_back({ kRes.first, kRes.second, lblRestore, OverlayAction::ResetDefault, {} });
            m_model.keyguides.push_back({ kSav.first, kSav.second, lblSave, OverlayAction::SaveSettings, {} });
        }
        // [GameHTML] subsettingsview.html:128-140 #OptionPresetKeyguideCloseSet：普通设置和宿主控件页均以返回提示收尾。
        // [GameHTML] subsettingsview.html:128-140 #OptionPresetKeyguideCloseSet: both settings and host controls end with the Back guide.
        m_model.keyguides.push_back({ kBck.first, kBck.second, lblBack, OverlayAction::BackOrClose, {} });
    }

    // [GameHTML] settingsview.html:196-231 KeyGuide：收藏是独立的原生底栏按键，不改变设置行结构。
    // [GameHTML] settingsview.html:196-231 KeyGuide: favorites use a standalone native footer guide without changing settings rows.
    const bool browsing = !m_model.isEditingText && m_model.capturingRowIndex == SIZE_MAX &&
        !m_model.savePrompt.active && !m_model.confirmModal.active && !m_model.fileBrowser.active &&
        !m_model.search.active && !ModRegistry::Instance().GetActiveCustomPage().active;
    if (browsing) {
        if (m_model.radialSelection) {
            std::erase_if(m_model.keyguides, [&](const auto& guide) {
                return guide.action != OverlayAction::BackOrClose &&
                    !(guide.action == OverlayAction::Activate && (!m_model.inDetail ||
                        (m_model.selectedRowIndex < m_model.rows.size() && m_model.rows[m_model.selectedRowIndex].kind == RowKind::Section)));
            });
        }
        if (CanAddFocusedToRadial()) {
            const auto& row = m_model.rows[m_model.selectedRowIndex];
            RadialEntry entry{row.mod_id, {}, {}};
            if (row.kind != RowKind::ModHeader) {
                entry.tab_key = m_model.tabs[row.tab_index].tab_key;
                entry.item_key = row.item.key;
            }
            const bool inWheel = HostConfigStore::Instance().HasRadialEntry(entry);
            const auto key = makeKey('T', 5);
            const auto label = Utf8ToWide(I18nManager::Instance().GetTextForLanguage(
                langCode,
                inWheel ? "cmm_radial_remove_from_wheel" : "cmm_radial_add_to_wheel",
                inWheel ? "Remove from Wheel" : "Add to Wheel"));
            m_model.keyguides.insert(m_model.keyguides.begin(), {key.first, key.second, label, OverlayAction::RadialAdd, {}});
        }
    }

    const bool actionPage = !m_model.radialSelection && m_model.inDetail && !m_model.isEditingText && m_model.capturingRowIndex == SIZE_MAX &&
        !m_model.savePrompt.active && !m_model.confirmModal.active && !m_model.fileBrowser.active &&
        !m_model.search.active && !ModRegistry::Instance().GetActiveCustomPage().UsesCustomCanvas();
    if (actionPage) {
        const bool editable = std::any_of(m_model.rows.begin(), m_model.rows.end(), [](const auto& row) {
            return !row.item.read_only && row.kind != RowKind::Section && row.kind != RowKind::Button &&
                row.kind != RowKind::EmptyRow && row.kind != RowKind::LongText && row.kind != RowKind::Table && row.kind != RowKind::CustomRow;
        });
        if (!editable || m_model.tabManaged || HasCustomSave(m_model)) std::erase_if(m_model.keyguides, [](const auto& guide) {
            return guide.action == OverlayAction::ResetDefault || guide.action == OverlayAction::SaveSettings;
        });
        for (auto actionIt = m_model.tabActions.rbegin(); actionIt != m_model.tabActions.rend(); ++actionIt) {
            const auto& action = *actionIt;
            if (!action.enabled || (action.keyboard_vk && OverlayInput::Instance().MatchesToggleKey(action.keyboard_vk))) continue;
            const auto code = pad ? action.gamepad_button : action.keyboard_vk;
            if (!code) continue;
            const auto standard = ShortcutDefaultAction(code, pad);
            if (m_model.hostControlsPage && standard == OverlayAction::BackOrClose) continue;
            if (standard != OverlayAction::None) std::erase_if(m_model.keyguides, [&](const auto& guide) { return guide.action == standard; });
            // [GameCSS] cdcommon.css:251 .keyguide-ps5-select 也可用作页签操作的提示。
            // [GameCSS] cdcommon.css:251 .keyguide-ps5-select can also label a tab action.
            const unsigned bit = pad ? std::countr_zero(code) : 0;
            const auto icon = makeKey(action.keyboard_vk, bit);
            KeyguideButton guide{icon.first, icon.second, Utf8ToWide(action.label), OverlayAction::None, {}};
            guide.tab_action = action.key;
            guide.keyboard_vk = action.keyboard_vk; guide.gamepad_button = action.gamepad_button;
            // [GameHTML] settingsview.html:205-229 #OptionPresetKeyguideCloseSet：自定义返回提示也排在其他操作之后。
            // [GameHTML] settingsview.html:205-229 #OptionPresetKeyguideCloseSet: a custom Back guide also follows the other actions.
            const auto insertion = standard == OverlayAction::BackOrClose ? m_model.keyguides.end() : m_model.keyguides.begin();
            m_model.keyguides.insert(insertion, std::move(guide));
        }
        if (!m_model.hostControlsPage && m_model.activeModId.rfind("ini_", 0) == 0) {
            // INI 桥接模组底部按键提示：按 X 切换“以文本方式编辑所有值”，与模组自定义按键一样插在最前面
            // INI-bridge mod footer keyguide: press X to toggle "Edit all values as text", inserted first like custom mod keyguides
            const KeyIconRect r = KeyIconRectForVK('X');
            const std::wstring lblPlainText = Utf8ToWide(
                I18nManager::Instance().GetText("cmm_key_ini_plain_text", "Edit all values as text"));
            m_model.keyguides.insert(m_model.keyguides.begin(),
                { AtlasId::Keyguide01, gfx::MakeRect(r.x, r.y, r.x + r.w, r.y + r.h), lblPlainText, OverlayAction::ToggleIniPlainText, {} });
        }
    }

    // [GameHTML] keyguide.thtml:40-63,530：文件与编辑弹窗复用同一组件，确认半秒，空闲不绘制进度。
    // [GameHTML] keyguide.thtml:40-63,530: file/editor modals reuse the component with a half-second confirmation and no idle progress.
    auto layoutEditorActions=[&](auto& modal,const gfx::Rect& area,const std::wstring& label,unsigned key) {
        // [GameHTML] subsettingsview.html:128-130 #OptionPresetKeyguideApplySet：文件选择使用 A 应用，文本编辑保留 Start 确认。
        // [GameHTML] subsettingsview.html:128-130 #OptionPresetKeyguideApplySet: file selection applies with A; text editing retains Start confirmation.
        const auto icon=makeKey(key,m_model.isEditingText ? 4 : 12), cancel=makeKey(VK_ESCAPE,13);
        auto& state=modal.confirmation;
        state.button={icon.first,icon.second,label,OverlayAction::SaveSettings,{}};
        modal.cancelButton={cancel.first,cancel.second,lblCancel,OverlayAction::BackOrClose,{}};
        Widgets::LayoutKeyguidePair(m_theme,state.button,modal.cancelButton,area);
        modal.confirmBtnBounds=Widgets::KeyguideContentBounds(state.button);
        modal.cancelBtnBounds=Widgets::KeyguideContentBounds(modal.cancelButton);
        state.button.holdMs=kSaveHoldMs;
        state.button.holding=state.hold.running;state.button.holdProgress=state.hold.progress;
    };
    if (m_model.fileBrowser.active) {
        const auto& fb=m_model.fileBrowser;
        layoutEditorActions(m_model.fileBrowser,{vp.DescLeft(),fb.confirmBtnBounds.top,vp.DescLeft()+Layout::kDescWidth,fb.confirmBtnBounds.bottom},
            fb.mode==CRIMSON_FILE_SAVE ? lblSave : lblSelect,fb.editingFileName ? VK_RETURN : VK_SPACE);
    }
    if (m_model.multilineModal.active) {
        // [GameCSS] templatecommon.css:2972,2975：编辑弹窗底部使用居中的 60px 操作栏和 40px 按键。
        // [GameCSS] templatecommon.css:2972,2975: editor modals use a centered 60px action strip with 40px keys.
        const auto& panel=m_model.multilineModal.panelBounds;
        layoutEditorActions(m_model.multilineModal,{panel.left,panel.bottom-60,panel.right,panel.bottom},lblSave,VK_TAB);
    }

    float curRight = vp.KeyguideRight();
    float barY = vp.KeyguideY();
    m_model.keyguideExtraHeight = 0;
    // [GameHTML] keyguide.thtml:49-63；[GameCSS] templatecommon.css:519,556：图标 margin、标签左右 5px、组右 10px 共同占位。
    // [GameHTML] keyguide.thtml:49-63; [GameCSS] templatecommon.css:519,556: layout includes icon margins, 5px label side margins and a 10px group right margin.
    for (auto it = m_model.keyguides.rbegin(); it != m_model.keyguides.rend(); ++it) {
        // [GameHTML] keyguide.thtml:530、modalmessage.thtml:126：普通详情页的保存为 0.5 秒、恢复默认为 1 秒。
        // [GameHTML] keyguide.thtml:530, modalmessage.thtml:126: save takes 0.5 seconds and reset takes 1 second on ordinary detail pages.
        const bool holdPage = m_model.inDetail && !m_model.isEditingText && m_model.capturingRowIndex == SIZE_MAX &&
            !m_model.savePrompt.active && !m_model.confirmModal.active && !m_model.fileBrowser.active &&
            !m_model.search.active && !ModRegistry::Instance().GetActiveCustomPage().active;
        if (holdPage && (it->action == OverlayAction::SaveSettings || it->action == OverlayAction::ResetDefault)) {
            const bool save = it->action == OverlayAction::SaveSettings;
            const auto& hold = save ? m_model.saveHold : m_model.resetHold;
            it->holdMs = save ? kSaveHoldMs : kResetHoldMs;
            it->holdProgress = hold.progress;
            it->holding = hold.running;
        }
        const ProtectedConfirmation* confirmation=m_model.fileBrowser.active && !m_model.fileBrowser.driveMenuOpen && !m_model.fileBrowser.editingPath ? &m_model.fileBrowser.confirmation :
            m_model.multilineModal.active ? &m_model.multilineModal.confirmation : nullptr;
        if (confirmation && (it->action==OverlayAction::SaveSettings || (m_model.fileBrowser.editingFileName && it->action==OverlayAction::Activate))) {
            it->holdMs=kSaveHoldMs;it->holding=confirmation->hold.running;it->holdProgress=confirmation->hold.progress;
        }
        const float itemW = Widgets::MeasureKeyguideButton(m_theme,*it);
        // [GameCSS] keyguide.css:405,407：底栏使用stack-vertical与functional-keyguide-wrap的10px行距。
        // [GameCSS] keyguide.css:405,407: the footer uses stack-vertical and the functional-keyguide-wrap 10px row gap.
        if (curRight - itemW < Layout::kListLeft && curRight < vp.KeyguideRight()) {
            curRight = vp.KeyguideRight();
            barY -= Layout::kKeyguideBarH + 10.0f;
            m_model.keyguideExtraHeight += Layout::kKeyguideBarH + 10.0f;
        }
        it->bounds = gfx::MakeRect(curRight - itemW, barY, curRight, barY + Layout::kKeyguideBarH);
        curRight -= itemW;
    }
}

// 处理一帧的全部输入：优先消费按键录制与文本编辑，再分发动作、滚轮与鼠标点击/拖拽；返回 false 表示请求关闭菜单
// Process one frame of input: consume keybind capture and text editing first, then dispatch actions, wheel and mouse clicks/drags; returns false to request closing the menu
// 输入已更新目标后再推进确认，文本或目录变化会清空旧进度，所有提交入口都需要批准位。
// Advance confirmation after input updates the target; text/directory changes clear progress, and every commit entry requires approval.
void UiController::ProcessProtectedConfirmation(const std::vector<OverlayAction>& actions, const MouseState& mouse, ULONGLONG now) {
    auto& fb=m_model.fileBrowser;
    auto& mm=m_model.multilineModal;
    auto* state=fb.active ? &fb.confirmation : mm.active && m_model.isEditingText ? &mm.confirmation : nullptr;
    if (!state) return;
    if (m_model.confirmModal.active || m_model.savePrompt.active || fb.driveMenuOpen || fb.editingPath || m_model.isClosing ||
        m_model.imeActive || m_model.imeCandidates.visible) { state->hold.Cancel();state->requested=false;return; }
    const bool editing=m_model.isEditingText;
    auto scope=fb.active ? fb.currentDir+"\n"+fb.fileNameBuffer+"\n"+std::to_string(fb.selectedEntry) : std::string();
    if (editing) scope += "\n"+m_model.Editor().text+"\n"+std::to_string(m_model.Editor().caret)+":"+
        std::to_string(m_model.Editor().anchor)+":"+std::to_string(m_model.virtualKeyboard.selectedRow)+":"+std::to_string(m_model.virtualKeyboard.selectedCol);
    const bool changed=state->scope!=scope;
    state->scope=scope;
    auto source=Widgets::ReadKeyguideInput(m_model,state->button,{},mouse);
    source.pressed=state->requested;
    state->requested=false;
    if (editing) source.down=(source.down & ~3u)|OverlayInput::Instance().HeldTextConfirmSources();
    bool over=mouse.valid && PointInRect(mouse.x,mouse.y,fb.active ? fb.confirmBtnBounds : mm.confirmBtnBounds);
    for (const auto& guide:m_model.keyguides) if (guide.holdMs && mouse.valid && Widgets::HitTestKeyguide(guide,mouse.x,mouse.y)) over=true;
    // 虚拟键盘确认键同样在按下时起计时，抬起提交路径仍被批准位保护。
    // Virtual keyboard confirmation also starts on press, with release-time commits protected by the approval flag.
    if (editing && m_model.virtualKeyboard.active && !m_model.imeActive && !m_model.imeCandidates.visible) {
        int column=0;
        for (const auto& key:m_model.virtualKeyboard.keys) {
            const bool selected=key.row==m_model.virtualKeyboard.selectedRow && column++==m_model.virtualKeyboard.selectedCol;
            if (key.kind!=VirtualKeyKind::Confirm) continue;
            if (mouse.valid && PointInRect(mouse.x,mouse.y,key.bounds)) { over=true;source.pressed=source.pressed||mouse.leftClicked; }
            if (selected && OverlayInput::Instance().GetActiveDevice()==InputDevice::Gamepad)
                source.down|=(OverlayInput::Instance().HeldActionSources(OverlayAction::Activate)&2u)<<4;
        }
    }
    if (over && mouse.leftDown) source.down|=4;
    const bool navigated=std::any_of(actions.begin(),actions.end(),[](OverlayAction action) {
        return action==OverlayAction::NavUp || action==OverlayAction::NavDown || action==OverlayAction::NavLeft || action==OverlayAction::NavRight ||
            action==OverlayAction::PrevTab || action==OverlayAction::NextTab;
    });
    const bool interrupted=(changed && state->hold.running) || navigated || mouse.wheelDelta!=0 || (mouse.leftClicked && !over && !(source.down&8u));
    if (interrupted) source.pressed=false;
    if (Widgets::UpdateKeyguideHold(state->button,state->hold,source,interrupted,now)) {
        // [GameHTML] modalmessage.thtml:126：长按批准完成时播放一次 tick。
        // [GameHTML] modalmessage.thtml:126: play one tick when a hold confirmation completes.
        audio::Play(CRIMSON_SOUND_TICK);
        state->approved=true;
        if (editing) CommitTextEdit(); else CommitFileBrowserSelection();
    }
}

void UiController::ProcessHoldInputs(std::vector<OverlayAction>& actions, MouseState& mouse, ULONGLONG now) {
    if (m_model.savePrompt.active || m_model.confirmModal.active) {
        auto& bar=m_model.savePrompt.active ? static_cast<ModalActionBar&>(m_model.savePrompt) : static_cast<ModalActionBar&>(m_model.confirmModal);
        const int count=static_cast<int>(bar.keyguides.size());
        bar.pendingChoice=-1;
        m_model.saveHold.Cancel();m_model.resetHold.Cancel();
        if (!count) return;
        // [GameHTML] keyguide.thtml:40-50：快捷键先切换悬停目标，只有目标按钮能继续计时。
        // [GameHTML] keyguide.thtml:40-50: resolve shortcut focus before advancing only the targeted hold.
        const int previous = bar.selectedButton;
        bool interrupted = mouse.wheelDelta != 0;
        bool cancel = false;
        for (auto action : actions) {
            if (action == OverlayAction::BackOrClose || action == OverlayAction::ToggleOpen) cancel = true;
            if (action == OverlayAction::NavLeft || action == OverlayAction::NavRight) interrupted = true;
        }
        if (cancel) {
            Widgets::UpdateModalKeyguideFocus(bar, {OverlayAction::BackOrClose}, mouse);
            bar.pendingChoice = bar.selectedButton;
            return;
        }
        Widgets::UpdateModalKeyguideFocus(bar, actions, mouse);
        const int i = bar.selectedButton;
        auto& key = bar.keyguides[i];
        const auto state = Widgets::ReadKeyguideInput(m_model, key, actions, mouse, true, !m_model.savePrompt.active);
        interrupted = interrupted || previous != i || (mouse.leftClicked && !state.hovered);
        if (Widgets::UpdateKeyguideHold(key, bar.holds[i], state, interrupted, now)) {
            bar.pendingChoice = i;
            if (!(state.hovered && (mouse.leftClicked || mouse.leftDown)))
                Widgets::CaptureKeyguidePress(m_guidePress, key, now);
        }
        return;
    }
    for (auto* bar:{static_cast<ModalActionBar*>(&m_model.savePrompt),static_cast<ModalActionBar*>(&m_model.confirmModal)}) {
        bar->pendingChoice=-1;for (auto& hold:bar->holds) hold={};
    }
    if (m_model.fileBrowser.active || m_model.multilineModal.active) {
        m_model.saveHold.Cancel();m_model.resetHold.Cancel();
        return;
    }
    const std::string scope = m_model.inDetail ? m_model.activeModId + ":" + std::to_string(m_model.activeTabIndex) : "";
    const bool changed = scope != m_model.holdScope;
    m_model.holdScope = scope;
    const bool interrupted = changed || std::any_of(actions.begin(), actions.end(), [](OverlayAction a) {
        return a != OverlayAction::SaveSettings && a != OverlayAction::ResetDefault && a != OverlayAction::None;
    }) || mouse.wheelDelta != 0;
    for (const auto action : {OverlayAction::SaveSettings, OverlayAction::ResetDefault}) {
        auto& hold = action == OverlayAction::SaveSettings ? m_model.saveHold : m_model.resetHold;
        const auto guide = std::find_if(m_model.keyguides.begin(), m_model.keyguides.end(), [&](const auto& k) { return k.action == action && k.holdMs; });
        if (guide == m_model.keyguides.end()) { hold.Cancel(); continue; }
        auto state=Widgets::ReadKeyguideInput(m_model,*guide,actions,mouse);
        // 自定义操作独占实际按键，强制显示另一设备图标时也不能启动宿主长按。
        // Custom actions own their physical keys even when the other device's icons are forced.
        for (const auto& custom : m_model.tabActions) if (custom.enabled) {
            if (ShortcutDefaultAction(custom.keyboard_vk, false) == action) state.down &= ~1u;
            if (ShortcutDefaultAction(custom.gamepad_button, true) == action) state.down &= ~2u;
        }
        actions.erase(std::remove(actions.begin(),actions.end(),action),actions.end());
        const bool clickedElsewhere=mouse.leftClicked && !state.hovered;
        if (state.hovered && mouse.leftClicked) mouse.leftClicked=false;
        if (interrupted || clickedElsewhere) state.pressed=false;
        if (Widgets::UpdateKeyguideHold(*guide,hold,state,interrupted || clickedElsewhere,now)) actions.push_back(action);
    }
}

bool UiController::ProcessInputs(const ViewportMetrics& vp, const std::vector<OverlayAction>& actions,
                                 const MouseState& mouse, const std::string& langCode) {
    const auto tab = m_model.activeTabIndex;
    const auto row = m_model.selectedRowIndex;
    const auto scroll = m_model.targetScrollOffset;
    const bool detail = m_model.inDetail;
    const bool modal = m_model.confirmModal.active || m_model.savePrompt.active;
    const bool editing = m_model.isEditingText;
    const bool multiline = m_model.multilineModal.active;
    const float editScroll = editing ? m_model.EditScroll().y : 0;
    const bool browser = m_model.fileBrowser.active;
    const bool capturing = m_model.capturingRowIndex != SIZE_MAX;
    const auto entry = m_model.fileBrowser.selectedEntry;
    const auto drive = m_model.fileBrowser.currentDriveIndex;
    const bool custom = ModRegistry::Instance().GetActiveCustomPage().UsesCustomCanvas();
    bool back = std::find(actions.begin(), actions.end(), OverlayAction::BackOrClose) != actions.end();
    if (mouse.valid && mouse.leftClicked) for (const auto& guide : m_model.keyguides)
        if (guide.action == OverlayAction::BackOrClose && Widgets::HitTestKeyguide(guide,mouse.x,mouse.y)) back = true;
    const bool keep = ProcessInputsCore(vp, actions, mouse, langCode);
    if (custom) return keep;
    // [GameHTML] settingsview.html:154 click-select-sound；tabbar.thtml:151,162 子页签按键。
    // [GameHTML] settingsview.html:154 click-select-sound; tabbar.thtml:151,162 sub-tab keyguides.
    if (!modal && !editing && ((detail && m_model.inDetail && tab != m_model.activeTabIndex) ||
        (browser && m_model.fileBrowser.active && drive != m_model.fileBrowser.currentDriveIndex)))
        audio::Play(CRIMSON_SOUND_SUB_TAB);
    // [GameHTML] settingsview.html:202：只对列表方向输入播放；滚轮、悬停和滚动动画没有此绑定。
    // [GameHTML] settingsview.html:202: sound belongs to list axis input, not wheel, hover or scrolling animation.
    const bool navigation = std::any_of(actions.begin(), actions.end(), [](auto action) {
        return action == OverlayAction::NavUp || action == OverlayAction::NavDown;
    });
    if (!modal && !editing && navigation && (row != m_model.selectedRowIndex || scroll != m_model.targetScrollOffset ||
        (browser && entry != m_model.fileBrowser.selectedEntry))) audio::Play(CRIMSON_SOUND_NAVIGATE);
    // [GameHTML] settingsview.html:227,231：取消输入与主菜单关闭音效独立。
    // [GameHTML] settingsview.html:227,231: cancellation input is separate from the menu closing sound.
    if (back && !modal && !capturing && (!editing || !m_model.isEditingText)) audio::Play(CRIMSON_SOUND_CANCEL);
    // [GameHTML] modalmessage.thtml:66,77：扩展多行弹窗采用原生弹窗的显式滚动声。
    // [GameHTML] modalmessage.thtml:66,77: extended multiline dialogs use the native modal's explicit scroll sound.
    if (multiline && m_model.multilineModal.active && m_model.isEditingText && mouse.wheelDelta != 0 &&
        editScroll != m_model.EditScroll().y) audio::Play(CRIMSON_SOUND_SCROLL);
    return keep;
}

bool UiController::ProcessInputsCore(const ViewportMetrics& vp, const std::vector<OverlayAction>& actions,
                                     const MouseState& mouse, const std::string& langCode) {
    // 保存失败后允许重试、放弃或取消。在写入成功或玩家关闭提示前保留退出目标。
    // A failed attempt lets the player retry, discard or cancel. Keep the original
    // exit target until the worker succeeds or the player dismisses this prompt.
    auto& prompt = m_model.savePrompt;
    const auto result = HostConfigStore::Instance().TakeMenuSaveResult();
    const bool hostPrompt = prompt.active && m_model.activeModId == kHostModId;
    const bool waiting = hostPrompt && prompt.hostSavePending;
    if (result == MenuSaveResult::Failed) {
        if (hostPrompt) {
            if (waiting && !prompt.saveFailed) prompt.pendingChoice = -1;
            prompt.saveFailed = true;
        }
        m_hostSaveBannerPending = true;
        m_model.SetStatusBanner(I18nManager::Instance().GetText("cmm_status_save_failed", "Could not save settings. Please try again."));
        return true;
    }
    if (waiting && !prompt.saveFailed && result == MenuSaveResult::None) return true;
    if (result == MenuSaveResult::Saved && (waiting || m_hostSaveBannerPending)) {
        m_hostSaveBannerPending = false;
        const bool newerEdits = m_model.activeModId == kHostModId &&
            ActiveModHasUnsavedChanges();
        if (newerEdits) m_model.statusBanner.clear();
        else m_model.SetStatusBanner(I18nManager::Instance().GetText("cmm_status_saved", "Settings saved."));
        // 单独保存失败后，玩家也可能在重试期间打开退出提示。
        // The player can also open an exit prompt after a standalone Save failed.
        if (hostPrompt) {
            prompt.hostSavePending = false;
            prompt.saveFailed = false;
            prompt.pendingChoice = -1;
            if (newerEdits) return true;
            CaptureModalExit(1);
            prompt.active = false;
            if (prompt.exitTarget == SavePromptExitTarget::CloseMenu) return false;
            ReturnToModListDirect();
            return true;
        }
    }
    // Alt+F4 请求：无论菜单停在哪一层都关闭菜单并把退出序列交还游戏，未保存修改仍先经过保存提示。
    // Alt+F4 request: close the menu from any level and hand the quit sequence back to the game; unsaved changes still
    // go through the save prompt first.
    if (std::find(actions.begin(), actions.end(), OverlayAction::QuitGame) != actions.end()) return RequestCloseMenu();
    if (m_model.capturingRowIndex != SIZE_MAX) {
        // 优先响应底部按键提示按钮点击（清除/取消）
        // Prioritize bottom keyguide button clicks while capturing (Clear/Cancel)
        if (mouse.valid && (mouse.leftClicked || mouse.rightClicked)) {
            for (const auto& kg : m_model.keyguides) {
                // [GameHTML] keyguide.thtml:50：录制状态也使用可见按键的拾取区域，不扩大到无高光的留白。
                // [GameHTML] keyguide.thtml:50: capture mode also picks visible key content without extending into unhighlighted spacing.
                const bool hit = Widgets::HitTestKeyguide(kg,mouse.x,mouse.y);
                if (hit && mouse.leftClicked) {
                    if (kg.action == OverlayAction::BackOrClose) {
                        // [GameHTML] inputcustomizingview.html:285 的关闭操作使用取消声。
                        // [GameHTML] inputcustomizingview.html:285 uses cancellation feedback for closing.
                        audio::Play(CRIMSON_SOUND_CANCEL);
                        OverlayInput::Instance().CancelKeybindCapture();
                        m_model.capturingRowIndex = SIZE_MAX;
                        m_embeddedCapturing = false;
                        return true;
                    }
                    if (kg.action == OverlayAction::ResetDefault) {
                        if (m_embeddedCapturing || m_model.capturingRowIndex < m_model.rows.size()) {
                            // [GameHTML] inputcustomizingview.html:270 #InputCustomizingKeyguideEraseSet 清除绑定。
                            // [GameHTML] inputcustomizingview.html:270 #InputCustomizingKeyguideEraseSet clears bindings.
                            audio::Play(CRIMSON_SOUND_DEFAULT);
                            const auto& row = m_embeddedCapturing ? m_embeddedCaptureRow : m_model.rows[m_model.capturingRowIndex];
                            if (m_embeddedCapturing) {
                                OwnedSettingValue val;
                                val.type = CRIMSON_VALUE_STRING;
                                ModRegistry::Instance().ApplySettingChange(row.mod_id, row.tab_key, row.item.key, val);
                                m_embeddedControls.AddPendingFlag(row.mod_id, row.tab_key, row.item.key, CRIMSON_CONTROL_STATE_CHANGED);
                            } else {
                                SetRowText(m_model, row, "");
                            }
                            AutoSaveActiveMod();
                        }
                        OverlayInput::Instance().CancelKeybindCapture();
                        m_model.capturingRowIndex = SIZE_MAX;
                        m_embeddedCapturing = false;
                        return true;
                    }
                }
            }

            // 若点击在当前录制项的控制框内，则录制为鼠标左键或右键绑定
            // If clicked within the control bounds of the capturing row, record as mouse Left/Right binding
            if (m_embeddedCapturing || m_model.capturingRowIndex < m_model.rows.size()) {
                const auto& row = m_embeddedCapturing ? m_embeddedCaptureRow : m_model.rows[m_model.capturingRowIndex];
                if (PointInRect(mouse.x, mouse.y, row.controlBounds)) {
                    unsigned mod = 0;
                    if ((::GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) mod |= 1;
                    if ((::GetAsyncKeyState(VK_MENU) & 0x8000) != 0)    mod |= 2;
                    if ((::GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0)   mod |= 4;
                    crimson::Binding b{};
                    b.gamepad = false;
                    b.modifiers = mod;
                    b.code = mouse.rightClicked ? VK_RBUTTON : VK_LBUTTON;
                    if (!OverlayInput::Instance().AcceptsCapturedBinding(false,b.code)) return true;
                    const std::string serialized = crimson::SerializeBinding(b);
                    if (m_embeddedCapturing) {
                        OwnedSettingValue val;
                        val.type = CRIMSON_VALUE_STRING;
                        val.str_val = serialized;
                        ModRegistry::Instance().ApplySettingChange(row.mod_id, row.tab_key, row.item.key, val);
                        m_embeddedControls.AddPendingFlag(row.mod_id, row.tab_key, row.item.key, CRIMSON_CONTROL_STATE_CHANGED);
                    } else {
                        SetRowText(m_model, row, serialized);
                    }
                    AutoSaveActiveMod();
                    OverlayInput::Instance().CancelKeybindCapture();
                    m_model.capturingRowIndex = SIZE_MAX;
                    m_embeddedCapturing = false;
                    return true;
                }
            }

            // 仅左键点击外部取消录制；右键只在录制框内作为绑定输入。
            // Only an outside left click cancels capture; right clicks are binding input inside the capture control only.
            if (mouse.leftClicked) {
                OverlayInput::Instance().CancelKeybindCapture();
                m_model.capturingRowIndex = SIZE_MAX;
                m_embeddedCapturing = false;
            }
            return true;
        }
        // 录制热键中：完成或取消时把录制结果写回设置项
        // While capturing a keybind: write the captured binding back to the setting when completed or cancelled
        const auto res = OverlayInput::Instance().ConsumeKeybindCaptureResult();
        if (res.completed || res.cancelled) {
            // [GameHTML] inputcustomizingview.html:270,285：键盘清除与取消复用相同按键组音效。
            // [GameHTML] inputcustomizingview.html:270,285: keyboard clear and cancel reuse action-bar feedback.
            if (res.cancelled) audio::Play(CRIMSON_SOUND_CANCEL);
            else if (res.bindingStr.empty()) audio::Play(CRIMSON_SOUND_DEFAULT);
            if (res.completed && (m_embeddedCapturing || m_model.capturingRowIndex < m_model.rows.size())) {
                const auto& row = m_embeddedCapturing ? m_embeddedCaptureRow : m_model.rows[m_model.capturingRowIndex];
                if (m_embeddedCapturing) {
                    OwnedSettingValue val;
                    val.type = CRIMSON_VALUE_STRING;
                    val.str_val = res.bindingStr;
                    ModRegistry::Instance().ApplySettingChange(row.mod_id, row.tab_key, row.item.key, val);
                    m_embeddedControls.AddPendingFlag(row.mod_id, row.tab_key, row.item.key, CRIMSON_CONTROL_STATE_CHANGED);
                } else {
                    SetRowText(m_model, row, res.bindingStr);
                }
                AutoSaveActiveMod();
            }
            m_model.capturingRowIndex = SIZE_MAX;
            m_embeddedCapturing = false;
        } else if (std::find(actions.begin(), actions.end(), OverlayAction::BackOrClose) != actions.end()) {
            // [GameHTML] inputcustomizingview.html:285 兜底消费排队中的返回或关闭动作，确保快速取消或虚拟返回始终能退出录制。
            // [GameHTML] inputcustomizingview.html:285 Consume any queued BackOrClose action as a fallback so a rapid cancel or virtual Back always exits capture.
            audio::Play(CRIMSON_SOUND_CANCEL);
            OverlayInput::Instance().CancelKeybindCapture();
            m_model.capturingRowIndex = SIZE_MAX;
            m_embeddedCapturing = false;
        }
        return true;
    }

    if (m_model.isEditingText && !m_model.confirmModal.active && !m_model.savePrompt.active) {
        ProcessTextEditInput(vp, actions, mouse);
        return true;
    }

    // 所有确认弹窗的输入由共用按键组先处理；这里只执行已确认的结果。
    // Shared action bars process all modal input first; dispatch only completed choices here.
    if (m_model.confirmModal.active) {
        if (m_model.confirmModal.pendingChoice>=0) ExecuteConfirmModalChoice(m_model.confirmModal.pendingChoice);
        return true;
    }
    if (m_model.savePrompt.active) {
        return m_model.savePrompt.pendingChoice<0 || ExecuteSavePromptChoice(m_model.savePrompt.pendingChoice);
    }

    // 处理游戏设置风格全屏文件浏览器输入（支持与主设置页一致的悬停跟随、平滑滚轮、拖拽滚动条与 Q/E/箭头切换盘符）
    // Handle full-screen file browser inputs (matches main settings list: hover-follows-focus, smooth wheel, draggable scrollbar and drive switching)
    if (m_model.fileBrowser.active) {
        auto& fb = m_model.fileBrowser;
        const float itemStride = Layout::kRowHeight + Layout::kRowGap;
        const float listH = std::max(40.0f, fb.listBounds.bottom - fb.listBounds.top);
        const float totalH = static_cast<float>(fb.EntryCount()) * itemStride;
        const float maxFbScroll = std::max(0.0f, totalH - listH);

        auto scrollFbIntoView = [&]() {
            const float top = static_cast<float>(fb.selectedEntry) * itemStride;
            const float bot = top + Layout::kRowHeight;
            if (top - itemStride < fb.targetScrollOffset) fb.targetScrollOffset = std::max(0.0f, top - itemStride);
            else if (bot + itemStride > fb.targetScrollOffset + listH) fb.targetScrollOffset = std::min(maxFbScroll, bot + itemStride - listH);
        };
        auto openDriveMenu = [&]() {
            // [GameHTML] settingsview.html:217：扩展文件页复用原生设置的选择反馈。
            // [GameHTML] settingsview.html:217: the extended file page reuses native settings selection feedback.
            audio::Play(CRIMSON_SOUND_DEFAULT);
            if (fb.UsesSearch()) { BeginFileBrowserTextEdit(true); m_model.Editor().SelectAll(); return; }
            if (fb.drives.empty()) return;
            m_modalExits[6] = {};
            fb.driveMenuOpen = true;
            fb.highlightedDrive = std::min(fb.currentDriveIndex, fb.drives.size() - 1);
            fb.isDraggingScrollbar = false;
        };
        auto selectDrive = [&](std::size_t index) {
            if (index >= fb.drives.size()) return;
            FileBrowserRequest request;
            request.operation = FileBrowserOperation::Directory;
            request.path = fb.drives[index] + "\\";
            CloseDriveMenu();
            QueueFileBrowserIO(std::move(request));
        };
        // [GameHTML] modalmessage.thtml:18 #ModalBackGroundClick：盘符弹窗独占输入，取消点击不得穿透到底层文件列表。
        // [GameHTML] modalmessage.thtml:18 #ModalBackGroundClick: the drive modal owns input so cancellation clicks never reach the file list.
        if (fb.driveMenuOpen) {
            auto moveDrive = [&](int direction) {
                if (fb.drives.empty()) return;
                const int count = static_cast<int>(fb.drives.size());
                fb.highlightedDrive = static_cast<std::size_t>((static_cast<int>(fb.highlightedDrive) + direction + count) % count);
            };
            for (const auto action : actions) {
                if (action == OverlayAction::NavUp || action == OverlayAction::PrevTab) moveDrive(-1);
                else if (action == OverlayAction::NavDown || action == OverlayAction::NextTab) moveDrive(1);
                else if (action == OverlayAction::Activate || action == OverlayAction::SaveSettings) { selectDrive(fb.highlightedDrive); return true; }
                else if (action == OverlayAction::BackOrClose || action == OverlayAction::ToggleOpen || action == OverlayAction::Search) { CloseDriveMenu(); return true; }
            }
            if (mouse.valid) {
                if (PointInRect(mouse.x, mouse.y, fb.driveMenuBounds) && std::fabs(mouse.wheelDelta) > 0.01f) moveDrive(mouse.wheelDelta > 0.0f ? -1 : 1);
                for (std::size_t i = 0; i < fb.driveOptionBounds.size(); ++i) {
                    const auto& bounds = fb.driveOptionBounds[i];
                    if (bounds.bottom > bounds.top && PointInRect(mouse.x, mouse.y, bounds)) {
                        if (mouse.leftClicked) {
                            fb.highlightedDrive = i;
                            selectDrive(i);
                            return true;
                        }
                    }
                }
                if (mouse.leftClicked) {
                    for (const auto& guide : fb.driveActions.keyguides) {
                        if (Widgets::HitTestKeyguide(guide,mouse.x,mouse.y)) {
                            if (guide.action == OverlayAction::Activate) selectDrive(fb.highlightedDrive);
                            else CloseDriveMenu();
                            return true;
                        }
                    }
                    if (!PointInRect(mouse.x, mouse.y, fb.driveMenuBounds)) CloseDriveMenu();
                }
            }
            return true;
        }
        auto goParentDir = [&]() {
            if (fb.UsesSearch()) { CloseFileBrowser(); return; }
            std::filesystem::path p(Utf8ToWide(fb.currentDir));
            if (p.has_parent_path() && p.parent_path() != p) {
                fb.currentDir = WideToUtf8(p.parent_path().c_str());
                RefreshFileBrowserEntries();
            }
        };
        auto activateEntry = [&](std::size_t idx) {
            if (idx >= fb.EntryCount()) return;
            if (fb.IsDropdown()) { fb.selectedEntry = idx; return; }
            // [GameHTML] settingsview.html:217：文件列表激活沿用设置列表选择声。
            // [GameHTML] settingsview.html:217: file list activation reuses settings list selection feedback.
            audio::Play(CRIMSON_SOUND_DEFAULT);
            const auto entry = fb.entries[idx];
            if (entry.is_dir) {
                fb.currentDir = entry.full_path_utf8;
                RefreshFileBrowserEntries();
            } else {
                fb.fileNameBuffer = entry.name_utf8;
            }
        };

        for (OverlayAction act : actions) {
            switch (act) {
                case OverlayAction::BackOrClose:
                case OverlayAction::ToggleOpen:
                    CloseFileBrowser();
                    return true;
                case OverlayAction::NavUp:
                    if (fb.selectedEntry > 0) --fb.selectedEntry;
                    scrollFbIntoView();
                    break;
                case OverlayAction::NavDown:
                    if (fb.selectedEntry + 1 < fb.EntryCount()) ++fb.selectedEntry;
                    scrollFbIntoView();
                    break;
                case OverlayAction::NavLeft:
                    goParentDir();
                    break;
                case OverlayAction::Search:
                case OverlayAction::PrevTab:
                case OverlayAction::NextTab:
                    openDriveMenu();
                    return true;
                case OverlayAction::ResetDefault:
                    if (fb.UsesSearch()) ClearBrowserSearch();
                    else BeginFileNameEdit();
                    return true;
                case OverlayAction::ClearSearch:
                    ClearBrowserSearch();
                    return true;
                // L3 在文件浏览器仍编辑路径；H 不触发文件操作。
                // L3 still edits the path in the file browser; H does not trigger a file action.
                case OverlayAction::OpenModHomepage:
                    if (OverlayInput::Instance().GetActiveDevice() != InputDevice::Gamepad) break;
                    [[fallthrough]];
                case OverlayAction::EditPath:
                    BeginFileBrowserTextEdit(true);
                    m_model.Editor().SelectAll();
                    return true;
                case OverlayAction::Activate:
                    if (fb.selectedEntry < fb.EntryCount()) {
                        activateEntry(fb.selectedEntry);
                    }
                    return true;
                case OverlayAction::SaveSettings:
                    CommitFileBrowserSelection();
                    return true;
                default:
                    break;
            }
        }
        if (mouse.valid) {
            if (mouse.leftReleased || !mouse.leftDown) {
                fb.isDraggingScrollbar = false;
            }
            if (fb.isDraggingScrollbar && mouse.leftDown) {
                const float thumbH = fb.scrollbarThumbBounds.bottom - fb.scrollbarThumbBounds.top;
                const float travel = std::max(1.0f, listH - thumbH);
                const float dy = mouse.y - fb.scrollbarDragAnchorY;
                fb.targetScrollOffset = std::clamp(fb.scrollbarDragStartOffset + (dy / travel) * maxFbScroll, 0.0f, maxFbScroll);
                fb.scrollOffset = fb.targetScrollOffset;
                return true;
            }
            if (std::fabs(mouse.wheelDelta) > 0.01f) {
                fb.targetScrollOffset = std::clamp(fb.targetScrollOffset - mouse.wheelDelta * itemStride * 2.0f, 0.0f, maxFbScroll);
            }
            // 文件/字体列表高亮边框仅由键盘或点击切换激活项，鼠标悬停仅触发行内斜纹。
            // File/font list focus border follows keyboard or click activation; mouse hover only drives the row diagonal sweep.
            if (mouse.leftClicked) {
                if (fb.scrollbarTrackBounds.right > fb.scrollbarTrackBounds.left && PointInRect(mouse.x, mouse.y, fb.scrollbarTrackBounds)) {
                    fb.isDraggingScrollbar = true;
                    fb.scrollbarDragAnchorY = mouse.y;
                    fb.scrollbarDragStartOffset = fb.scrollOffset;
                    if (!PointInRect(mouse.x, mouse.y, fb.scrollbarThumbBounds)) {
                        const float ratio = std::clamp((mouse.y - fb.listBounds.top) / listH, 0.0f, 1.0f);
                        fb.targetScrollOffset = ratio * maxFbScroll;
                        fb.scrollbarDragStartOffset = fb.targetScrollOffset;
                    }
                    return true;
                }
                if (PointInRect(mouse.x, mouse.y, fb.upBtnBounds)) { goParentDir(); return true; }
                if (PointInRect(mouse.x, mouse.y, fb.pathBounds)) {
                    BeginFileBrowserTextEdit(true);
                    ProcessTextEditInput(vp,{},mouse);
                    return true;
                }
                if (PointInRect(mouse.x, mouse.y, fb.confirmBtnBounds)) { CommitFileBrowserSelection(); return true; }
                if (PointInRect(mouse.x, mouse.y, fb.cancelBtnBounds)) { CloseFileBrowser(); return true; }
                for (const auto& kg : m_model.keyguides) {
                    if (Widgets::HitTestKeyguide(kg,mouse.x,mouse.y)) {
                        if (kg.action == OverlayAction::BackOrClose) { CloseFileBrowser(); return true; }
                        if (kg.action == OverlayAction::SaveSettings) { CommitFileBrowserSelection(); return true; }
                        if (kg.action == OverlayAction::Search) { openDriveMenu(); return true; }
                        if (kg.action == OverlayAction::ClearSearch) { ClearBrowserSearch(); return true; }
                        if (kg.action == OverlayAction::ResetDefault) { BeginFileNameEdit(); return true; }
                        if (kg.action == OverlayAction::EditPath) { BeginFileBrowserTextEdit(true); m_model.Editor().SelectAll(); return true; }
                        if (kg.action == OverlayAction::NavLeft) { goParentDir(); return true; }
                        if (kg.action == OverlayAction::Activate) { activateEntry(fb.selectedEntry); return true; }
                    }
                }
                if (fb.fileNameBounds.right > fb.fileNameBounds.left && PointInRect(mouse.x, mouse.y, fb.fileNameBounds)) {
                    BeginFileNameEdit();
                    // 初次点击直接交给共用选区逻辑，避免首段拖拽只有聚焦而没有锚点。
                    // Route the first click through shared selection logic so the initial drag has an anchor as well as focus.
                    ProcessTextEditInput(vp,{},mouse);
                    return true;
                }
                if (PointInRect(mouse.x, mouse.y, fb.listBounds)) {
                    const auto [first, end] = fb.VisibleRange();
                    for (std::size_t i = first; i < end; ++i) {
                        if (PointInRect(mouse.x, mouse.y, fb.EntryBounds(i))) {
                            if (fb.IsDropdown() || fb.entries[i].is_dir) {
                                activateEntry(i);
                            } else {
                                fb.selectedEntry = i;
                                fb.fileNameBuffer = fb.entries[i].name_utf8;
                            }
                            return true;
                        }
                    }
                }
            }
        }
        return true;
    }

    // 优先处理保存确认模态弹窗输入（屏蔽底层一切交互；支持左右选按钮、确认键以及各按钮直达快捷键）
    // Prioritize save-prompt modal inputs (blocks all underlying interactions; supports L/R focus, Activate, and direct button hotkeys)
    // 第三层完全自绘页面输入转发：处理返回/关闭或将输入事件派发给 Mod
    // Forward inputs to the third-level custom page: handle Back/close or dispatch input events to the mod
    if (const auto page = ModRegistry::Instance().GetActiveCustomPage();
        page.UsesCustomCanvas() && !m_model.menuAboveCustomPage) {
        for (OverlayAction act : actions) {
            if (act == OverlayAction::BackOrClose) {
                if (page.flags & CRIMSON_PAGE_PREVIEW) continue;
                return CloseCustomPageForBack();
            }
            if (act == OverlayAction::ToggleOpen) {
                // 第三层页面激活时按 F5 不关闭页面，而是将宿主菜单切到上层显示。
                // Pressing F5 while a third-level page is active raises the host menu above it instead of closing the page.
                m_model.menuAboveCustomPage = true;
                return true;
            }
        }
        // 预览页按住右键或无焦点控件时跳过嵌入式控件输入，避免 WASD 与鼠标误改控件。
        // Skip embedded control inputs while holding RMB on a preview page so WASD and mouse do not alter controls.
        const bool flyingPreviewCamera = (page.flags & CRIMSON_PAGE_PREVIEW) != 0 &&
                                         (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
        if (!flyingPreviewCamera && ProcessEmbeddedControlInputs(actions, mouse, langCode)) {
            return true;
        }
        for (OverlayAction act : actions) {
            CrimsonCustomInputEvent ev{};
            ev.kind = CRIMSON_INPUT_ACTION;
            switch (act) {
                case OverlayAction::NavUp: ev.action = CRIMSON_NAV_UP; break;
                case OverlayAction::NavDown: ev.action = CRIMSON_NAV_DOWN; break;
                case OverlayAction::NavLeft: ev.action = CRIMSON_NAV_LEFT; break;
                case OverlayAction::NavRight: ev.action = CRIMSON_NAV_RIGHT; break;
                case OverlayAction::Activate: ev.action = CRIMSON_NAV_ACTIVATE; break;
                case OverlayAction::BackOrClose: ev.action = CRIMSON_NAV_BACK; break;
                case OverlayAction::ResetDefault: ev.action = CRIMSON_NAV_RESET; break;
                case OverlayAction::SaveSettings: ev.action = CRIMSON_NAV_SAVE; break;
                case OverlayAction::PrevTab: ev.action = CRIMSON_NAV_PREV_TAB; break;
                case OverlayAction::NextTab: ev.action = CRIMSON_NAV_NEXT_TAB; break;
                default: break;
            }
            if (ev.action != CRIMSON_NAV_NONE) {
                ModRegistry::Instance().DispatchCustomPageInput(ev);
            }
        }
        if (mouse.valid) {
            if (mouse.leftClicked && !(page.flags & CRIMSON_PAGE_PREVIEW)) {
                // 点击底部常驻返回提示直接退出第三层页面
                // Clicking the persistent bottom Back keyguide exits the third-level page
                for (const auto& kg : m_model.keyguides) {
                    if (kg.action == OverlayAction::BackOrClose && Widgets::HitTestKeyguide(kg,mouse.x,mouse.y)) {
                        return CloseCustomPageForBack();
                    }
                }
            }
            CrimsonCustomInputEvent ev{};
            ev.mouse_x = mouse.x;
            ev.mouse_y = mouse.y;
            if (mouse.moved) {
                ev.kind = CRIMSON_INPUT_MOUSE_MOVE;
                ModRegistry::Instance().DispatchCustomPageInput(ev);
            }
            if (mouse.leftClicked) {
                ev.kind = CRIMSON_INPUT_MOUSE_DOWN;
                ev.mouse_button = 1;
                ModRegistry::Instance().DispatchCustomPageInput(ev);
            }
            if (std::fabs(mouse.wheelDelta) > 0.01f) {
                ev.kind = CRIMSON_INPUT_MOUSE_WHEEL;
                ev.wheel_delta = mouse.wheelDelta;
                ModRegistry::Instance().DispatchCustomPageInput(ev);
            }
        }
        return true;
    }

    if (const auto customTab = ActiveCustomTabBinding()) {
        const std::string tabKey = m_model.tabs[m_model.activeTabIndex].tab_key;
        SyncCustomTabLifecycle(customTab, m_model.activeModId, tabKey);
        for (OverlayAction act : actions) {
            if (act == OverlayAction::ToggleOpen) return false;
            if (act == OverlayAction::BackOrClose) {
                ReturnToModList();
                return true;
            }
            if (act == OverlayAction::PrevTab && m_model.tabs.size() > 1u) {
                m_model.activeTabIndex = (m_model.activeTabIndex == 0) ? (m_model.tabs.size() - 1) : (m_model.activeTabIndex - 1);
                m_model.selectedRowIndex = 0;
                m_model.scrollOffset = m_model.targetScrollOffset = 0.0f;
                return true;
            }
            if (act == OverlayAction::NextTab && m_model.tabs.size() > 1u) {
                m_model.activeTabIndex = (m_model.activeTabIndex + 1) % m_model.tabs.size();
                m_model.selectedRowIndex = 0;
                m_model.scrollOffset = m_model.targetScrollOffset = 0.0f;
                return true;
            }
        }
        if (mouse.valid && mouse.leftClicked) {
            for (std::size_t t = 0; t < m_model.tabs.size(); ++t) {
                if (PointInRect(mouse.x, mouse.y, m_model.tabs[t].bounds)) {
                    m_model.activeTabIndex = t;
                    m_model.selectedRowIndex = 0;
                    m_model.scrollOffset = m_model.targetScrollOffset = 0.0f;
                    return true;
                }
            }
            for (const auto& kg : m_model.keyguides) {
                if (kg.action == OverlayAction::BackOrClose && Widgets::HitTestKeyguide(kg, mouse.x, mouse.y)) {
                    ReturnToModList();
                    return true;
                }
            }
        }
        if (ProcessEmbeddedControlInputs(actions, mouse, langCode)) {
            return true;
        }
        if (customTab->callbacks.on_input) {
            for (OverlayAction act : actions) {
                CrimsonCustomInputEvent ev{};
                ev.kind = CRIMSON_INPUT_ACTION;
                switch (act) {
                    case OverlayAction::NavUp: ev.action = CRIMSON_NAV_UP; break;
                    case OverlayAction::NavDown: ev.action = CRIMSON_NAV_DOWN; break;
                    case OverlayAction::NavLeft: ev.action = CRIMSON_NAV_LEFT; break;
                    case OverlayAction::NavRight: ev.action = CRIMSON_NAV_RIGHT; break;
                    case OverlayAction::Activate: ev.action = CRIMSON_NAV_ACTIVATE; break;
                    case OverlayAction::ResetDefault: ev.action = CRIMSON_NAV_RESET; break;
                    case OverlayAction::SaveSettings: ev.action = CRIMSON_NAV_SAVE; break;
                    default: break;
                }
                if (ev.action != CRIMSON_NAV_NONE) {
                    customTab->Input(ev);
                }
            }
            if (mouse.valid) {
                CrimsonCustomInputEvent ev{};
                ev.mouse_x = mouse.x;
                ev.mouse_y = mouse.y;
                if (mouse.moved) {
                    ev.kind = CRIMSON_INPUT_MOUSE_MOVE;
                    customTab->Input(ev);
                }
                if (mouse.leftClicked) {
                    ev.kind = CRIMSON_INPUT_MOUSE_DOWN;
                    ev.mouse_button = 1;
                    customTab->Input(ev);
                }
                if (std::fabs(mouse.wheelDelta) > 0.01f) {
                    ev.kind = CRIMSON_INPUT_MOUSE_WHEEL;
                    ev.wheel_delta = mouse.wheelDelta;
                    customTab->Input(ev);
                }
            }
        }
        return true;
    }

    for (OverlayAction act : actions) {
        if (m_model.hostControlsPage) {
            if (act == OverlayAction::BackOrClose) return LeaveHostControlsPage(false);
            if (act == OverlayAction::ToggleOpen) return LeaveHostControlsPage(true);
            if (act == OverlayAction::PrevTab || act == OverlayAction::NextTab || act == OverlayAction::Search ||
                act == OverlayAction::SaveSettings || act == OverlayAction::ResetDefault || act == OverlayAction::RadialAdd ||
                act == OverlayAction::EditPath || act == OverlayAction::OpenModHomepage || act == OverlayAction::ToggleIniPlainText) continue;
        }
        if (act == OverlayAction::RadialAdd || act == OverlayAction::EditPath) {
            AddFocusedToRadial();
            return true;
        }
        if (m_model.radialSelection && (act == OverlayAction::SaveSettings || act == OverlayAction::ResetDefault ||
            act == OverlayAction::Search || act == OverlayAction::OpenModHomepage || act == OverlayAction::ToggleIniPlainText)) continue;
        // 自绘行只消费声明的导航动作；菜单开关与切页不转交模组。
        // Custom rows consume only declared navigation actions; menu toggle and tab switching stay with the host.
        if (DispatchFocusedCustomRowAction(act)) continue;
        switch (act) {
            case OverlayAction::ToggleOpen:
                if (m_model.menuAboveCustomPage &&
                    ModRegistry::Instance().GetActiveCustomPage().UsesCustomCanvas()) {
                    // 宿主菜单覆盖在第三层页面之上时，再按 F5 仅收起宿主菜单回到第三层页面。
                    // When the host menu sits above a third-level page, pressing F5 again hides only the host menu.
                    m_model.menuAboveCustomPage = false;
                    return true;
                }
                return RequestCloseMenu();

            case OverlayAction::BackOrClose:
                if (!m_model.search.query.empty()) {
                    // 若存在搜索过滤词，按 Esc 优先清除搜索恢复完整列表
                    // When a search filter is active, Esc clears the search first to restore the full list
                    m_model.search.query.clear();
                    return true;
                }
                if (m_model.inDetail) {
                    ReturnToModList();
                    return true;
                }
                if (m_model.menuAboveCustomPage &&
                    ModRegistry::Instance().GetActiveCustomPage().UsesCustomCanvas()) {
                    m_model.menuAboveCustomPage = false;
                    return true;
                }
                if (m_model.radialSelection) { m_radialReturnRequested = true; return true; }
                return false;

            case OverlayAction::OpenModHomepage:
                OpenCurrentModHomepage(langCode);
                return true;

            case OverlayAction::ToggleIniPlainText:
                if (m_model.inDetail && m_model.activeModId.rfind("ini_", 0) == 0) {
                    cmm::ini_bridge::TogglePlainTextMode(m_model.activeModId);
                    return true;
                }
                break;

            case OverlayAction::Search:
                // 打开居中弹窗式设置搜索
                // Open centered spotlight-style settings search modal
                OpenSearchModal();
                return true;

            case OverlayAction::NavUp:
                m_model.MoveFocus(-1);
                break;

            case OverlayAction::NavDown:
                m_model.MoveFocus(1);
                break;

            case OverlayAction::NavLeft:
                if (m_model.selectedRowIndex < m_model.rows.size()) {
                    AdjustRowValue(m_model.rows[m_model.selectedRowIndex], -1);
                }
                break;

            case OverlayAction::NavRight:
                if (m_model.selectedRowIndex < m_model.rows.size()) {
                    AdjustRowValue(m_model.rows[m_model.selectedRowIndex], 1);
                }
                break;

            case OverlayAction::Activate:
                if (m_model.selectedRowIndex < m_model.rows.size()) {
                    ActivateRow(m_model.rows[m_model.selectedRowIndex], false);
                }
                break;

            case OverlayAction::PrevTab:
                if (m_model.inDetail && m_model.tabs.size() > 1u) {
                    m_model.activeTabIndex = (m_model.activeTabIndex == 0) ? (m_model.tabs.size() - 1) : (m_model.activeTabIndex - 1);
                    m_model.selectedRowIndex = 0;
                    m_model.scrollOffset = 0.0f;
                    m_model.targetScrollOffset = 0.0f;
                }
                break;

            case OverlayAction::NextTab:
                if (m_model.inDetail && m_model.tabs.size() > 1u) {
                    m_model.activeTabIndex = (m_model.activeTabIndex + 1) % m_model.tabs.size();
                    m_model.selectedRowIndex = 0;
                    m_model.scrollOffset = 0.0f;
                    m_model.targetScrollOffset = 0.0f;
                }
                break;

            case OverlayAction::ResetDefault:
                if (!m_model.inDetail) ToggleFocusedModEnabled();
                else ResetCurrentPageDefaults(langCode);
                break;

            case OverlayAction::SaveSettings:
                SaveCurrentMod(langCode);
                break;

            default:
                break;
        }
    }

    const float listHeight = m_model.visibleListHeight;
    // 鼠标滚轮：普通浏览态始终平滑滚动主列表，未激活控件绝不拦截滚轮避免滚动滞涩
    // Mouse wheel: always smoothly scrolls the main list while browsing; unactivated controls never hijack the wheel
    if (std::fabs(mouse.wheelDelta) > 0.01f) {
        const float maxScroll = std::max(0.0f, m_model.totalContentHeight - listHeight);
        m_model.targetScrollOffset = std::clamp(
            m_model.targetScrollOffset - mouse.wheelDelta * (Layout::kRowHeight + Layout::kRowGap) * 2.0f,
            0.0f, maxScroll);
    }

    // 高亮边框始终跟随激活项（键盘/手柄导航或鼠标点击）；鼠标悬停仅保留行内斜纹，不抢占激活边框。
    // The highlight border always stays on the active item (keyboard/gamepad nav or click); mouse hover only drives the row diagonal sweep.

    if (mouse.leftClicked) {
        if (m_model.inDetail && !m_model.hostControlsPage && m_model.tabs.size() > 1u) {
            if (PointInRect(mouse.x, mouse.y, m_model.prevTabGuideBounds)) {
                m_model.activeTabIndex = (m_model.activeTabIndex == 0) ? (m_model.tabs.size() - 1) : (m_model.activeTabIndex - 1);
                m_model.selectedRowIndex = 0;
                m_model.scrollOffset = 0.0f;
                m_model.targetScrollOffset = 0.0f;
                return true;
            }
            if (PointInRect(mouse.x, mouse.y, m_model.nextTabGuideBounds)) {
                m_model.activeTabIndex = (m_model.activeTabIndex + 1) % m_model.tabs.size();
                m_model.selectedRowIndex = 0;
                m_model.scrollOffset = 0.0f;
                m_model.targetScrollOffset = 0.0f;
                return true;
            }
            for (std::size_t i = 0; i < m_model.tabs.size(); ++i) {
                if (PointInRect(mouse.x, mouse.y, m_model.tabs[i].bounds)) {
                    m_model.activeTabIndex = i;
                    m_model.selectedRowIndex = 0;
                    m_model.scrollOffset = 0.0f;
                    m_model.targetScrollOffset = 0.0f;
                    return true;
                }
            }
        }
        if (PointInRect(mouse.x, mouse.y, m_model.scrollbarTrackBounds)) {
            m_model.isDraggingScrollbar = true;
            m_model.scrollbarDragAnchorY = mouse.y;
            m_model.scrollbarDragStartOffset = m_model.targetScrollOffset;
            if (!PointInRect(mouse.x, mouse.y, m_model.scrollbarThumbBounds)) {
                const float ratio = std::clamp((mouse.y - vp.ListTop()) / listHeight, 0.0f, 1.0f);
                const float maxScroll = std::max(0.0f, m_model.totalContentHeight - listHeight);
                m_model.targetScrollOffset = ratio * maxScroll;
                m_model.scrollbarDragStartOffset = m_model.targetScrollOffset;
            }
            return true;
        }
        // 点击搜索栏恢复文本焦点。
        // Clicking the search bar restores text focus.
        if (PointInRect(mouse.x, mouse.y, m_model.search.barBounds)) {
            m_model.search.editing = true;
            BeginTextEdit(m_model.search.query, SIZE_MAX, false, false, false, false);
            return true;
        }

        for (const auto& kg : m_model.keyguides) {
            if (Widgets::HitTestKeyguide(kg,mouse.x,mouse.y)) {
                if (kg.action == OverlayAction::RadialAdd) { AddFocusedToRadial(); return true; }
                if (kg.action == OverlayAction::BackOrClose) {
                    if (m_model.hostControlsPage) return LeaveHostControlsPage(false);
                    if (DispatchFocusedCustomRowAction(kg.action)) return true;
                    if (m_model.inDetail) { ReturnToModList(); return true; }
                    if (m_model.radialSelection) { m_radialReturnRequested = true; return true; }
                    return false;
                }
                if (kg.action == OverlayAction::ToggleOpen) {
                    if (m_model.menuAboveCustomPage &&
                        ModRegistry::Instance().GetActiveCustomPage().UsesCustomCanvas()) {
                        m_model.menuAboveCustomPage = false;
                        return true;
                    }
                    return RequestCloseMenu();
                }
                if (kg.action == OverlayAction::ResetDefault) {
                    if (!m_model.inDetail) ToggleFocusedModEnabled();
                    else if (!DispatchFocusedCustomRowAction(kg.action)) ResetCurrentPageDefaults(langCode);
                    return true;
                }
                if (kg.action == OverlayAction::SaveSettings) { SaveCurrentMod(langCode); return true; }
                if (kg.action == OverlayAction::OpenModHomepage) { OpenCurrentModHomepage(langCode); return true; }
                if (kg.action == OverlayAction::ToggleIniPlainText) {
                    if (m_model.inDetail && m_model.activeModId.rfind("ini_", 0) == 0) {
                        cmm::ini_bridge::TogglePlainTextMode(m_model.activeModId);
                        return true;
                    }
                    return false;
                }
                if (kg.action == OverlayAction::Search) {
                    OpenSearchModal();
                    return true;
                }
                if (kg.action == OverlayAction::Activate && m_model.selectedRowIndex < m_model.rows.size()) {
                    ActivateRow(m_model.rows[m_model.selectedRowIndex]);
                    return true;
                }
            }
        }
        for (std::size_t i = 0; i < m_model.rows.size(); ++i) {
            auto& row = m_model.rows[i];
            if (mouse.y < vp.ListTop() || mouse.y > vp.ListTop() + m_model.visibleListHeight) continue;
            if (!row.IsFocusable() || !PointInRect(mouse.x, mouse.y, row.bounds)) continue;
            m_model.selectedRowIndex = i;
            if (m_model.radialSelection) { ActivateRow(row); return true; }

            if (row.kind == RowKind::CustomRow) {
                // 自绘行点击只派发一次左键按下，未消费时再按普通确认处理。
                // A custom-row click dispatches one left-button press, falling back to ordinary activation only when unconsumed.
                const std::string tabKey = (row.tab_index < m_model.tabs.size()) ? m_model.tabs[row.tab_index].tab_key : std::string();
                CrimsonCustomInputEvent ev{};
                ev.kind = CRIMSON_INPUT_MOUSE_DOWN;
                ev.mouse_x = mouse.x;
                ev.mouse_y = mouse.y;
                ev.mouse_button = 1;
                if (!ModRegistry::Instance().DispatchCustomRowInput(row.mod_id, tabKey, row.item.key, ev)) ActivateRow(row);
                return true;
            }

            if (row.kind == RowKind::ReorderItem) {
                if (PointInRect(mouse.x, mouse.y, row.upArrowBounds)) {
                    AdjustRowValue(row, -1);
                    return true;
                }
                if (PointInRect(mouse.x, mouse.y, row.downArrowBounds)) {
                    AdjustRowValue(row, 1);
                    return true;
                }
                if (PointInRect(mouse.x, mouse.y, row.toggleBounds)) {
                    ActivateRow(row);
                    return true;
                }
            }

            if (row.kind == RowKind::Toggle || row.kind == RowKind::Slider || row.kind == RowKind::Number ||
                row.kind == RowKind::Dropdown || row.kind == RowKind::ColorChannel) {
                if (PointInRect(mouse.x, mouse.y, row.leftArrowBounds)) {
                    AdjustRowValue(row, -1);
                    return true;
                }
                if (PointInRect(mouse.x, mouse.y, row.rightArrowBounds)) {
                    AdjustRowValue(row, 1);
                    return true;
                }
            }
            // 点击日期/时间文字区域切换激活的 年月日 / 时分秒 段（无左右箭头，精确分段测距）
            // Clicking date/time text area switches active Y/M/D or H/M/S segment (no arrows, exact segment hit-test)
            // 分段宽度已含水平内边距（渲染侧 kSegPadX=6、kSepPadX=4），热区与渲染同步。
            // Segment widths include horizontal padding (render side kSegPadX=6, kSepPadX=4); hit area matches rendering.
            if ((row.kind == RowKind::Date || row.kind == RowKind::Time) &&
                PointInRect(mouse.x, mouse.y, row.controlBounds)) {
                const bool isDate = (row.kind == RowKind::Date);
                const float totalW = isDate ? 168.0f : 140.0f;
                const float startX = row.controlBounds.left + (row.controlBounds.right - row.controlBounds.left - totalW) * 0.5f;
                const float sep0 = startX + (isDate ? 58.0f : 42.0f);
                const float sep1 = sep0 + (isDate ? 52.0f : 50.0f);
                std::uint8_t seg = 0;
                if (mouse.x < sep0) {
                    seg = 0;
                } else if (mouse.x < sep1) {
                    seg = 1;
                } else {
                    seg = 2;
                }
                m_model.activeSegment = seg;
                return true;
            }
            if (row.kind == RowKind::Slider || row.kind == RowKind::ColorChannel || row.kind == RowKind::RangeSlider) {
                // 滑块轨道上下各扩大 14px 作为点击热区
                // Expand the slider track hit area by 14px above and below
                gfx::Rect hitTrack = row.sliderTrackBounds;
                hitTrack.top -= 14.0f;
                hitTrack.bottom += 14.0f;
                if (PointInRect(mouse.x, mouse.y, hitTrack)) {
                    if (row.kind == RowKind::RangeSlider) {
                        float lo = row.item.min_value;
                        float hi = row.item.max_value;
                        crimson::ParseRangeValue(row.item.current_value.str_val, lo, hi);
                        const float span = std::max(0.0001f, row.item.max_value - row.item.min_value);
                        const float trackW = std::max(1.0f, row.sliderTrackBounds.right - row.sliderTrackBounds.left);
                        const float x0 = row.sliderTrackBounds.left + ((lo - row.item.min_value) / span) * trackW;
                        const float x1 = row.sliderTrackBounds.left + ((hi - row.item.min_value) / span) * trackW;
                        m_model.draggedRangeThumb = (std::fabs(mouse.x - x0) <= std::fabs(mouse.x - x1)) ? 0u : 1u;
                        m_model.activeRangeThumb = m_model.draggedRangeThumb;
                    }
                    m_model.isDraggingSlider = true;
                    m_model.draggedRowIndex = i;
                    SetSliderFromMouseX(row, mouse.x);
                    return true;
                }
            }
            // 点击行标签区域只聚焦不改变选项值（与游戏原生行为一致）；
            // 只有点击控件区域（controlBounds）才激活控件。
            // ModHeader/Section 整行可点击（展开/进入），不受控件区域限制。
            // Clicking the row label only focuses without changing the option value (matching native game behavior);
            // only clicking the control area (controlBounds) activates the control.
            // ModHeader/Section are clickable across the entire row (expand/enter), not restricted to the control area.
            if (row.kind != RowKind::ModHeader && row.kind != RowKind::Section &&
                !PointInRect(mouse.x, mouse.y, row.controlBounds)) {
                // 点击标签区域：仅聚焦（selectedRowIndex 已在上方设置），不激活控件。
                // Clicked the label area: only focus (selectedRowIndex already set above), do not activate.
                return true;
            }
            ActivateRow(row);
            return true;
        }
    }

    if (m_model.isDraggingSlider) {
        if (mouse.leftDown && m_model.draggedRowIndex < m_model.rows.size()) {
            SetSliderFromMouseX(m_model.rows[m_model.draggedRowIndex], mouse.x);
        }
        if (mouse.leftReleased || !mouse.leftDown) EndSliderDrag();
    }

    if (m_model.isDraggingScrollbar) {
        if (mouse.leftDown) {
            const float thumbH = std::max(44.0f, m_model.scrollbarThumbBounds.bottom - m_model.scrollbarThumbBounds.top);
            const float trackSpan = std::max(1.0f, listHeight - thumbH);
            const float maxScroll = std::max(0.0f, m_model.totalContentHeight - listHeight);
            // 拖动滚动条滑块：按拖动距离占轨道比例换算目标滚动偏移
            // Dragging the scrollbar thumb: convert the drag distance into a target scroll offset proportional to the track span
            const float dy = mouse.y - m_model.scrollbarDragAnchorY;
            m_model.targetScrollOffset = std::clamp(m_model.scrollbarDragStartOffset + (dy / trackSpan) * maxScroll, 0.0f, maxScroll);
        }
        if (mouse.leftReleased || !mouse.leftDown) {
            m_model.isDraggingScrollbar = false;
        }
    }

    return true;
}

// 渲染一帧：重建模型、计算布局、处理输入、更新动画计时，最后绘制背景/页签栏/列表/详情页/提示栏/光标
// Render one frame: rebuild the model, compute layout, process input, update animation timers, then draw backdrop/tabbar/list/details/keyguides/cursor
namespace {
thread_local UiController* t_activeRenderController = nullptr;
} // namespace

UiController* UiController::ActiveRenderController() noexcept {
    return t_activeRenderController;
}

bool UiController::RenderFrame(gfx::Surface* dc, ViewportMetrics vp,
                               const std::string& currentLanguage) {
    if (!dc) return true;
    (void)FontLoader::Instance().IsReady();

    m_theme.EnsureResources(dc, m_selfModule, currentLanguage);
    if (!m_model.isClosing) PollFileBrowserIO();

#ifdef CMM_UNIT_TESTS
    const ULONGLONG nowTick = m_clockForTests ? m_clockForTests() : GetTickCount64();
#else
    const ULONGLONG nowTick = GetTickCount64();
#endif
    if (m_model.openAnimStartTick == 0) m_model.openAnimStartTick = nowTick;
    // 打开/关闭透明度动画：160ms 内三次缓出（ease-out）的整体透明度淡入/淡出
    // Open/close opacity animation: 160ms cubic ease-out full-UI fade-in / fade-out
    // [GameSeq] cd_seq_ui_logoutview_all_appear.paseq：opacity 0->1 位于 60..959 time piece（1 piece = 1/3600s，约 270ms）；
    //           cd_seq_ui_logoutview_all_disappear.paseq：整体 359 piece（约 100ms）。
    // [GameSeq] cd_seq_ui_logoutview_all_appear.paseq: opacity 0->1 over pieces 60..959 (1 piece = 1/3600 s, ~270 ms);
    //           cd_seq_ui_logoutview_all_disappear.paseq: 359 pieces in total (~100 ms).
    constexpr float kFadeInMs = 270.0f;
    constexpr float kFadeOutMs = 110.0f;
    const float frameStepMs = (m_model.fadeLastTick == 0)
        ? 0.0f
        : static_cast<float>(nowTick - m_model.fadeLastTick);
    m_model.fadeLastTick = nowTick;
    m_frameSeconds = frameStepMs / 1000.0f;
    if (m_model.isClosing) {
        m_model.fadeProgress -= frameStepMs / kFadeOutMs;
        if (m_model.fadeProgress <= 0.0f) {
            m_model.fadeProgress = 0.0f;
            m_model.isClosing = false;
            if (m_model.returnToGameFade) {
                // 直通回游戏的关闭：淡出结束后才关闭页面，淡出期间页面自身平滑淡出、不渲染列表。
                // Straight-to-game close: close the page only now; it faded out itself during the
                // fade and the mod list was never rendered in between.
                m_model.returnToGameFade = false;
                ModRegistry::Instance().CloseCustomPage();
            }
            return false;
        }
    } else {
        m_model.fadeProgress = std::min(1.0f, m_model.fadeProgress + frameStepMs / kFadeInMs);
    }
    // smoothstep 缓动：起止都平滑，避免三次缓出开头过陡造成的“闪一下”观感
    // smoothstep easing: smooth at both ends, avoiding the abrupt start of a cubic ease-out that reads as a flash
    const float fadeT = m_model.fadeProgress;
    const float openAlpha = fadeT * fadeT * (3.0f - 2.0f * fadeT);
    // [GameCSS] tabbar.css:131-142 header-focus-light：原生 11 个线性关键帧，独立于选中轨道。
    // [GameCSS] tabbar.css:131-142 header-focus-light: 11 native linear keys, independent of the selection track.
    const float tabLightPulse = NativeTabLight(static_cast<float>((nowTick-m_model.openAnimStartTick)%1500)/1500);
    // [GameCSS] itemlist.css:40,44：行焦点按原生悬停状态渲染，未定义额外呼吸动画。
    // [GameCSS] itemlist.css:40,44: row focus follows native hover state, with no additional breathing animation.
    const float focusPulse = 0.0f;

    const auto hostCfg = HostConfigStore::Instance().GetSnapshot();
    InputDevice dev = hostCfg.force_gamepad_ui ? InputDevice::Gamepad : OverlayInput::Instance().GetActiveDevice();
    const bool inputBlocked = m_dialogBlocking || ModRegistry::Instance().GetActiveDialog() != nullptr;
    MouseState mouse = inputBlocked ? MouseState{} : OverlayInput::Instance().GetMouseStateAndClearEvents();
    // [GameHTML] clickeffectpanel.html:70,73 #ClickEffect 使用点击事件位置；控件随后消费点击也不影响动画。
    // [GameHTML] clickeffectpanel.html:70,73 #ClickEffect uses the press position; later consumption by widgets does not affect animation.
    if (!m_model.isClosing && mouse.clickEffect.pending) {
        m_clickEffect.Start(mouse.clickEffect.x, mouse.clickEffect.y, mouse.clickEffect.tick);
    }
    // 屏幕坐标转换到虚拟坐标系，供布局命中测试使用
    // Convert screen coordinates into the virtual coordinate space used by layout hit-testing
    ++m_frameNumber;
    MouseState virtualMouse = mouse;
    virtualMouse.x = vp.ClientToVirtualX(mouse.x);
    virtualMouse.y = vp.ClientToVirtualY(mouse.y);
    m_frameMouse = virtualMouse;
    if (m_model.externalEditor && !m_model.externalEditor->alive) CancelTextEdit();

    // [GameCSS] itemlist.css:44,80-85 的时间动画模型：滚动按真实经过时间更新，每帧推进一次。
    // [GameCSS] itemlist.css:44,80-85 time-based animation model: update scrolling once per frame using elapsed time.
    const float scrollFactor = 1.0f - std::exp(-frameStepMs / 40.0f);
    m_model.scrollOffset += (m_model.targetScrollOffset - m_model.scrollOffset) * scrollFactor;
    m_model.fileBrowser.scrollOffset += (m_model.fileBrowser.targetScrollOffset - m_model.fileBrowser.scrollOffset) * scrollFactor;
    auto updateKeyboardViewport = [&] {
        BuildVirtualKeyboardLayout(vp);
        vp.keyboardInset = m_model.virtualKeyboard.active && m_model.isEditingText
            ? vp.viewH - m_model.virtualKeyboard.panelBounds.top : 0.0f;
    };
    updateKeyboardViewport();
    // 先重建模型并计算布局，使输入处理基于最新的行/页签包围盒
    // Rebuild the model and compute layout first so input handling uses up-to-date row/tab bounds
    const bool wasEditing = m_model.isEditingText;
    ModRegistry::Instance().EnsureCustomPageEntered();
    const auto customPage = ModRegistry::Instance().GetActiveCustomPage();
    const std::string pageKey = customPage.active ? std::to_string(customPage.flags) + "\n" + customPage.mod_id + "\n" + customPage.page_id : "";
    if (pageKey != m_customPageKey) {
        CancelTextEdit();
        m_model.savePrompt.active = m_model.confirmModal.active = m_model.fileBrowser.active = false;
        SyncHostControlsPage(customPage, currentLanguage);
        m_customPageKey = pageKey;
    }
    RebuildModel(currentLanguage);
    ComputeLayout(vp, dev, currentLanguage);

    // 记录当前显示的模组与页签：宿主诊断页只在自身可见时按秒采样占用曲线。
    // Record the displayed mod and tab so the host diagnostics page samples its usage curves only while it is visible.
    ModRegistry::Instance().SetVisibleTab(
        m_model.inDetail ? m_model.activeModId : std::string{},
        m_model.inDetail && m_model.activeTabIndex < m_model.tabs.size()
            ? m_model.tabs[m_model.activeTabIndex].tab_key : std::string{});

    bool closeRequested = false;
    bool hadActions = false;
    if (!m_model.isClosing && !inputBlocked) {
        auto actions = OverlayInput::Instance().ConsumePendingActions();
        hadActions = !actions.empty();
        // 若鼠标点击落在虚拟手柄测试面板内，注入模拟手柄事件并消费本次鼠标点击避免穿透底层 UI
        // If the mouse click hits the virtual gamepad test panel, inject simulated gamepad actions and consume the click
        if (HandleVirtualGamepadClick(virtualMouse, actions)) {
            dev = hostCfg.force_gamepad_ui ? InputDevice::Gamepad : OverlayInput::Instance().GetActiveDevice();
            virtualMouse.leftClicked = false;
            virtualMouse.rightClicked = false;
        }
        // [GameCSS] templatecommon.css:479-492 .cpp-checked 只响应按键。在搜索、切页或变更轮盘条目之前保存图标。
        // [GameCSS] templatecommon.css:479-492 .cpp-checked responds only to keys. Capture the icon before search, navigation or wheel edits.
        const bool tabAction = ProcessTabActions(actions, virtualMouse, nowTick);
        if (!tabAction && !m_model.savePrompt.active && !m_model.confirmModal.active) {
            const auto& guides = m_model.search.active ? m_model.search.actions.keyguides :
                m_model.fileBrowser.active && m_model.fileBrowser.driveMenuOpen ?
                    m_model.fileBrowser.driveActions.keyguides : m_model.keyguides;
            for (auto action : actions) {
                if (action == OverlayAction::EditPath && !m_model.fileBrowser.active)
                    action = OverlayAction::RadialAdd;
                Widgets::CaptureKeyguidePress(m_guidePress, guides, action, nowTick);
                if (action == OverlayAction::Activate && !m_model.search.active && !m_model.fileBrowser.active &&
                    !m_model.multilineModal.active && m_model.selectedRowIndex < m_model.rows.size()) {
                    const auto& row = m_model.rows[m_model.selectedRowIndex];
                    if (row.kind == RowKind::Button && !row.item.read_only) {
                        m_pressedButtonRowIndex = m_model.selectedRowIndex;
                        m_pressedButtonRowTick = nowTick;
                    }
                }
            }
        }
        if (tabAction) std::erase_if(actions, [](OverlayAction action) {
            return action != OverlayAction::ToggleOpen && action != OverlayAction::QuitGame &&
                action != OverlayAction::PrevTab && action != OverlayAction::NextTab;
        });
        ProcessHoldInputs(actions, virtualMouse, nowTick);
        if (!ProcessInputs(vp, actions, virtualMouse, currentLanguage)) {
            if (HostConfigStore::Instance().GetSnapshot().auto_save) {
                SaveAllModsSilent();
            }
            // 仅记录关闭起点，不设置 isClosing（由下一帧 Overlay::Close()→NotifyClosing() 触发）
            // Record close start tick only; isClosing is set by Overlay::Close()→NotifyClosing() on the next frame
            m_model.closeAnimStartTick = nowTick;
            closeRequested = true;
        }

        ProcessProtectedConfirmation(actions,virtualMouse,nowTick);

        // 输入可能改变了模型（选中行、页签等），重新构建并再次计算布局
        // Input may have changed the model (selection, tab, ...), so rebuild and recompute the layout again
        RebuildModel(currentLanguage);
        updateKeyboardViewport();
        ComputeLayout(vp, dev, currentLanguage);
        if (!wasEditing && m_model.isEditingText && virtualMouse.leftClicked &&
            (m_embeddedEditing || m_model.editingRowIndex < m_model.rows.size()) && !m_model.multilineModal.active) {
            const auto tr = EditingTextRect();
            if (PointInRect(virtualMouse.x, virtualMouse.y, tr)) {
                m_model.Editor().BeginSelection(HitTestTextByteOffset(m_model.Editor().text, tr, virtualMouse.x, virtualMouse.y, 0, false),
                                                std::max(1u, virtualMouse.clickCount), virtualMouse.shiftHeld);
                m_model.isDraggingTextSel = virtualMouse.leftDown;
            }
        }
    }

    const bool textOwnsFocus = m_model.isEditingText && !m_model.confirmModal.active && !m_model.savePrompt.active;
    if (!m_dialogBlocking && textOwnsFocus != OverlayInput::Instance().IsTextEditing()) {
        OverlayInput::Instance().SetTextEditing(textOwnsFocus, m_model.editingMultiline);
        m_model.imeComposition.clear(); m_model.imeCandidates = {}; m_model.imeActive = false;
    }

    // [GameCSS] itemlist.css @keyframes focus-list-item-line (0.05s: 0%->66% opacity 0->1) 选中行聚焦线淡入
    // [GameCSS] itemlist.css @keyframes focus-list-item-line (0.05s: 0%->66% opacity 0->1) selected-row focus line fades in
    if (m_model.animLastSelectedRow != m_model.selectedRowIndex) {
        m_model.animLastSelectedRow = m_model.selectedRowIndex;
        m_model.focusAnimStartTick = nowTick;
    }
    const float focusLineT = (m_model.focusAnimStartTick > 0)
        ? std::clamp(static_cast<float>(nowTick - m_model.focusAnimStartTick) / 50.0f, 0.0f, 1.0f)
        : 1.0f;
    // 在动画前 66% 的时间内把聚焦线线性淡入到不透明
    // Fade the focus line in linearly over the first 66% of the animation
    const float focusLineAlpha = std::clamp(focusLineT / 0.66f, 0.0f, 1.0f);

    std::size_t curHover = SIZE_MAX;
    if (virtualMouse.valid) {
        for (std::size_t i = 0; i < m_model.rows.size(); ++i) {
            if (m_model.rows[i].IsFocusable() && PointInRect(virtualMouse.x, virtualMouse.y, m_model.rows[i].bounds)) {
                curHover = i;
                break;
            }
        }
    }
    if (m_model.animLastHoveredRow != curHover) {
        m_model.animLastHoveredRow = curHover;
        m_model.hoverAnimStartTick = nowTick;
    }
    if (!m_model.isClosing && !inputBlocked && !m_model.isEditingText && m_model.capturingRowIndex == SIZE_MAX &&
        !m_model.savePrompt.active && !m_model.confirmModal.active && !m_model.fileBrowser.active && !m_model.search.active &&
        !ModRegistry::Instance().GetActiveCustomPage().UsesCustomCanvas() && curHover != SIZE_MAX && curHover < m_model.rows.size() &&
        m_model.rows[curHover].kind == RowKind::CustomRow && virtualMouse.moved) {
        // 鼠标在自绘行上方移动：实时向模组分发坐标与移动事件
        // Mouse moved over custom row: dispatch coordinates and move event to the mod in real time
        const auto& crRow = m_model.rows[curHover];
        const std::string tabKey = (crRow.tab_index < m_model.tabs.size()) ? m_model.tabs[crRow.tab_index].tab_key : std::string();
        CrimsonCustomInputEvent ev{};
        ev.kind = CRIMSON_INPUT_MOUSE_MOVE;
        ev.mouse_x = virtualMouse.x;
        ev.mouse_y = virtualMouse.y;
        ModRegistry::Instance().DispatchCustomRowInput(crRow.mod_id, tabKey, crRow.item.key, ev);
    }
    const float hoverAlpha = (curHover != SIZE_MAX && m_model.hoverAnimStartTick > 0)
        ? std::clamp(static_cast<float>(nowTick - m_model.hoverAnimStartTick) / 150.0f, 0.0f, 1.0f)
        : 1.0f;

    // [GameSeq] cd_seq_ui_mainmenu_subtab_header_checked.paseq：进入模组页、返回模组菜单、切换模组或子页时
    // activeTabIndex 可能同为 0，仍须重启页签切换动画（且新页面不存在上一页签栏的退出项）。
    // [GameSeq] cd_seq_ui_mainmenu_subtab_header_checked.paseq: entering a mod page, returning to the mod menu,
    // or switching mods or subpages may keep activeTabIndex == 0, so still restart the tab transition without
    // replaying an exiting tab from the previous bar.
    const std::string curModId = m_model.inDetail ? m_model.activeModId : std::string{};
    const bool tabContextChanged = m_animLastInDetail != m_model.inDetail ||
                                   m_animLastHostControlsPage != m_model.hostControlsPage ||
                                   m_animLastModId != curModId;
    if (tabContextChanged || m_model.animLastActiveTab != m_model.activeTabIndex) {
        const bool sameBarSwitch = !tabContextChanged &&
                                   m_model.animLastActiveTab != SIZE_MAX &&
                                   m_model.animLastActiveTab != m_model.activeTabIndex;
        m_tabHeaderAnimActive = sameBarSwitch;
        m_model.tabExitingIndex = sameBarSwitch ? m_model.animLastActiveTab : SIZE_MAX;
        m_model.animLastActiveTab = m_model.activeTabIndex;
        m_animLastInDetail = m_model.inDetail;
        m_animLastHostControlsPage = m_model.hostControlsPage;
        m_animLastModId = curModId;
        m_model.tabAnimStartTick = nowTick;
    }
    // [GameSeq] cd_seq_ui_mainmenu_subtab_header_checked.paseq：最后一帧 540 pieces=150ms；unchecked 为 180 pieces=50ms。
    // [GameSeq] cd_seq_ui_mainmenu_subtab_header_checked.paseq: final key at 540 pieces=150ms; unchecked uses 180 pieces=50ms.
    const float tabInProgress = (m_model.tabAnimStartTick > 0)
        ? std::clamp(static_cast<float>(nowTick - m_model.tabAnimStartTick) / 150.0f, 0.0f, 1.0f)
        : 1.0f;

    std::size_t curTabHover = SIZE_MAX;
    if (virtualMouse.valid) {
        for (std::size_t i = 0; i < m_model.tabs.size(); ++i) {
            if (PointInRect(virtualMouse.x, virtualMouse.y, m_model.tabs[i].bounds)) {
                curTabHover = i;
                break;
            }
        }
    }
    if (m_model.animLastHoveredTab != curTabHover) {
        m_model.animLastHoveredTab = curTabHover;
        m_model.tabHoverAnimStartTick = nowTick;
    }
    const float tabHoverAlpha = (curTabHover != SIZE_MAX && m_model.tabHoverAnimStartTick > 0)
        ? std::clamp(static_cast<float>(nowTick - m_model.tabHoverAnimStartTick) / 150.0f, 0.0f, 1.0f)
        : 1.0f;

    // [GameHTML] modalmessage.thtml:18 #ModalBackGroundClick：模态遮罩覆盖底栏，底层不响应悬停。
    // [GameHTML] modalmessage.thtml:18 #ModalBackGroundClick: the modal backdrop covers the footer, blocking underlying hover.
    const bool footerInteractive=!inputBlocked && !m_model.savePrompt.active && !m_model.confirmModal.active && !m_model.search.active;
    int curKgHover = -1;
    if (footerInteractive && virtualMouse.valid) {
        for (std::size_t i = 0; i < m_model.keyguides.size(); ++i) {
            if (Widgets::HitTestKeyguide(m_model.keyguides[i],virtualMouse.x,virtualMouse.y)) {
                curKgHover = static_cast<int>(i);
                break;
            }
        }
    }
    const float keyguideHoverAlpha=Widgets::UpdateKeyguideHighlight(curKgHover,nowTick,m_model.animLastHoveredKeyguide,m_model.keyguideHoverAnimTick);

    // [GameSeq] cd_seq_ui_modalmessage_appear.paseq (_opacity 0 -> 1)：按独立位掩码追踪每个弹窗的淡入动画，避免多弹窗叠加关闭时底层弹窗重新淡入闪烁
    // [GameSeq] cd_seq_ui_modalmessage_appear.paseq (_opacity 0 -> 1): track each modal via independent bitmask so closing a top modal never re-fades/flickers underlying modals
    std::uint32_t modalMask = 0;
    if (m_model.savePrompt.active) modalMask |= (1u << 1);
    if (m_model.confirmModal.active) modalMask |= (1u << 2);
    if (m_model.search.active) modalMask |= (1u << 3);
    if (m_model.multilineModal.active && m_model.isEditingText) modalMask |= (1u << 4);
    if (m_model.fileBrowser.active) modalMask |= (1u << 5);
    if (m_model.fileBrowser.active && m_model.fileBrowser.driveMenuOpen) modalMask |= (1u << 6);

    for (int id = 1; id <= 6; ++id) {
        const std::uint32_t bit = (1u << id);
        if ((modalMask & bit) || (m_modalExits[id].model && ModalOpacity(nowTick,m_modalExits[id].started,true)==0)) m_modalExits[id]={};
        if ((modalMask & bit) && !(m_model.animModalPrevMask & bit)) {
            m_model.animModalStartTicks[id] = nowTick;
        } else if (!(modalMask & bit)) {
            m_model.animModalStartTicks[id] = 0;
        }
    }
    m_model.animModalPrevMask = modalMask;

    auto getModalAlpha = [&](int id) -> float {
        const auto& exit=m_modalExits[id];
        if (exit.model) return ModalOpacity(nowTick,exit.started,true,exit.initialAlpha);
        const ULONGLONG st = (id >= 1 && id <= 6) ? m_model.animModalStartTicks[id] : 0;
        if (st == 0) return 1.0f;
        // [GameSeq] cd_seq_ui_modalmessage_appear.paseq ModalMessageWrap _opacity：0→1@600，默认线性，每秒 3600 time pieces。
        // [GameSeq] cd_seq_ui_modalmessage_appear.paseq ModalMessageWrap _opacity: 0→1 at 600, default linear, 3600 time pieces per second.
        return ModalOpacity(nowTick,st,false);
    };

    int curModalId = 0;
    int curModalBtn = -1;
    if (m_model.savePrompt.active) {
        curModalId = 1;
        curModalBtn = Widgets::ModalKeyguideHighlightIndex(m_model.savePrompt,virtualMouse);
    } else if (m_model.confirmModal.active) {
        curModalId = 2;
        curModalBtn = Widgets::ModalKeyguideHighlightIndex(m_model.confirmModal,virtualMouse);
    } else if (m_model.multilineModal.active && m_model.isEditingText) {
        curModalId = 4;
        if (virtualMouse.valid) {
            if (PointInRect(virtualMouse.x, virtualMouse.y, m_model.multilineModal.confirmBtnBounds)) curModalBtn = 0;
            else if (PointInRect(virtualMouse.x, virtualMouse.y, m_model.multilineModal.cancelBtnBounds)) curModalBtn = 1;
        }
    } else if (m_model.search.active) {
        curModalId = 3;
        for (std::size_t i=0;i<m_model.search.actions.keyguides.size();++i)
            if (virtualMouse.valid && Widgets::HitTestKeyguide(m_model.search.actions.keyguides[i],virtualMouse.x,virtualMouse.y)) curModalBtn=static_cast<int>(i);
    } else if (m_model.fileBrowser.active && m_model.fileBrowser.driveMenuOpen) {
        curModalId = 6;
        for (std::size_t i = 0; i < m_model.fileBrowser.driveActions.keyguides.size(); ++i)
            if (virtualMouse.valid && Widgets::HitTestKeyguide(m_model.fileBrowser.driveActions.keyguides[i], virtualMouse.x, virtualMouse.y)) curModalBtn = static_cast<int>(i);
    } else if (m_model.fileBrowser.active) {
        curModalId = 5;
        if (virtualMouse.valid) {
            if (PointInRect(virtualMouse.x, virtualMouse.y, m_model.fileBrowser.confirmBtnBounds)) curModalBtn = 0;
            else if (PointInRect(virtualMouse.x, virtualMouse.y, m_model.fileBrowser.cancelBtnBounds)) curModalBtn = 1;
        }
    }
    const float modalAlpha = (curModalId != 0) ? getModalAlpha(curModalId) : 1.0f;

    // [GameCSS] keyguide.css:317,327-329：所有弹窗共用目标切换与 150ms 展开，空白区域不触发。
    // [GameCSS] keyguide.css:317,327-329: all modals share target transitions and a 150ms reveal; empty space never triggers it.
    const int modalBtnKey = curModalBtn<0 ? -1 : (curModalId<<4)|curModalBtn;
    const float modalBtnAlpha=Widgets::UpdateKeyguideHighlight(modalBtnKey,nowTick,m_model.animLastModalBtn,m_model.modalBtnAnimTick);

    bool modalFading = false;
    for (const auto& exit : m_modalExits) modalFading = modalFading || exit.model != nullptr;
    UpdateRowTooltip(vp, dev, virtualMouse, hadActions,
        inputBlocked || closeRequested || modalFading ||
        (ModRegistry::Instance().GetActiveCustomPage().UsesCustomCanvas() && !m_model.menuAboveCustomPage), nowTick);

    RenderContext ctx{};
    ctx.dc = dc;
    ctx.theme = &m_theme;
    ctx.model = &m_model;
    ctx.viewport = vp;
    ctx.device = dev;
    ctx.langCode = currentLanguage;
    ctx.mouseX = virtualMouse.x;
    ctx.mouseY = virtualMouse.y;
    ctx.mouseValid = virtualMouse.valid;
    ctx.forceShowCursor = hostCfg.force_gamepad_ui || hostCfg.virtual_gamepad_overlay;
    ctx.openAlpha = openAlpha;
    ctx.frameTick = nowTick;
    ctx.clickEffect = &m_clickEffect;
    ctx.focusPulse = focusPulse;
    ctx.focusLineAlpha = focusLineAlpha;
    ctx.hoverAlpha = hoverAlpha;
    ctx.tabInProgress = m_tabHeaderAnimActive ? tabInProgress : 1.0f;
    ctx.tabHoverAlpha = tabHoverAlpha;
    ctx.tabLightPulse = tabLightPulse;
    ctx.keyguideHoverAlpha = keyguideHoverAlpha;
    ctx.modalAlpha = modalAlpha;
    ctx.modalBtnAlpha = modalBtnAlpha;
    ctx.keyguidesInteractive = !inputBlocked;
    ctx.pressedButtonRowIndex = m_pressedButtonRowIndex;
    ctx.pressedButtonRowTick = m_pressedButtonRowTick;

    m_currentContext = &ctx;
    dc->SetTransform(gfx::Matrix{});
    Widgets::RenderBackdrop(ctx, vp.renderW, vp.renderH);

    // 纯透明度淡入淡出，不做上下平移动画
    // Pure opacity fade in/out, no vertical slide animation
    const bool useFadeLayer = (openAlpha < 0.999f);
    if (useFadeLayer) {
        // 图层只承载整体不透明度；内容范围由绘制目标自行裁剪。
        // The layer carries only the overall opacity; the drawing target handles the content bounds.
        dc->PushLayer(openAlpha);
    }

    dc->SetTransform(gfx::Matrix::Scale(vp.scale, vp.scale) *
                     gfx::Matrix::Translation(vp.originX, vp.originY));
    // 轻量级图层淡入辅助：仅在 alpha < 0.999 时压入透明度图层，静止帧零开销
    // Lightweight opacity-layer helper: pushes an opacity layer only while alpha < 0.999 (zero cost once settled)
    auto renderWithFade = [&](float alpha, auto&& drawFn, gfx::Rect bounds = {}) {
        (void)bounds;
        if (alpha < 0.999f) {
            // 内容范围由绘制目标裁剪，这里只需不透明度；bound 参数保留既有调用形状。
            // The drawing target clips the content, so only the opacity is needed; the bounds parameter keeps
            // the existing call shape.
            dc->PushLayer(alpha);
            drawFn();
            dc->PopLayer();
        } else {
            drawFn();
        }
    };

    auto modalContext = [&](int id) {
        RenderContext modal = ctx;
        if (m_modalExits[id].model) {
            modal.model=m_modalExits[id].model.get();
            modal.frozen=true;
            modal.frameTick=m_modalExits[id].started;
            const auto& exit=m_modalExits[id];
            modal.mouseValid=exit.mouse.valid;
            modal.mouseX=exit.mouse.x;modal.mouseY=exit.mouse.y;
            modal.modalBtnAlpha=exit.buttonAlpha;
        }
        if (id != curModalId && !modal.frozen) {
            modal.mouseValid=false;modal.mouseX=modal.mouseY=-100000.0f;
            modal.keyguidesInteractive=false;
        }
        return modal;
    };
    // [GameHTML] modalmessage.thtml:18：底层页面与提示栏共享遮挡状态，弹窗关闭后再恢复悬停。
    // [GameHTML] modalmessage.thtml:18: underlying pages and guides share occlusion state, restoring hover after the modal closes.
    auto baseContext=ctx;
    baseContext.keyguidesInteractive=footerInteractive && !(m_model.multilineModal.active && m_model.isEditingText) &&
        !m_model.fileBrowser.driveMenuOpen && !m_modalExits[6].model;
    if (!baseContext.keyguidesInteractive) { baseContext.mouseValid=false;baseContext.mouseX=baseContext.mouseY=-100000.0f; }
    // [GameHTML] keyguide.thtml:49-63：编辑中的底栏提示属于当前编辑器，仍保留自己的悬停与输入。
    // [GameHTML] keyguide.thtml:49-63: editing footer guides belong to the active editor and retain their own hover and input.
    auto footerContext=ctx;
    footerContext.keyguidesInteractive=footerInteractive;
    m_embeddedControls.staging_controls.clear();
    m_embeddedControls.staging_keyguides.clear();
    m_embeddedControls.staging_scrollbars.clear();
    m_embeddedControls.staging_tabbars.clear();
    m_embeddedControls.staging_sections.clear();
    m_embeddedControls.scroll_clip_depth = 0;
    m_activeRenderContext = &baseContext;
    struct RenderContextGuard {
        const RenderContext*& slot;
        UiController*& activeCtrlSlot;
        UiController* prevCtrl;
        EmbeddedControlSession& session;
        gfx::Surface* dc;
        ~RenderContextGuard() {
            while (session.scroll_clip_depth > 0 && dc) {
                dc->PopAxisAlignedClip();
                --session.scroll_clip_depth;
            }
            slot = nullptr;
            activeCtrlSlot = prevCtrl;
            session.active_controls.swap(session.staging_controls);
            session.staging_controls.clear();
            session.active_keyguides.swap(session.staging_keyguides);
            session.staging_keyguides.clear();
            session.active_scrollbars.swap(session.staging_scrollbars);
            session.staging_scrollbars.clear();
            session.active_tabbars.swap(session.staging_tabbars);
            session.staging_tabbars.clear();
            session.active_sections.swap(session.staging_sections);
            session.staging_sections.clear();
        }
    };
    UiController* prevRenderCtrl = t_activeRenderController;
    t_activeRenderController = this;
    RenderContextGuard renderGuard{m_activeRenderContext, t_activeRenderController, prevRenderCtrl, m_embeddedControls, dc};
    const auto activeCustomPage = ModRegistry::Instance().GetActiveCustomPage();
    if (!activeCustomPage.UsesCustomCanvas()) m_model.menuAboveCustomPage = false;
    if (activeCustomPage.UsesCustomCanvas()) {
        SyncCustomTabLifecycle(std::nullopt, {}, {});
        if ((activeCustomPage.flags & CRIMSON_PAGE_NO_TABBAR) && !(activeCustomPage.flags & CRIMSON_PAGE_FULLSCREEN) &&
            !m_model.menuAboveCustomPage) {
            Widgets::RenderChromeAndTabbar(baseContext);
        }
        // 第三层页面处于激活状态：先渲染自绘页面；若按下 F5 呼出宿主菜单，则继续在上方绘制宿主菜单。
        // Third-level page is active: render it first; when F5 raises the host menu, render the host menu above it.
        Widgets::RenderCustomPage(baseContext);
        if (!m_model.menuAboveCustomPage && !(activeCustomPage.flags & CRIMSON_PAGE_PREVIEW)) {
            Widgets::RenderKeyguideBar(footerContext);
        }
    }
    if (!activeCustomPage.UsesCustomCanvas() || m_model.menuAboveCustomPage) {
        if (activeCustomPage.UsesCustomCanvas() && m_model.menuAboveCustomPage) {
            // 第三层页面之上呼出宿主菜单时补绘暗色遮罩背景，避免菜单文字直接浮在模组画面上。
            // Draw the host backdrop above the third-level page when F5 raises the host menu so menu text stays legible.
            dc->SetTransform(gfx::Matrix{});
            Widgets::RenderBackdrop(ctx, vp.renderW, vp.renderH);
            dc->SetTransform(gfx::Matrix::Scale(vp.scale, vp.scale) *
                             gfx::Matrix::Translation(vp.originX, vp.originY));
        }
        if (m_model.fileBrowser.active) {
            SyncCustomTabLifecycle(std::nullopt, {}, {});
            // 全屏原生风格文件浏览器页面：直接替换设置列表，保持与游戏设置页一致的全屏两栏视觉
            // Full-screen native file browser page: replaces the settings list with matching full-screen two-column layout
            renderWithFade(getModalAlpha(5), [&] { Widgets::RenderFileBrowserModal(baseContext); });
            // [GameHTML] settingsview.html:196 #KeyMapKeyGuide：底栏显示非重复的导航与搜索操作。
            // [GameHTML] settingsview.html:196 #KeyMapKeyGuide: the footer displays navigation and search actions without duplicates.
            Widgets::RenderKeyguideBar(footerContext);
        } else if (const auto customTab = ActiveCustomTabBinding()) {
            const std::string tabKey = m_model.tabs[m_model.activeTabIndex].tab_key;
            SyncCustomTabLifecycle(customTab, m_model.activeModId, tabKey);
            Widgets::RenderChromeAndTabbar(baseContext);
            const float tabListAlpha = 0.35f + 0.65f * (1.0f - (1.0f - tabInProgress) * (1.0f - tabInProgress));
            renderWithFade(tabListAlpha, [&] {
                Widgets::RenderCustomTab(baseContext, *customTab);
            });
            Widgets::RenderKeyguideBar(footerContext);
        } else {
            SyncCustomTabLifecycle(std::nullopt, {}, {});
            Widgets::RenderChromeAndTabbar(baseContext);
            const float tabListAlpha = 0.35f + 0.65f * (1.0f - (1.0f - tabInProgress) * (1.0f - tabInProgress));
            renderWithFade(tabListAlpha, [&] {
                Widgets::RenderSettingList(baseContext);
                Widgets::RenderDetailsPanel(baseContext);
            });
            Widgets::RenderKeyguideBar(footerContext);
        }
    }
    // 提示位于页面与底栏之上、所有弹窗之下；弹窗打开时状态机已将其隐藏。
    // Tooltips sit above the page and footer and below every modal; the state machine hides them while a modal is open.
    if (m_model.tooltip.Visible()) Widgets::RenderRowTooltip(ctx);

    if (m_modalExits[5].model) renderWithFade(getModalAlpha(5), [&] {
        auto modal=modalContext(5);
        Widgets::RenderFileBrowserModal(modal);
        Widgets::RenderKeyguideBar(modal);
    });
    float dimAlpha = 0.0f;
    for (int id : {1, 2, 3, 4, 6}) if ((modalMask & (1u << id)) || m_modalExits[id].model) dimAlpha = std::max(dimAlpha, getModalAlpha(id));
    if (dimAlpha > 0) Widgets::RenderModalBackdrop(ctx, dimAlpha);
    // [GameHTML] modalmessage.thtml:18-26：盘符作为独立模态层共享搜索遮罩和原生淡入淡出。
    // [GameHTML] modalmessage.thtml:18-26: drives share the search backdrop and native fades as a separate modal layer.
    if ((m_model.fileBrowser.active && m_model.fileBrowser.driveMenuOpen) || m_modalExits[6].model) {
        const auto modal = modalContext(6);
        renderWithFade(getModalAlpha(6), [&] { Widgets::RenderDriveModal(modal); }, modal.model->fileBrowser.driveMenuBounds);
    }
    // 若居中搜索弹窗激活，绘制在主内容之上（虚拟键盘与 IME 候选窗之下）
    // If the centered search modal is active, draw it above main content (below virtual keyboard and IME popup)
    if (m_model.search.active || m_modalExits[3].model) {
        const auto modal=modalContext(3);
        renderWithFade(getModalAlpha(3), [&] { Widgets::RenderSearchBar(modal); }, modal.model->search.panelBounds);
    }

    // 若多行文本编辑模态框激活，绘制在主内容之上（虚拟键盘与 IME 候选窗之下）
    // If the multiline text editor modal is active, draw it above main content (below virtual keyboard and IME popup)
    if ((m_model.multilineModal.active && m_model.isEditingText) || m_modalExits[4].model) {
        const auto modal=modalContext(4);
        renderWithFade(getModalAlpha(4), [&] { Widgets::RenderMultilineEditModal(modal); }, modal.model->multilineModal.panelBounds);
    }

    // 若通用确认弹窗激活，绘制在文件浏览器之上
    // If the generic confirm modal is active, draw it above the file browser
    if (m_model.confirmModal.active || m_modalExits[2].model) {
        const auto modal=modalContext(2);
        renderWithFade(getModalAlpha(2), [&] { Widgets::RenderConfirmModal(modal); }, modal.model->confirmModal.panelBounds);
    }

    // 若手柄虚拟键盘激活，在底部按键提示栏之上绘制虚拟键盘面板
    // If the gamepad virtual keyboard is active, render it above the main content
    if (m_model.virtualKeyboard.active && m_model.isEditingText && !m_model.confirmModal.active && !m_model.savePrompt.active) {
        Widgets::RenderVirtualKeyboard(ctx);
    }

    // 绘制游戏原生风格的 TSF/IMM32 输入法候选词弹窗（顶层遮罩弹窗激活时隐藏，避免互相闪烁）
    // Render the game-native TSF/IMM32 IME candidate popup (suppressed while a blocking top modal is active to prevent flicker)
    if (m_model.isEditingText &&
        !m_model.savePrompt.active && !m_model.confirmModal.active) {
        Widgets::RenderImeCandidatePopup(ctx);
    }

    // 若保存提示弹窗激活，在最顶层绘制模态框
    // If the save prompt modal is active, render it on the topmost layer
    if (m_model.savePrompt.active || m_modalExits[1].model) {
        const auto modal=modalContext(1);
        renderWithFade(getModalAlpha(1), [&] { Widgets::RenderSavePromptModal(modal); }, modal.model->savePrompt.panelBounds);
    }

    // 若虚拟手柄测试面板激活，始终绘制在最顶层（光标之下）以便随时测试弹窗与虚拟键盘
    // If the virtual gamepad test panel is active, render it on top (below the cursor) so modals and virtual keyboard can be tested
    if (m_model.virtualGamepad.active) {
        Widgets::RenderVirtualGamepad(ctx);
    }

    // [GameHTML] clickeffectpanel.html:69-73 的独立点击层覆盖控件；gamecursorscreenwidget.css:1 的 z-index:100 光标最后绘制。
    // [GameHTML] clickeffectpanel.html:69-73 places clicks above controls; gamecursorscreenwidget.css:1 z-index:100 keeps the cursor last.
    Widgets::RenderKeyguidePress(ctx, m_guidePress);
    Widgets::RenderMouseClickEffect(ctx);
    if (!inputBlocked) Widgets::RenderCursor(ctx);

    if (m_model.externalEditor && (!m_model.externalEditor->alive || m_model.externalEditor->lastDrawFrame != m_frameNumber)) CancelTextEdit();
    m_currentContext = nullptr;
    if (useFadeLayer) {
        dc->SetTransform(gfx::Matrix{});
        dc->PopLayer();
    }
    return !closeRequested;
}

// 鼠标停留在带提示的行上时按指针定位；键盘或手柄移动焦点后按焦点行定位。滚动、输入、弹窗与关闭会隐藏提示并重新计时。
// Pointer rests anchor tooltips at the cursor; keyboard or gamepad focus anchors them to the focused row. Scrolling, input, modals and closing hide them and restart the delay.
void UiController::UpdateRowTooltip(const ViewportMetrics& vp, InputDevice dev, const MouseState& mouse,
                                    bool keyInput, bool blocked, ULONGLONG now) {
    auto& tip = m_model.tooltip;
    if (dev == InputDevice::Gamepad || keyInput) m_model.tooltipPointerMode = false;
    else if (mouse.valid && mouse.moved) m_model.tooltipPointerMode = true;
    const bool pointer = m_model.tooltipPointerMode;
    const bool scrolling = std::fabs(m_model.targetScrollOffset - m_model.scrollOffset) > 0.5f ||
        std::fabs(m_model.targetScrollOffset - m_model.tooltipLastScrollTarget) > 0.5f;
    m_model.tooltipLastScrollTarget = m_model.targetScrollOffset;
    const bool interrupted = keyInput || scrolling || mouse.leftClicked || mouse.rightClicked ||
        std::fabs(mouse.wheelDelta) > 0.01f;
    blocked = blocked || m_model.isClosing || !m_model.inDetail || m_model.isEditingText ||
        m_model.capturingRowIndex != SIZE_MAX || m_model.savePrompt.active || m_model.confirmModal.active ||
        m_model.fileBrowser.active || m_model.search.active || m_model.multilineModal.active ||
        m_model.isDraggingSlider || m_model.isDraggingScrollbar;
    RowTooltip::Target target;
    if (!blocked) {
        const float listTop = vp.ListTop(), listBottom = vp.ListBottom();
        std::size_t index = SIZE_MAX;
        if (pointer) {
            if (mouse.valid && mouse.y >= listTop && mouse.y <= listBottom)
                for (std::size_t i = 0; i < m_model.rows.size(); ++i)
                    if (m_model.rows[i].IsFocusable() && PointInRect(mouse.x, mouse.y, m_model.rows[i].bounds)) { index = i; break; }
        } else {
            index = m_model.selectedRowIndex;
        }
        if (index < m_model.rows.size()) {
            const auto& row = m_model.rows[index];
            // 生成的子行沿用父项数据，只在父项自身的行上显示提示。
            // Generated child rows copy their parent's data; show the tooltip only on the parent's own row.
            const bool ownRow = row.kind != RowKind::Section && row.kind != RowKind::ModHeader &&
                row.kind != RowKind::MultiSelectOption && row.kind != RowKind::ColorChannel && row.kind != RowKind::ColorHex;
            if (ownRow && !row.item.tooltip.empty() && row.bounds.bottom > listTop && row.bounds.top < listBottom) {
                const std::string tabKey = row.tab_index < m_model.tabs.size() ? m_model.tabs[row.tab_index].tab_key : std::string();
                target.identity = row.mod_id + "\n" + tabKey + "\n" + row.item.key + (pointer ? "\nP" : "\nF");
                target.rowIndex = index;
                target.pointer = pointer;
                target.x = mouse.x;
                target.y = mouse.y;
            }
        }
    }
    tip.Update(target, interrupted, pointer && mouse.moved, now);
}

// [GameCSS] cdcommon.css:86-92 .builtin_editbox；cdcommon_font.css:9 Basefont：外部调用使用同一编辑器，允许覆盖字体及外观。
// [GameCSS] cdcommon.css:86-92 .builtin_editbox; cdcommon_font.css:9 Basefont: external callers share the editor and may override font and appearance.
std::uint32_t UiController::DrawExternalTextEditor(const std::shared_ptr<ExternalTextEditor>& field, gfx::Surface* dc,
                                                  const gfx::Rect& bounds, const CrimsonTextEditorStyle* style) {
    if (!m_currentContext || m_currentContext->dc != dc || !field->alive) return 0;
    const auto& base = *m_currentContext;
    field->lastDrawFrame = m_frameNumber;
    field->bounds = bounds;
    if (style) {
        field->style = *style;
        field->fontFamily = style->font_family ? style->font_family : L"";
        field->style.font_family = nullptr;
    }
    const float padding = std::max(0.0f, field->style.padding);
    field->textBounds = {bounds.left + padding, bounds.top + padding, bounds.right - padding - 14.0f, bounds.bottom - padding};
    const auto family = field->fontFamily.empty() ? FontLoader::Instance().ResolveFontFamilyForLanguage(base.langCode) : field->fontFamily;
    const float baseFontSize = field->style.font_size > 0 ? field->style.font_size : 24.0f;
    const float fontSize = (std::max)(baseFontSize, static_cast<float>(GetEffectiveMinFontSize()));
    if (!field->format || field->resolvedFamily != family || field->resolvedFontSize != fontSize) {
        field->format.Reset();
        // 文本样式不再绑定字体族：字体面由语言字体栈逐字选择，族名只作为重建判据保留。
        // Text styles no longer bind a family: the language font stack picks faces per glyph, and the family
        // name only remains the rebuild key.
        gfx::TextFormatHolder created = gfx::CreateTextFormat();
        if (!created) return 0;
        created->SetFontSize(fontSize);
        created->SetTextAlignment(gfx::TextAlign::Leading);
        created->SetWordWrapping(field->multiline ? gfx::TextWrap::Wrap : gfx::TextWrap::None);
        created->SetParagraphAlignment(field->multiline ? gfx::ParagraphAlign::Near : gfx::ParagraphAlign::Center);
        created->SetFonts(FontStackCache::Instance().Get(base.langCode));
        field->format.Attach(created.release());
        field->resolvedFamily = family; field->resolvedFontSize = fontSize;
    }
    if ((field->requestFocus || (m_frameMouse.leftClicked && PointInRect(base.mouseX, base.mouseY, bounds))) &&
        !m_dialogBlocking && !ModRegistry::Instance().GetActiveDialog() &&
        !m_model.confirmModal.active && !m_model.savePrompt.active && !m_model.search.active && !m_model.multilineModal.active && !m_model.isClosing) {
        field->requestFocus = false;
        if (m_model.externalEditor != field) {
            CommitTextEdit();
            m_model.externalEditor = field;
            field->original = field->editor.text;
            m_model.isEditingText = true;
            m_model.editingMultiline = field->multiline;
            m_model.editingNumeric = m_model.editingIsHexColor = false;
            m_model.editingRowIndex = SIZE_MAX;
            m_model.virtualKeyboard.active = base.device == InputDevice::Gamepad || HostConfigStore::Instance().GetSnapshot().force_virtual_keyboard;
            OverlayInput::Instance().SetTextEditing(true, field->multiline);
            if (m_frameMouse.leftClicked) {
                field->editor.BeginSelection(HitTestTextByteOffset(field->editor.text, field->textBounds, base.mouseX, base.mouseY, field->scroll.y, field->multiline),
                                             std::max(1u, m_frameMouse.clickCount), m_frameMouse.shiftHeld);
                m_model.isDraggingTextSel = m_frameMouse.leftDown;
            }
        }
    }
    const bool focused = m_model.externalEditor == field;
    UiModel inactive;
    inactive.externalEditor = field;
    RenderContext ctx = base;
    if (!focused) ctx.model = &inactive;
    ctx.editStyle = &field->style;
    ctx.editFormat = field->format.Get();
    Widgets::RenderExternalTextEditor(ctx, *field);
    if (field->editor.text != field->reportedText) field->result |= CRIMSON_EDITOR_CHANGED;
    field->reportedText = field->editor.text;
    const auto result = field->result | (focused ? CRIMSON_EDITOR_FOCUSED : 0);
    field->result = 0;
    return result;
}

std::optional<RegisteredCustomPageBinding> UiController::ActiveCustomTabBinding() const {
    if (!m_model.inDetail || m_model.activeModId.empty() || m_model.activeTabIndex >= m_model.tabs.size()) {
        return std::nullopt;
    }
    if (ModRegistry::Instance().GetActiveCustomPage().active) {
        return std::nullopt;
    }
    return ModRegistry::Instance().GetTabCustomPage(m_model.activeModId, m_model.tabs[m_model.activeTabIndex].tab_key);
}

void UiController::SyncCustomTabLifecycle(const std::optional<RegisteredCustomPageBinding>& current,
                                          const std::string& modId, const std::string& tabKey) {
    const bool same = current.has_value() && m_activeCustomTabEntered &&
                      m_activeCustomTabBinding.callbacksGate == current->callbacksGate &&
                      m_activeCustomTabModId == modId && m_activeCustomTabKey == tabKey;
    if (same) return;

    if (m_activeCustomTabEntered) {
        if (m_activeCustomTabBinding.callbacks.on_exit) {
            m_activeCustomTabBinding.Exit();
        }
        m_activeCustomTabEntered = false;
        m_activeCustomTabModId.clear();
        m_activeCustomTabKey.clear();
        m_activeCustomTabBinding = {};
    }

    if (current.has_value()) {
        m_activeCustomTabModId = modId;
        m_activeCustomTabKey = tabKey;
        m_activeCustomTabBinding = *current;
        m_activeCustomTabEntered = true;
        if (m_activeCustomTabBinding.callbacks.on_enter) {
            m_activeCustomTabBinding.Enter();
        }
    }
}

namespace {
RowKind MapControlTypeToRowKind(CrimsonControlType type) noexcept {
    switch (type) {
        case CRIMSON_CONTROL_TOGGLE:         return RowKind::Toggle;
        case CRIMSON_CONTROL_SLIDER:         return RowKind::Slider;
        case CRIMSON_CONTROL_DROPDOWN:       return RowKind::Dropdown;
        case CRIMSON_CONTROL_KEYBIND:        return RowKind::Keybind;
        case CRIMSON_CONTROL_BUTTON:         return RowKind::Button;
        case CRIMSON_CONTROL_TEXT:
        case CRIMSON_CONTROL_MULTILINE_TEXT: return RowKind::Text;
        case CRIMSON_CONTROL_COLOR:
        case CRIMSON_CONTROL_COLOR_RGB:      return RowKind::ColorHeader;
        case CRIMSON_CONTROL_LONG_TEXT:      return RowKind::LongText;
        case CRIMSON_CONTROL_ENUM_BUTTON:    return RowKind::EnumButton;
        case CRIMSON_CONTROL_NUMBER:         return RowKind::Number;
        case CRIMSON_CONTROL_DATE:           return RowKind::Date;
        case CRIMSON_CONTROL_TIME:           return RowKind::Time;
        case CRIMSON_CONTROL_GAMEPAD_BIND:   return RowKind::GamepadBind;
        case CRIMSON_CONTROL_CUSTOM_ROW:     return RowKind::CustomRow;
        case CRIMSON_CONTROL_EMPTY_ROW:      return RowKind::EmptyRow;
        case CRIMSON_CONTROL_REORDER_ITEM:   return RowKind::ReorderItem;
        case CRIMSON_CONTROL_MULTI_SELECT:   return RowKind::MultiSelectHeader;
        case CRIMSON_CONTROL_RANGE_SLIDER:   return RowKind::RangeSlider;
        case CRIMSON_CONTROL_PROGRESS_BAR:   return RowKind::ProgressBar;
        case CRIMSON_CONTROL_STATUS_BADGE:   return RowKind::StatusBadge;
        case CRIMSON_CONTROL_TABLE:          return RowKind::Table;
        case CRIMSON_CONTROL_FILE_PATH:
        case CRIMSON_CONTROL_FONT:           return RowKind::FilePath;
        default:                             return RowKind::Button;
    }
}

DisplayRow BuildEmbeddedDisplayRow(const std::string& modId, const std::string& tabKey, const RegisteredItem& item,
                                   std::size_t modIndex, std::size_t tabIndex, std::size_t secIndex, std::size_t itemIndex,
                                   float left, float top, float right, float bottom,
                                   std::uint32_t drawFlags, float labelRatio) {
    DisplayRow row{};
    row.embedded = true;
    row.kind = MapControlTypeToRowKind(item.control_type);
    row.mod_id = modId;
    row.tab_key = tabKey;
    row.mod_index = modIndex;
    row.tab_index = tabIndex;
    row.sec_index = secIndex;
    row.item_index = itemIndex;
    row.item = item;
    row.title_utf8 = item.title;
    row.desc_utf8 = item.description;
    row.is_multiline_text = (item.control_type == CRIMSON_CONTROL_MULTILINE_TEXT);
    row.order_index = item.order_index;
    row.order_total = item.order_total;
    row.bounds = gfx::MakeRect(left, top, right, bottom);
    row.row_height = std::max(1.0f, bottom - top);
    LayoutRowControlBounds(row, drawFlags, labelRatio);
    return row;
}
} // namespace

std::uint32_t UiController::DrawEmbeddedControl(const char* mod_id, const char* tab_key, const char* item_key,
                                                float left, float top, float right, float bottom,
                                                const CrimsonControlDrawOptions* options) {
    if (!m_activeRenderContext || !mod_id || !*mod_id || !tab_key || !*tab_key || !item_key || !*item_key) {
        return 0u;
    }
    if (right <= left || bottom <= top) return 0u;

    std::uint32_t drawFlags = CRIMSON_CONTROL_DRAW_DEFAULT;
    float labelRatio = 0.0f;
    if (options) {
        if (options->struct_size < sizeof(uint32_t) * 2u) return 0u;
        drawFlags = options->flags;
        if (options->struct_size >= offsetof(CrimsonControlDrawOptions, label_ratio) + sizeof(options->label_ratio)) {
            labelRatio = options->label_ratio;
        }
    }

    RegisteredItem item{};
    std::size_t modIndex = 0, tabIndex = 0, secIndex = 0, itemIndex = 0;
    if (!ModRegistry::Instance().FindRegisteredItem(mod_id, tab_key, item_key, item, &modIndex, &tabIndex, &secIndex, &itemIndex)) {
        return 0u;
    }

    DisplayRow row = BuildEmbeddedDisplayRow(mod_id, tab_key, item, modIndex, tabIndex, secIndex, itemIndex,
                                             left, top, right, bottom, drawFlags, labelRatio);
    const bool visualOnly = (drawFlags & CRIMSON_CONTROL_DRAW_VISUAL_ONLY) != 0u;
    const bool hovered = !visualOnly && m_activeRenderContext->mouseValid &&
                         PointInRect(m_activeRenderContext->mouseX, m_activeRenderContext->mouseY, row.bounds);
    const bool focused = !visualOnly && m_embeddedControls.IsFocused(mod_id, tab_key, item_key);

    const bool popupOpen = focused && (
        m_model.isEditingText ||
        m_model.capturingRowIndex != SIZE_MAX ||
        m_model.fileBrowser.active ||
        m_model.confirmModal.active
    );

    const bool isEditing = focused && m_embeddedEditing && !m_model.multilineModal.active &&
                           m_embeddedEditRow.mod_id == mod_id && m_embeddedEditRow.tab_key == tab_key &&
                           m_embeddedEditRow.item.key == item_key;
    const bool isCapturing = focused && m_embeddedCapturing &&
                             m_embeddedCaptureRow.mod_id == mod_id && m_embeddedCaptureRow.tab_key == tab_key &&
                             m_embeddedCaptureRow.item.key == item_key;

    Widgets::RenderEmbeddedRow(*m_activeRenderContext, row, focused, hovered, drawFlags, isEditing, isCapturing);

    if (visualOnly) return 0u;

    m_embeddedControls.staging_controls.push_back({mod_id, tab_key, item_key, std::move(row), drawFlags, labelRatio});

    std::uint32_t state = m_embeddedControls.ConsumePendingFlags(mod_id, tab_key, item_key);
    if (hovered) state |= CRIMSON_CONTROL_STATE_HOVERED;
    if (focused) state |= CRIMSON_CONTROL_STATE_FOCUSED;
    if (popupOpen) state |= CRIMSON_CONTROL_STATE_POPUP_OPEN;
    return state;
}

std::uint32_t UiController::DrawEmbeddedScrollbar(float left, float top, float right, float bottom,
                                                  const CrimsonScrollbarDrawOptions* options, float* out_new_offset) {
    if (!m_activeRenderContext || !m_activeRenderContext->dc || !m_activeRenderContext->theme || !options) return 0u;
    if (options->struct_size < sizeof(CrimsonScrollbarDrawOptions) || right <= left || bottom <= top) return 0u;
    const float maxScroll = std::max(0.0f, options->content_height - options->viewport_height);
    float curOffset = std::clamp(options->offset, 0.0f, maxScroll);
    const bool visualOnly = (options->flags & CRIMSON_CONTROL_DRAW_VISUAL_ONLY) != 0u;
    const float areaW = right - left;
    const gfx::Rect track = (areaW > 16.0f)
        ? gfx::MakeRect(right - 13.0f, top, right, bottom)
        : gfx::MakeRect(left, top, right, bottom);

    // 绘制前先消费待处理的滚动偏移更新，避免拖动手柄或滚轮滚动时滑块位置滞后一帧闪烁
    // Apply pending scroll offset updates before drawing so thumb position never lags by one frame and flickers
    std::uint32_t state = 0u;
    if (!visualOnly) {
        for (auto it = m_embeddedControls.pending_scrollbar_updates.begin();
             it != m_embeddedControls.pending_scrollbar_updates.end(); ++it) {
            if (std::fabs(it->track.left - track.left) <= 2.0f && std::fabs(it->track.top - track.top) <= 2.0f) {
                if (it->has_pending_offset) {
                    curOffset = std::clamp(it->pending_offset, 0.0f, maxScroll);
                    state |= CRIMSON_CONTROL_STATE_CHANGED;
                }
                m_embeddedControls.pending_scrollbar_updates.erase(it);
                break;
            }
        }
    }
    if (out_new_offset) *out_new_offset = curOffset;
    if (maxScroll <= 0.01f || options->content_height <= 0.01f) return state;

    const float trackH = std::max(1.0f, track.bottom - track.top);
    const float ratio = std::clamp(options->viewport_height / options->content_height, 0.05f, 1.0f);
    const float thumbH = std::min(trackH, std::max(28.0f, trackH * ratio));
    const float thumbTop = track.top + (curOffset / maxScroll) * (trackH - thumbH);
    const gfx::Rect thumb = gfx::MakeRect(track.left + 4.0f, thumbTop, track.right - 4.0f, thumbTop + thumbH);

    const bool hovered = !visualOnly && m_activeRenderContext->mouseValid &&
                         PointInRect(m_activeRenderContext->mouseX, m_activeRenderContext->mouseY, track);
    const bool thumbHov = !visualOnly && m_activeRenderContext->mouseValid &&
                          PointInRect(m_activeRenderContext->mouseX, m_activeRenderContext->mouseY, thumb);
    const bool dragging = !visualOnly && m_embeddedControls.dragging_scrollbar_index == static_cast<int>(m_embeddedControls.staging_scrollbars.size());
    if (hovered) state |= CRIMSON_CONTROL_STATE_HOVERED;

    if (auto* brush = m_activeRenderContext->theme->BrushByColor(gfx::MakeColor(0, 0, 0, 0.03f))) {
        m_activeRenderContext->dc->FillRectangle(track, brush);
    }
    if (auto* thumbTex = OverlayAssets::Instance().GetScrollThumbBrush()) {
        const float prevOp = thumbTex->GetOpacity();
        thumbTex->SetOpacity((thumbHov || dragging) ? 0.92f : 0.62f);
        m_activeRenderContext->dc->FillRectangle(thumb, thumbTex);
        thumbTex->SetOpacity(prevOp);
    } else if (auto* fallback = m_activeRenderContext->theme->BrushByColor(
                   gfx::MakeColor(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, (thumbHov || dragging) ? 0.90f : 0.58f))) {
        m_activeRenderContext->dc->FillRectangle(thumb, fallback);
    }

    if (visualOnly) return 0u;

    const gfx::Rect area = gfx::MakeRect(left, top, right, bottom);
    m_embeddedControls.staging_scrollbars.push_back({area, track, thumb, curOffset, maxScroll, thumbH, curOffset, false});
    return state;
}

std::uint32_t UiController::DrawEmbeddedTabBar(float left, float top, float right, float bottom,
                                               const CrimsonTabBarDrawOptions* options, std::uint32_t* out_new_index) {
    if (!m_activeRenderContext || !m_activeRenderContext->dc || !m_activeRenderContext->theme || !options) return 0u;
    if (options->struct_size < sizeof(CrimsonTabBarDrawOptions) || !options->titles || options->tab_count == 0u) return 0u;
    if (right <= left || bottom <= top) return 0u;

    std::uint32_t activeIdx = std::min(options->active_index, options->tab_count - 1u);
    const bool visualOnly = (options->flags & CRIMSON_CONTROL_DRAW_VISUAL_ONLY) != 0u;
    const gfx::Rect area = gfx::MakeRect(left, top, right, bottom);

    // 绘制前先消费待处理的页签切换结果，避免切页时旧页签高亮残留一帧造成闪烁
    // Apply pending tab switch before rendering so the old active tab never lingers for one frame and flickers
    std::uint32_t state = 0u;
    if (!visualOnly) {
        for (auto it = m_embeddedControls.pending_tabbar_updates.begin();
             it != m_embeddedControls.pending_tabbar_updates.end(); ++it) {
            if (std::fabs(it->area.left - area.left) <= 2.0f && std::fabs(it->area.top - area.top) <= 2.0f) {
                if (it->has_pending_index && it->pending_index < options->tab_count) {
                    if (it->pending_index != activeIdx) state |= CRIMSON_CONTROL_STATE_CHANGED;
                    activeIdx = it->pending_index;
                }
                m_embeddedControls.pending_tabbar_updates.erase(it);
                break;
            }
        }
    }
    if (out_new_index) *out_new_index = activeIdx;

    // 匹配或创建该嵌入式页签栏的跨帧动画状态，使其切页与悬停动画与主菜单页签栏完全一致
    // Match or create per-instance animation state so switch and hover animations match the main menu tab bar
    EmbeddedControlSession::EmbeddedTabBarAnimState* anim = nullptr;
    for (auto& entry : m_embeddedControls.tabbar_anims) {
        if (std::fabs(entry.area.left - area.left) <= 4.0f && std::fabs(entry.area.top - area.top) <= 4.0f) {
            anim = &entry;
            break;
        }
    }
    if (!anim) {
        m_embeddedControls.tabbar_anims.push_back({});
        anim = &m_embeddedControls.tabbar_anims.back();
        anim->area = area;
    }
    const std::uint64_t nowTick = m_activeRenderContext->frameTick;
    if (!anim->initialized) {
        anim->initialized = true;
        anim->active_index = activeIdx;
        anim->exiting_index = SIZE_MAX;
        anim->switch_start_tick = 0;
        anim->last_tick = nowTick;
    } else if (anim->active_index != activeIdx) {
        anim->exiting_index = anim->active_index;
        anim->active_index = activeIdx;
        anim->switch_start_tick = nowTick;
    }
    const float tabInProgress = (anim->switch_start_tick > 0 && nowTick >= anim->switch_start_tick)
        ? std::clamp(static_cast<float>(nowTick - anim->switch_start_tick) / 360.0f, 0.0f, 1.0f)
        : 1.0f;
    const float dtMs = (anim->last_tick > 0 && nowTick >= anim->last_tick)
        ? std::min(100.0f, static_cast<float>(nowTick - anim->last_tick))
        : 16.0f;
    anim->last_tick = nowTick;

    // 垂直对齐到游戏原生 21px 页签高度，为底部的 9~11px 指示线与光晕留出与主菜单一致的相对坐标；高度不足 32px 时压缩文字区以保证底线不溢出 bottom
    // Vertically align to the native 21px tab height so the bottom 9-11px underline and glow match the main menu; shrink the label box when barH < 32px so the bottom border stays within bottom
    const float barH = bottom - top;
    const float tabTop = top + std::max(0.0f, (barH - (Layout::kTabbarHeight + 11.0f)) * 0.5f);
    const float tabBottom = (barH >= Layout::kTabbarHeight + 11.0f)
        ? (tabTop + Layout::kTabbarHeight)
        : std::max(tabTop + 1.0f, bottom - 11.0f);
    const bool showPadGuides = !visualOnly && m_activeRenderContext->device == InputDevice::Gamepad && options->tab_count > 1u;
    const float padGuideW = showPadGuides ? (Layout::kTabKeyguideSize + 10.0f) : 0.0f;
    const float barW = std::max(1.0f, (right - left) - padGuideW * 2.0f);
    float curX = left + padGuideW;
    std::vector<gfx::Rect> tabBounds;
    std::vector<gfx::Rect> hitBounds;
    tabBounds.reserve(options->tab_count);
    hitBounds.reserve(options->tab_count);

    std::uint32_t tabState = state;
    // [GameHTML] tabbar.thtml:13 #SubMenuTabbarWrap 窄面板放不下自然宽度时均分，保留每个页签的点击区域。
    // [GameHTML] tabbar.thtml:13 #SubMenuTabbarWrap share a narrow bar evenly to keep every tab reachable.
    const float equalWidth = barW / static_cast<float>(options->tab_count);
    const float minTabW = std::min(160.0f, equalWidth);
    float requiredWidth = 0.0f;
    std::vector<float> widths;
    widths.reserve(options->tab_count);
    for (std::uint32_t i = 0; i < options->tab_count; ++i) {
        const char* titleUtf8 = options->titles[i] ? options->titles[i] : "";
        const std::wstring wTitle = Utf8ToWide(titleUtf8);
        const float textW = m_activeRenderContext->theme->MeasureTextWidth(wTitle, m_activeRenderContext->theme->FormatTab(), Layout::kTabMaxWidth);
        widths.push_back(std::clamp(textW + 28.0f, minTabW, Layout::kTabMaxWidth));
        requiredWidth += widths.back();
    }
    bool anyHovered = false;
    for (std::uint32_t i = 0; i < options->tab_count; ++i) {
        const float tabW = requiredWidth > barW ? equalWidth : widths[i];
        const gfx::Rect tb = gfx::MakeRect(curX, tabTop, curX + tabW, tabBottom);
        // 命中与悬停区域覆盖调用方传入的完整垂直范围（含底部指示线），避免鼠标移到底线区域时悬停或点击失效
        // Cover the caller's full vertical span (including the bottom border) for hover and click hit-testing so moving onto the underline stays responsive
        const gfx::Rect hb = gfx::MakeRect(curX, top, curX + tabW, bottom);
        tabBounds.push_back(tb);
        hitBounds.push_back(hb);
        if (!visualOnly && m_activeRenderContext->mouseValid &&
            PointInRect(m_activeRenderContext->mouseX, m_activeRenderContext->mouseY, hb)) {
            tabState |= CRIMSON_CONTROL_STATE_HOVERED;
            anyHovered = true;
        }
        curX += tabW;
    }

    const float hoverStep = dtMs / 150.0f;
    anim->hover_alpha = anyHovered
        ? std::min(1.0f, anim->hover_alpha + hoverStep)
        : std::max(0.0f, anim->hover_alpha - hoverStep);

    // 仅在渲染线程调用，复用静态临时模型避免每帧在栈上构造与析构完整的 UiModel
    // Render-thread only; reuse a static scratch model to avoid per-frame UiModel construction/destruction
    static UiModel tempModel;
    tempModel.activeTabIndex = activeIdx;
    tempModel.tabExitingIndex = anim->exiting_index;
    RenderContext tctx = *m_activeRenderContext;
    tctx.model = &tempModel;
    tctx.tabInProgress = tabInProgress;
    tctx.tabHoverAlpha = anim->hover_alpha;
    if (visualOnly) {
        tctx.mouseValid = false;
        tctx.mouseX = tctx.mouseY = -100000.0f;
    }

    if (showPadGuides) {
        const float guideY = tabTop + (Layout::kTabbarHeight - Layout::kTabKeyguideSize) * 0.5f;
        const KeyIconRect lbRect = PadIconRectForBit(16);
        const KeyIconRect rbRect = PadIconRectForBit(17);
        if (lbRect.valid) {
            const gfx::Rect lbBounds = gfx::MakeRect(left, guideY, left + Layout::kTabKeyguideSize, guideY + Layout::kTabKeyguideSize);
            const bool hov = PointInRect(m_activeRenderContext->mouseX, m_activeRenderContext->mouseY, lbBounds);
            OverlayAssets::Instance().DrawAtlasRegion(tctx.dc, AtlasId::Keyguide00,
                gfx::MakeRect(lbRect.x, lbRect.y, lbRect.x + lbRect.w, lbRect.y + lbRect.h), lbBounds, hov ? 1.0f : 0.85f);
        }
        if (rbRect.valid) {
            const gfx::Rect rbBounds = gfx::MakeRect(curX + 6.0f, guideY, curX + 6.0f + Layout::kTabKeyguideSize, guideY + Layout::kTabKeyguideSize);
            const bool hov = PointInRect(m_activeRenderContext->mouseX, m_activeRenderContext->mouseY, rbBounds);
            OverlayAssets::Instance().DrawAtlasRegion(tctx.dc, AtlasId::Keyguide00,
                gfx::MakeRect(rbRect.x, rbRect.y, rbRect.x + rbRect.w, rbRect.y + rbRect.h), rbBounds, hov ? 1.0f : 0.85f);
        }
    }

    for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(tabBounds.size()); ++i) {
        TabItem tab{};
        tab.display_title = options->titles[i] ? options->titles[i] : "";
        tab.tab_index = i;
        tab.bounds = tabBounds[i];
        RenderContext itemCtx = tctx;
        if (!visualOnly && m_activeRenderContext->mouseValid &&
            PointInRect(m_activeRenderContext->mouseX, m_activeRenderContext->mouseY, hitBounds[i])) {
            itemCtx.mouseX = std::clamp(m_activeRenderContext->mouseX, tab.bounds.left + 0.5f, tab.bounds.right - 0.5f);
            itemCtx.mouseY = std::clamp(m_activeRenderContext->mouseY, tab.bounds.top + 0.5f, tab.bounds.bottom - 0.5f);
        }
        Widgets::RenderTabHeader(itemCtx, tab, i);
    }

    if (visualOnly) return 0u;

    m_embeddedControls.staging_tabbars.push_back({area, std::move(hitBounds), activeIdx, activeIdx, false});
    return tabState;
}

std::uint32_t UiController::DrawEmbeddedSectionHeader(float left, float top, float right, float bottom,
                                                      const CrimsonSectionHeaderDrawOptions* options) {
    if (!m_activeRenderContext || !m_activeRenderContext->dc || !m_activeRenderContext->theme || !options) return 0u;
    if (options->struct_size < sizeof(CrimsonSectionHeaderDrawOptions) || right <= left || bottom <= top) return 0u;

    DisplayRow row{};
    row.kind = RowKind::Section;
    row.title_utf8 = options->title ? options->title : "";
    row.collapsible = (options->flags & CRIMSON_SECTION_HEADER_COLLAPSIBLE) != 0u;
    row.expanded = (options->flags & CRIMSON_SECTION_HEADER_EXPANDED) != 0u;
    row.bounds = gfx::MakeRect(left, top, right, bottom);
    row.row_height = bottom - top;

    const bool visualOnly = (options->flags & CRIMSON_SECTION_HEADER_VISUAL_ONLY) != 0u;
    const bool focused = row.collapsible &&
                         (((options->flags & CRIMSON_SECTION_HEADER_FOCUSED) != 0u) ||
                          (!visualOnly && m_embeddedControls.IsSectionFocused(row.bounds)));
    const bool hovered = !visualOnly && row.collapsible && m_activeRenderContext->mouseValid &&
                         PointInRect(m_activeRenderContext->mouseX, m_activeRenderContext->mouseY, row.bounds);

    Widgets::RenderEmbeddedRow(*m_activeRenderContext, row, focused, hovered, CRIMSON_CONTROL_DRAW_DEFAULT, false, false);

    if (visualOnly || !row.collapsible) return 0u;

    m_embeddedControls.staging_sections.push_back({row.bounds});
    std::uint32_t state = 0u;
    if (hovered) state |= CRIMSON_CONTROL_STATE_HOVERED;
    if (focused) state |= CRIMSON_CONTROL_STATE_FOCUSED;
    for (auto it = m_embeddedControls.pending_section_activations.begin();
         it != m_embeddedControls.pending_section_activations.end(); ++it) {
        if (std::fabs(it->bounds.left - row.bounds.left) <= 2.0f && std::fabs(it->bounds.top - row.bounds.top) <= 2.0f) {
            state |= CRIMSON_CONTROL_STATE_ACTIVATED;
            m_embeddedControls.pending_section_activations.erase(it);
            break;
        }
    }
    return state;
}

bool UiController::DrawEmbeddedPanelSheet(float left, float top, float right, float bottom, float opacity) {
    if (!m_activeRenderContext || !m_activeRenderContext->dc || !m_activeRenderContext->theme || right <= left || bottom <= top) return false;
    const float clamped = (opacity > 0.0f) ? std::clamp(opacity, 0.0f, 1.0f) : 0.95f;
    const gfx::Rect rect = gfx::MakeRect(left, top, right, bottom);
    if (auto* bg = m_activeRenderContext->theme->BrushByColor(gfx::MakeColor(0x16 / 255.0f, 0x15 / 255.0f, 0x13 / 255.0f, 0.60f * clamped))) {
        m_activeRenderContext->dc->FillRectangle(rect, bg);
    }
    OverlayAssets::Instance().DrawTiled(m_activeRenderContext->dc, SpriteId::Tile_Noise_Dark, rect, 0.12f * clamped);
    m_activeRenderContext->theme->DrawHorizontalFadeLine(
        m_activeRenderContext->dc, rect.left, rect.top, rect.right - rect.left, 1.0f,
        gfx::MakeColor(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.12f * clamped));
    return true;
}

bool UiController::BeginEmbeddedScrollArea(float left, float top, float right, float bottom,
                                         const CrimsonScrollbarDrawOptions* options, float* out_new_offset) {
    if (!m_activeRenderContext || !m_activeRenderContext->dc || !options) return false;
    if (options->struct_size < sizeof(CrimsonScrollbarDrawOptions) || right <= left || bottom <= top) return false;

    const std::size_t beforeCount = m_embeddedControls.staging_scrollbars.size();
    DrawEmbeddedScrollbar(left, top, right, bottom, options, out_new_offset);
    if (m_embeddedControls.staging_scrollbars.size() > beforeCount) {
        m_embeddedControls.staging_scrollbars.back().is_scroll_area = true;
    }

    const float clipRight = (right - left > 16.0f) ? (right - 14.0f) : right;
    m_activeRenderContext->dc->PushAxisAlignedClip(gfx::MakeRect(left, top, clipRight, bottom));
    ++m_embeddedControls.scroll_clip_depth;
    return true;
}

void UiController::EndEmbeddedScrollArea() {
    if (!m_activeRenderContext || !m_activeRenderContext->dc) return;
    if (m_embeddedControls.scroll_clip_depth > 0) {
        m_activeRenderContext->dc->PopAxisAlignedClip();
        --m_embeddedControls.scroll_clip_depth;
    }
}

bool UiController::FocusEmbeddedControl(const char* mod_id, const char* tab_key, const char* item_key) {
    if (!item_key || !*item_key) {
        m_embeddedControls.ClearFocus();
        return true;
    }
    if (!mod_id || !*mod_id || !tab_key || !*tab_key) return false;
    RegisteredItem item{};
    if (!ModRegistry::Instance().FindRegisteredItem(mod_id, tab_key, item_key, item)) return false;
    m_embeddedControls.ClearFocus();
    m_embeddedControls.focused_mod_id = mod_id;
    m_embeddedControls.focused_tab_key = tab_key;
    m_embeddedControls.focused_item_key = item_key;
    return true;
}

std::uint32_t UiController::DrawEmbeddedKeyguide(float left, float top, float right, float bottom,
                                                 const CrimsonKeyguideDrawOptions* options) {
    if (!m_activeRenderContext || !m_activeRenderContext->theme || !options) return 0u;
    if (options->struct_size < offsetof(CrimsonKeyguideDrawOptions, flags) + sizeof(options->flags)) return 0u;
    if (right <= left || bottom <= top) return 0u;

    const bool pad = (m_activeRenderContext->device == InputDevice::Gamepad);
    const std::uint32_t code = pad ? options->gamepad_button : options->keyboard_vk;
    if (code == 0u) return 0u;

    KeyguideButton kg{};
    if (options->label && *options->label) {
        kg.label = Utf8ToWide(options->label);
    }
    kg.iconOnRight = (options->flags & CRIMSON_KEYGUIDE_DRAW_ICON_RIGHT) != 0u;
    const float hold = (options->struct_size >= offsetof(CrimsonKeyguideDrawOptions, hold_progress) + sizeof(options->hold_progress))
        ? options->hold_progress : 0.0f;
    kg.holding = hold > 0.0f;
    kg.holdProgress = std::clamp(hold, 0.0f, 1.0f);

    if (!Widgets::SetKeyguideIcons(kg, pad, code)) return 0u;

    const gfx::Rect area = gfx::MakeRect(left, top, right, bottom);
    Widgets::LayoutKeyguideButton(*m_activeRenderContext->theme, kg, area);
    const gfx::Rect hitBounds = Widgets::KeyguideContentBounds(kg);
    const bool visualOnly = (options->flags & CRIMSON_KEYGUIDE_DRAW_VISUAL_ONLY) != 0u;
    const bool focused = ((options->flags & CRIMSON_KEYGUIDE_DRAW_FOCUSED) != 0u) ||
                         (!visualOnly && m_embeddedControls.IsKeyguideFocused(hitBounds));

    RenderContext kctx = *m_activeRenderContext;
    kctx.keyguidesInteractive = !visualOnly;
    Widgets::RenderKeyguideButton(kctx, kg, focused);

    if (visualOnly) return 0u;

    m_embeddedControls.staging_keyguides.push_back({hitBounds, options->keyboard_vk, options->gamepad_button});

    std::uint32_t state = 0u;
    if (m_activeRenderContext->mouseValid && PointInRect(m_activeRenderContext->mouseX, m_activeRenderContext->mouseY, hitBounds)) {
        state |= CRIMSON_CONTROL_STATE_HOVERED;
    }
    if (focused) state |= CRIMSON_CONTROL_STATE_FOCUSED;
    for (auto it = m_embeddedControls.pending_keyguide_activations.begin();
         it != m_embeddedControls.pending_keyguide_activations.end(); ++it) {
        if (it->keyboard_vk == options->keyboard_vk && it->gamepad_button == options->gamepad_button &&
            std::fabs(it->bounds.left - hitBounds.left) <= 2.0f && std::fabs(it->bounds.top - hitBounds.top) <= 2.0f) {
            state |= CRIMSON_CONTROL_STATE_ACTIVATED;
            m_embeddedControls.pending_keyguide_activations.erase(it);
            break;
        }
    }
    return state;
}

void UiController::AdjustEmbeddedControlValue(DisplayRow& row, const std::string& tabKey, int direction) {
    if (row.item.read_only || direction == 0) return;
    if (row.kind == RowKind::Date || row.kind == RowKind::Time || row.kind == RowKind::RangeSlider) {
        AdjustRowValue(row, direction);
        audio::Play(CRIMSON_SOUND_DEFAULT);
        m_embeddedControls.AddPendingFlag(row.mod_id, tabKey, row.item.key, CRIMSON_CONTROL_STATE_CHANGED);
        return;
    }
    if (InteractRow(m_model, row, direction)) {
        audio::Play(CRIMSON_SOUND_DEFAULT);
        m_embeddedControls.AddPendingFlag(row.mod_id, tabKey, row.item.key, CRIMSON_CONTROL_STATE_CHANGED);
        AutoSaveActiveMod();
    }
}

void UiController::ActivateEmbeddedControl(DisplayRow& row, const std::string& tabKey) {
    if (row.item.read_only) return;
    if (row.kind == RowKind::Button) {
        audio::Play(CRIMSON_SOUND_DEFAULT);
        if (!row.item.confirm_message.empty()) {
            auto& cm = m_model.confirmModal;
            cm = {};
            cm.active = true;
            cm.purpose = ConfirmModalPurpose::ButtonAction;
            cm.title_utf8 = row.item.confirm_title.empty() ? row.title_utf8 : row.item.confirm_title;
            cm.message_utf8 = row.item.confirm_message;
            cm.yes_text_utf8 = row.item.confirm_yes_text;
            cm.no_text_utf8 = row.item.confirm_no_text;
            cm.selectedButton = 0;
            cm.mod_id = row.mod_id;
            cm.tab_key = tabKey;
            cm.item_key = row.item.key;
            cm.control_type = row.item.control_type;
            m_embeddedControls.AddPendingFlag(row.mod_id, tabKey, row.item.key, CRIMSON_CONTROL_STATE_ACTIVATED);
            return;
        }
        InteractRow(m_model, row, 0);
        m_embeddedControls.AddPendingFlag(row.mod_id, tabKey, row.item.key, CRIMSON_CONTROL_STATE_ACTIVATED);
        AutoSaveActiveMod();
        return;
    }
    if (row.kind == RowKind::Dropdown && row.item.HasOptionPicker()) {
        audio::Play(CRIMSON_SOUND_DEFAULT);
        NotifyRowActivated(m_model, row);
        OpenFileBrowserForRow(row);
        m_embeddedControls.AddPendingFlag(row.mod_id, tabKey, row.item.key, CRIMSON_CONTROL_STATE_ACTIVATED);
        return;
    }
    if (row.kind == RowKind::FilePath) {
        audio::Play(CRIMSON_SOUND_DEFAULT);
        NotifyRowActivated(m_model, row);
        OpenFileBrowserForRow(row);
        m_embeddedControls.AddPendingFlag(row.mod_id, tabKey, row.item.key, CRIMSON_CONTROL_STATE_ACTIVATED);
        return;
    }
    if (row.kind == RowKind::Keybind || row.kind == RowKind::GamepadBind) {
        audio::Play(CRIMSON_SOUND_DEFAULT);
        NotifyRowActivated(m_model, row);
        m_embeddedCapturing = true;
        m_embeddedCaptureRow = row;
        m_model.capturingRowIndex = SIZE_MAX - 1u;
        OverlayInput::Instance().StartKeybindCapture(
            row.kind == RowKind::GamepadBind ? KeybindCaptureMode::GamepadOnly : KeybindCaptureMode::KeyboardOnly,
            ModRegistry::Instance().GetBindingFilter(row.mod_id, tabKey, row.item.key));
        m_embeddedControls.AddPendingFlag(row.mod_id, tabKey, row.item.key, CRIMSON_CONTROL_STATE_ACTIVATED);
        return;
    }
    if (row.kind == RowKind::Number) {
        audio::Play(CRIMSON_SOUND_DEFAULT);
        NotifyRowActivated(m_model, row);
        m_embeddedEditing = true;
        m_embeddedEditRow = row;
        BeginTextEdit(FormatItemValueText(row.item), SIZE_MAX, false, true, false, true);
        m_embeddedControls.AddPendingFlag(row.mod_id, tabKey, row.item.key, CRIMSON_CONTROL_STATE_ACTIVATED);
        return;
    }
    if (row.kind == RowKind::Text) {
        audio::Play(CRIMSON_SOUND_DEFAULT);
        NotifyRowActivated(m_model, row);
        m_embeddedEditing = true;
        m_embeddedEditRow = row;
        m_model.multilineModal.active = row.is_multiline_text;
        m_model.multilineModal.title_utf8 = row.title_utf8;
        BeginTextEdit(row.item.current_value.str_val, SIZE_MAX, row.is_multiline_text, false, false, true);
        m_embeddedControls.AddPendingFlag(row.mod_id, tabKey, row.item.key, CRIMSON_CONTROL_STATE_ACTIVATED);
        return;
    }
    if (row.kind == RowKind::Date || row.kind == RowKind::Time) {
        audio::Play(CRIMSON_SOUND_DEFAULT);
        m_model.activeSegment = (m_model.activeSegment + 1u) % 3u;
        m_embeddedControls.AddPendingFlag(row.mod_id, tabKey, row.item.key, CRIMSON_CONTROL_STATE_ACTIVATED);
        return;
    }
    if (row.kind == RowKind::RangeSlider) {
        audio::Play(CRIMSON_SOUND_DEFAULT);
        m_model.activeRangeThumb = (m_model.activeRangeThumb == 0u) ? 1u : 0u;
        m_embeddedControls.AddPendingFlag(row.mod_id, tabKey, row.item.key, CRIMSON_CONTROL_STATE_ACTIVATED);
        return;
    }
    if (InteractRow(m_model, row, 0)) {
        audio::Play(CRIMSON_SOUND_DEFAULT);
        m_embeddedControls.AddPendingFlag(row.mod_id, tabKey, row.item.key,
                                          CRIMSON_CONTROL_STATE_ACTIVATED | CRIMSON_CONTROL_STATE_CHANGED);
        AutoSaveActiveMod();
    }
}

void UiController::SetEmbeddedSliderFromMouseX(DisplayRow& row, const std::string& tabKey, float virtualMouseX) {
    if (row.item.read_only) return;
    const float tw = row.sliderTrackBounds.right - row.sliderTrackBounds.left;
    if (tw <= 1.0f) return;
    const float ratio = std::clamp((virtualMouseX - row.sliderTrackBounds.left) / tw, 0.0f, 1.0f);
    if (row.kind == RowKind::RangeSlider) {
        const float range = row.item.max_value - row.item.min_value;
        float lo = row.item.min_value;
        float hi = row.item.max_value;
        crimson::ParseRangeValue(row.item.current_value.str_val, lo, hi);
        const float v = SnapNumericStep(row.item.min_value + ratio * range, row.item.min_value, row.item.max_value, row.item.step);
        if (m_model.activeRangeThumb == 0u) lo = std::clamp(v, row.item.min_value, hi);
        else hi = std::clamp(v, lo, row.item.max_value);
        const std::string formatted = crimson::FormatRangeValue(lo, hi, row.item.is_integer);
        if (formatted == row.item.current_value.str_val) return;
        OwnedSettingValue newVal{};
        newVal.type = CRIMSON_VALUE_STRING;
        newVal.str_val = formatted;
        audio::Play(CRIMSON_SOUND_DEFAULT);
        if (ModRegistry::Instance().ApplySettingChange(row.mod_id, tabKey, row.item.key, newVal)) {
            row.item.current_value = newVal;
            m_embeddedControls.AddPendingFlag(row.mod_id, tabKey, row.item.key, CRIMSON_CONTROL_STATE_CHANGED);
        }
        return;
    }
    if (row.kind == RowKind::Slider) {
        const float range = row.item.max_value - row.item.min_value;
        const float v = SnapNumericStep(row.item.min_value + ratio * range, row.item.min_value, row.item.max_value, row.item.step);
        auto newVal = row.item.current_value;
        if (row.item.is_integer || row.item.current_value.type == CRIMSON_VALUE_INT) {
            newVal.type = CRIMSON_VALUE_INT;
            newVal.int_val = static_cast<std::int32_t>(std::lround(v));
        } else {
            newVal.type = CRIMSON_VALUE_FLOAT;
            newVal.float_val = v;
        }
        const auto& cur = row.item.current_value;
        if (newVal.type == cur.type && ((newVal.type == CRIMSON_VALUE_INT && newVal.int_val == cur.int_val) ||
            (newVal.type == CRIMSON_VALUE_FLOAT && std::fabs(newVal.float_val - cur.float_val) <= 1e-6f))) {
            return;
        }
        audio::Play(CRIMSON_SOUND_DEFAULT);
        if (ModRegistry::Instance().ApplySettingChange(row.mod_id, tabKey, row.item.key, newVal)) {
            row.item.current_value = newVal;
            m_embeddedControls.AddPendingFlag(row.mod_id, tabKey, row.item.key, CRIMSON_CONTROL_STATE_CHANGED);
        }
    }
}

bool UiController::ProcessEmbeddedControlInputs(const std::vector<OverlayAction>& actions, const MouseState& mouse,
                                              const std::string& langCode) {
    (void)langCode;
    if (m_embeddedControls.active_controls.empty() && m_embeddedControls.active_keyguides.empty() &&
        m_embeddedControls.active_scrollbars.empty() && m_embeddedControls.active_tabbars.empty() &&
        m_embeddedControls.active_sections.empty()) return false;

    if (m_embeddedControls.dragging_scrollbar_index >= 0) {
        const int idx = m_embeddedControls.dragging_scrollbar_index;
        if (!mouse.leftDown || idx >= static_cast<int>(m_embeddedControls.active_scrollbars.size())) {
            m_embeddedControls.dragging_scrollbar_index = -1;
            return true;
        }
        if (mouse.valid) {
            auto sb = m_embeddedControls.active_scrollbars[idx];
            const float trackH = std::max(1.0f, sb.track.bottom - sb.track.top - sb.thumb_h);
            const float newThumbTop = std::clamp(mouse.y - m_embeddedControls.dragging_scrollbar_grab_y, sb.track.top, sb.track.top + trackH);
            sb.pending_offset = ((newThumbTop - sb.track.top) / trackH) * sb.max_scroll;
            sb.has_pending_offset = true;
            m_embeddedControls.pending_scrollbar_updates.push_back(sb);
        }
        return true;
    }

    if (mouse.valid && std::fabs(mouse.wheelDelta) > 0.01f) {
        for (auto sb : m_embeddedControls.active_scrollbars) {
            if (PointInRect(mouse.x, mouse.y, sb.area)) {
                sb.pending_offset = std::clamp(sb.offset - mouse.wheelDelta * 56.0f, 0.0f, sb.max_scroll);
                sb.has_pending_offset = true;
                m_embeddedControls.pending_scrollbar_updates.push_back(sb);
                return true;
            }
        }
    }

    if (mouse.valid && mouse.leftClicked) {
        for (std::size_t i = 0; i < m_embeddedControls.active_scrollbars.size(); ++i) {
            auto sb = m_embeddedControls.active_scrollbars[i];
            if (!PointInRect(mouse.x, mouse.y, sb.track)) continue;
            if (PointInRect(mouse.x, mouse.y, sb.thumb)) {
                m_embeddedControls.dragging_scrollbar_index = static_cast<int>(i);
                m_embeddedControls.dragging_scrollbar_grab_y = mouse.y - sb.thumb.top;
            } else {
                const float trackH = std::max(1.0f, sb.track.bottom - sb.track.top - sb.thumb_h);
                const float targetTop = std::clamp(mouse.y - sb.thumb_h * 0.5f, sb.track.top, sb.track.top + trackH);
                sb.pending_offset = ((targetTop - sb.track.top) / trackH) * sb.max_scroll;
                sb.has_pending_offset = true;
                m_embeddedControls.pending_scrollbar_updates.push_back(sb);
            }
            return true;
        }
        for (auto tb : m_embeddedControls.active_tabbars) {
            for (std::uint32_t t = 0; t < static_cast<std::uint32_t>(tb.tab_bounds.size()); ++t) {
                if (PointInRect(mouse.x, mouse.y, tb.tab_bounds[t])) {
                    tb.pending_index = t;
                    tb.has_pending_index = true;
                    m_embeddedControls.pending_tabbar_updates.push_back(tb);
                    audio::Play(CRIMSON_SOUND_TAB);
                    return true;
                }
            }
        }
        for (const auto& sec : m_embeddedControls.active_sections) {
            if (PointInRect(mouse.x, mouse.y, sec.bounds)) {
                m_embeddedControls.ClearFocus();
                m_embeddedControls.focused_section_bounds = sec.bounds;
                m_embeddedControls.has_focused_section = true;
                m_embeddedControls.pending_section_activations.push_back(sec);
                audio::Play(CRIMSON_SOUND_DEFAULT);
                return true;
            }
        }
        for (const auto& kg : m_embeddedControls.active_keyguides) {
            if (PointInRect(mouse.x, mouse.y, kg.bounds)) {
                m_embeddedControls.ClearFocus();
                m_embeddedControls.focused_keyguide_bounds = kg.bounds;
                m_embeddedControls.has_focused_keyguide = true;
                m_embeddedControls.pending_keyguide_activations.push_back(kg);
                audio::Play(CRIMSON_SOUND_DEFAULT);
                return true;
            }
        }
    }
    for (auto tb : m_embeddedControls.active_tabbars) {
        for (OverlayAction act : actions) {
            if (act == OverlayAction::PrevTab && !tb.tab_bounds.empty()) {
                tb.pending_index = (tb.active_index == 0u)
                    ? static_cast<std::uint32_t>(tb.tab_bounds.size() - 1u)
                    : (tb.active_index - 1u);
                tb.has_pending_index = true;
                m_embeddedControls.pending_tabbar_updates.push_back(tb);
                audio::Play(CRIMSON_SOUND_TAB);
                return true;
            }
            if (act == OverlayAction::NextTab && !tb.tab_bounds.empty()) {
                tb.pending_index = (tb.active_index + 1u) % static_cast<std::uint32_t>(tb.tab_bounds.size());
                tb.has_pending_index = true;
                m_embeddedControls.pending_tabbar_updates.push_back(tb);
                audio::Play(CRIMSON_SOUND_TAB);
                return true;
            }
        }
    }

    if (m_embeddedDraggingSlider) {
        if (!mouse.leftDown) {
            m_embeddedDraggingSlider = false;
            AutoSaveActiveMod();
            return true;
        }
        if (mouse.valid && mouse.moved) {
            for (auto& rec : m_embeddedControls.active_controls) {
                if (rec.mod_id == m_embeddedDragModId && rec.tab_key == m_embeddedDragTabKey &&
                    rec.item_key == m_embeddedDragItemKey) {
                    SetEmbeddedSliderFromMouseX(rec.row, rec.tab_key, mouse.x);
                    return true;
                }
            }
        }
        return true;
    }

    if (mouse.valid && mouse.leftClicked) {
        for (auto& rec : m_embeddedControls.active_controls) {
            if (!PointInRect(mouse.x, mouse.y, rec.row.bounds)) continue;
            m_embeddedControls.ClearFocus();
            m_embeddedControls.focused_mod_id = rec.mod_id;
            m_embeddedControls.focused_tab_key = rec.tab_key;
            m_embeddedControls.focused_item_key = rec.item_key;
            if (rec.row.item.read_only) return true;

            if (PointInRect(mouse.x, mouse.y, rec.row.leftArrowBounds)) {
                AdjustEmbeddedControlValue(rec.row, rec.tab_key, -1);
            } else if (PointInRect(mouse.x, mouse.y, rec.row.rightArrowBounds)) {
                AdjustEmbeddedControlValue(rec.row, rec.tab_key, 1);
            } else if ((rec.row.kind == RowKind::Slider || rec.row.kind == RowKind::RangeSlider) &&
                       PointInRect(mouse.x, mouse.y, rec.row.sliderTrackBounds)) {
                if (rec.row.kind == RowKind::RangeSlider) {
                    const float tw = std::max(1.0f, rec.row.sliderTrackBounds.right - rec.row.sliderTrackBounds.left);
                    float lo = rec.row.item.min_value;
                    float hi = rec.row.item.max_value;
                    crimson::ParseRangeValue(rec.row.item.current_value.str_val, lo, hi);
                    const float span = std::max(0.0001f, rec.row.item.max_value - rec.row.item.min_value);
                    const float loX = rec.row.sliderTrackBounds.left + ((lo - rec.row.item.min_value) / span) * tw;
                    const float hiX = rec.row.sliderTrackBounds.left + ((hi - rec.row.item.min_value) / span) * tw;
                    m_model.activeRangeThumb = (std::fabs(mouse.x - loX) <= std::fabs(mouse.x - hiX)) ? 0u : 1u;
                }
                m_embeddedDraggingSlider = true;
                m_embeddedDragModId = rec.mod_id;
                m_embeddedDragTabKey = rec.tab_key;
                m_embeddedDragItemKey = rec.item_key;
                SetEmbeddedSliderFromMouseX(rec.row, rec.tab_key, mouse.x);
            } else {
                ActivateEmbeddedControl(rec.row, rec.tab_key);
            }
            return true;
        }
    }

    // 统一构建页面中所有可聚焦的嵌入式元素（可折叠分组、控件、按键按钮），支持键盘/手柄上下导航与激活
    // Build unified focusable targets (collapsible sections, controls, keyguide buttons) for keyboard/gamepad navigation and activation
    enum class TargetKind { Section, Control, Keyguide };
    struct FocusTarget {
        TargetKind kind;
        std::size_t index;
        gfx::Rect bounds;
    };
    std::vector<FocusTarget> targets;
    targets.reserve(m_embeddedControls.active_sections.size() + m_embeddedControls.active_controls.size() +
                    m_embeddedControls.active_keyguides.size());
    for (std::size_t i = 0; i < m_embeddedControls.active_sections.size(); ++i) {
        targets.push_back({TargetKind::Section, i, m_embeddedControls.active_sections[i].bounds});
    }
    for (std::size_t i = 0; i < m_embeddedControls.active_controls.size(); ++i) {
        if (!m_embeddedControls.active_controls[i].row.IsFocusable()) continue;
        targets.push_back({TargetKind::Control, i, m_embeddedControls.active_controls[i].row.bounds});
    }
    for (std::size_t i = 0; i < m_embeddedControls.active_keyguides.size(); ++i) {
        targets.push_back({TargetKind::Keyguide, i, m_embeddedControls.active_keyguides[i].bounds});
    }
    if (targets.empty()) return false;
    std::stable_sort(targets.begin(), targets.end(), [](const FocusTarget& a, const FocusTarget& b) {
        if (std::fabs(a.bounds.top - b.bounds.top) > 4.0f) return a.bounds.top < b.bounds.top;
        return a.bounds.left < b.bounds.left;
    });

    auto applyTargetFocus = [&](const FocusTarget& t) {
        m_embeddedControls.ClearFocus();
        if (t.kind == TargetKind::Section) {
            m_embeddedControls.focused_section_bounds = t.bounds;
            m_embeddedControls.has_focused_section = true;
        } else if (t.kind == TargetKind::Keyguide) {
            m_embeddedControls.focused_keyguide_bounds = t.bounds;
            m_embeddedControls.has_focused_keyguide = true;
        } else {
            const auto& rec = m_embeddedControls.active_controls[t.index];
            m_embeddedControls.focused_mod_id = rec.mod_id;
            m_embeddedControls.focused_tab_key = rec.tab_key;
            m_embeddedControls.focused_item_key = rec.item_key;
        }
        // 若目标位于滚动容器可视区域外，自动调整该滚动容器偏移使其滚入视野。
        // If the focused target sits outside an enclosing scroll area's viewport, auto-scroll it into view.
        for (auto sb : m_embeddedControls.active_scrollbars) {
            if (!sb.is_scroll_area || sb.max_scroll <= 0.01f) continue;
            if (t.bounds.right < sb.area.left || t.bounds.left > sb.area.right) continue;
            float newOffset = sb.offset;
            if (t.bounds.top < sb.area.top + 4.0f) {
                newOffset -= (sb.area.top + 4.0f - t.bounds.top);
            } else if (t.bounds.bottom > sb.area.bottom - 4.0f) {
                newOffset += (t.bounds.bottom - (sb.area.bottom - 4.0f));
            }
            newOffset = std::clamp(newOffset, 0.0f, sb.max_scroll);
            if (std::fabs(newOffset - sb.offset) > 0.5f) {
                sb.pending_offset = newOffset;
                sb.has_pending_offset = true;
                m_embeddedControls.pending_scrollbar_updates.push_back(sb);
            }
        }
    };

    std::size_t focusedTargetIdx = SIZE_MAX;
    for (std::size_t i = 0; i < targets.size(); ++i) {
        const auto& t = targets[i];
        if (t.kind == TargetKind::Section && m_embeddedControls.IsSectionFocused(t.bounds)) {
            focusedTargetIdx = i;
            break;
        }
        if (t.kind == TargetKind::Keyguide && m_embeddedControls.IsKeyguideFocused(t.bounds)) {
            focusedTargetIdx = i;
            break;
        }
        if (t.kind == TargetKind::Control) {
            const auto& rec = m_embeddedControls.active_controls[t.index];
            if (m_embeddedControls.IsFocused(rec.mod_id, rec.tab_key, rec.item_key)) {
                focusedTargetIdx = i;
                break;
            }
        }
    }

    if (focusedTargetIdx == SIZE_MAX) {
        for (OverlayAction act : actions) {
            if (act == OverlayAction::NavUp || act == OverlayAction::NavDown ||
                act == OverlayAction::NavLeft || act == OverlayAction::NavRight ||
                act == OverlayAction::Activate) {
                applyTargetFocus(targets.front());
                audio::Play(CRIMSON_SOUND_DEFAULT);
                return true;
            }
        }
        return false;
    }

    const FocusTarget& curTarget = targets[focusedTargetIdx];
    if (curTarget.kind == TargetKind::Section) {
        const auto& sec = m_embeddedControls.active_sections[curTarget.index];
        for (OverlayAction act : actions) {
            if (act == OverlayAction::Activate) {
                m_embeddedControls.pending_section_activations.push_back(sec);
                audio::Play(CRIMSON_SOUND_DEFAULT);
                return true;
            }
            if (act == OverlayAction::NavDown && focusedTargetIdx + 1 < targets.size()) {
                applyTargetFocus(targets[focusedTargetIdx + 1]);
                audio::Play(CRIMSON_SOUND_DEFAULT);
                return true;
            }
            if (act == OverlayAction::NavUp && focusedTargetIdx > 0) {
                applyTargetFocus(targets[focusedTargetIdx - 1]);
                audio::Play(CRIMSON_SOUND_DEFAULT);
                return true;
            }
        }
        return false;
    }
    if (curTarget.kind == TargetKind::Keyguide) {
        const auto& kg = m_embeddedControls.active_keyguides[curTarget.index];
        for (OverlayAction act : actions) {
            if (act == OverlayAction::Activate) {
                m_embeddedControls.pending_keyguide_activations.push_back(kg);
                audio::Play(CRIMSON_SOUND_DEFAULT);
                return true;
            }
            if ((act == OverlayAction::NavDown || act == OverlayAction::NavRight) && focusedTargetIdx + 1 < targets.size()) {
                applyTargetFocus(targets[focusedTargetIdx + 1]);
                audio::Play(CRIMSON_SOUND_DEFAULT);
                return true;
            }
            if ((act == OverlayAction::NavUp || act == OverlayAction::NavLeft) && focusedTargetIdx > 0) {
                applyTargetFocus(targets[focusedTargetIdx - 1]);
                audio::Play(CRIMSON_SOUND_DEFAULT);
                return true;
            }
        }
        return false;
    }

    auto& rec = m_embeddedControls.active_controls[curTarget.index];
    for (OverlayAction act : actions) {
        if (act == OverlayAction::NavUp) {
            if (focusedTargetIdx > 0 && targets[focusedTargetIdx - 1].kind != TargetKind::Control) {
                applyTargetFocus(targets[focusedTargetIdx - 1]);
                audio::Play(CRIMSON_SOUND_DEFAULT);
                return true;
            }
            m_embeddedControls.AddPendingFlag(rec.mod_id, rec.tab_key, rec.item_key, CRIMSON_CONTROL_STATE_EXIT_UP);
            return false;
        }
        if (act == OverlayAction::NavDown) {
            if (focusedTargetIdx + 1 < targets.size() && targets[focusedTargetIdx + 1].kind != TargetKind::Control) {
                applyTargetFocus(targets[focusedTargetIdx + 1]);
                audio::Play(CRIMSON_SOUND_DEFAULT);
                return true;
            }
            m_embeddedControls.AddPendingFlag(rec.mod_id, rec.tab_key, rec.item_key, CRIMSON_CONTROL_STATE_EXIT_DOWN);
            return false;
        }
        if (act == OverlayAction::NavLeft) {
            if (rec.row.kind == RowKind::Toggle || rec.row.kind == RowKind::Slider ||
                rec.row.kind == RowKind::Number || rec.row.kind == RowKind::Dropdown ||
                rec.row.kind == RowKind::EnumButton || rec.row.kind == RowKind::Date ||
                rec.row.kind == RowKind::Time || rec.row.kind == RowKind::RangeSlider) {
                AdjustEmbeddedControlValue(rec.row, rec.tab_key, -1);
                return true;
            }
            m_embeddedControls.AddPendingFlag(rec.mod_id, rec.tab_key, rec.item_key, CRIMSON_CONTROL_STATE_EXIT_LEFT);
            return false;
        }
        if (act == OverlayAction::NavRight) {
            if (rec.row.kind == RowKind::Toggle || rec.row.kind == RowKind::Slider ||
                rec.row.kind == RowKind::Number || rec.row.kind == RowKind::Dropdown ||
                rec.row.kind == RowKind::EnumButton || rec.row.kind == RowKind::Date ||
                rec.row.kind == RowKind::Time || rec.row.kind == RowKind::RangeSlider) {
                AdjustEmbeddedControlValue(rec.row, rec.tab_key, 1);
                return true;
            }
            m_embeddedControls.AddPendingFlag(rec.mod_id, rec.tab_key, rec.item_key, CRIMSON_CONTROL_STATE_EXIT_RIGHT);
            return false;
        }
        if (act == OverlayAction::Activate) {
            ActivateEmbeddedControl(rec.row, rec.tab_key);
            return true;
        }
    }
    return false;
}

// 文件结束：cmm_ui_controller.cpp 命名空间闭合
// End of file: closing namespace cmm::ui
} // namespace cmm::ui
