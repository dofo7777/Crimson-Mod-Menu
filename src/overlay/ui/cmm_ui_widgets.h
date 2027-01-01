#pragma once

#include "cmm_ui_model.h"
#include "cmm_ui_theme.h"
#include "cmm_ui_click_effect.h"
#include "../cmm_overlay_input.h"

#include "rendering/cmm_gfx.h"
#include <string>

// 本文件：Widgets 组件化绘制声明 —— 每帧由 UiController 构建 RenderContext 后调用各组件绘制函数
// This file: declares the Widgets component renderers — each frame UiController builds a RenderContext and calls the widget draw functions.

namespace cmm::ui {

// 组件化绘制上下文（每帧由 UiController 构建）
// Component render context (built every frame by UiController)
struct RenderContext {
    gfx::Surface* dc = nullptr;
    // 旧字体工厂槽位：绘制目标自带字体栈与排版，不再接受外部工厂，仅保留空槽位供既有调用方赋值。
    // Legacy text-factory slot: the drawing target owns its font stack and layout, so no external factory is
    // accepted; the opaque slot stays only for existing callers that still assign it.
    void*              dwrite = nullptr;
    const UiTheme*     theme = nullptr;
    const UiModel*     model = nullptr;
    ViewportMetrics    viewport{};
    InputDevice        device = InputDevice::KeyboardMouse;
    std::string        langCode;
    // 虚拟鼠标位置（1920x1080 设计坐标）
    // Virtual mouse position (1920x1080 design coordinates)
    float              mouseX = 0.0f;
    float              mouseY = 0.0f;
    bool               mouseValid = false;
    // 退出快照只绘制，不更新输入法焦点或光标位置。
    // Exit snapshots only render and never update IME focus or caret position.
    bool               frozen = false;
    // 是否在强制手柄 UI 或测试面板开启时仍显示鼠标光标
    // Whether to keep showing the mouse cursor when force-gamepad UI or the test overlay is enabled
    bool               forceShowCursor = false;
    // 打开动画透明度
    // Open-animation alpha
    float              openAlpha = 1.0f;
    ULONGLONG          frameTick = 0;
    const MouseClickEffect* clickEffect = nullptr;
    const CrimsonTextEditorStyle* editStyle = nullptr;
    gfx::TextFormat* editFormat = nullptr;
    // 焦点脉冲与焦点线透明度
    // Focus pulse and focus-line alpha
    float              focusPulse = 0.0f;
    float              focusLineAlpha = 1.0f;
    // 悬停透明度
    // Hover alpha
    float              hoverAlpha = 1.0f;
    // 页签切换动画进度
    // Tab-switch animation progress
    float              tabInProgress = 1.0f;
    float              tabHoverAlpha = 1.0f;
    // 页签高亮脉冲（默认 0.20）
    // Tab highlight pulse (default 0.20)
    float              tabLightPulse = 0.20f;
    float              keyguideHoverAlpha = 1.0f;
    // [GameHTML] modalmessage.thtml:18 #ModalBackGroundClick：上层弹窗阻止底层按键的悬停及焦点反馈。
    // [GameHTML] modalmessage.thtml:18 #ModalBackGroundClick: an upper modal blocks hover and focus feedback on underlying keyguides.
    bool               keyguidesInteractive = true;
    // 模态弹窗淡入进度与弹窗按钮高亮展开进度
    // Modal appear fade progress and modal button highlight expand progress
    float              modalAlpha = 1.0f;
    float              modalBtnAlpha = 1.0f;
    // 按键提示与独立按钮的按压白色缩放动画状态
    // Press white-scale animation state for keyguide buttons and action button rows
    std::size_t        pressedButtonRowIndex = SIZE_MAX;
    ULONGLONG          pressedButtonRowTick = 0;
};

namespace Widgets {
    void CaptureKeyguidePress(KeyguidePress& press, const KeyguideButton& key, ULONGLONG now);
    void CaptureKeyguidePress(KeyguidePress& press, const std::vector<KeyguideButton>& guides,
                              OverlayAction action, ULONGLONG now);
    void RenderKeyguidePress(const RenderContext& ctx, const KeyguidePress& press);
    // [GameHTML] selection.thtml:173-176 max-item-by-page=10：菜单与轮盘复用有界的原生选项圆点。
    // [GameHTML] selection.thtml:173-176 max-item-by-page=10: menus and the wheel share bounded native option dots.
    void RenderSelectionDots(const RenderContext& ctx, float centerX, float dotY, std::size_t count, int activeIndex);
    // [GameHTML] tabbar.thtml:224-234：可复用的完整页签组件。
    // [GameHTML] tabbar.thtml:224-234: reusable complete tab component.
    void RenderTabHeader(const RenderContext& ctx, const TabItem& tab, std::size_t index);
    // [GameCSS] keyguide.css:316-329：底栏及弹窗共用按键高光。
    // [GameCSS] keyguide.css:316-329: keyguide highlight shared by the footer and modals.
    void DrawKeyguideHighlight(const RenderContext& ctx, const gfx::Rect& bounds, float anim);
    // [GameHTML] keyguide.thtml:40-63：共用按钮组件负责计时器显隐、图标、文字与高光。
    // [GameHTML] keyguide.thtml:40-63: the shared button component owns timer visibility, icon, label and highlight.
    void RenderKeyguideButton(const RenderContext& ctx, const KeyguideButton& keyguide, bool focused = false);
    // [GameHTML] keyguide.thtml:553-595；[GameCSS] templatecommon.css:346-368：快速轮盘的交互气泡及真实底板。
    // [GameHTML] keyguide.thtml:553-595; [GameCSS] templatecommon.css:346-368: the wheel interaction bubble and its real plates.
    void RenderRadialKeyguide(const RenderContext& ctx, const KeyguideButton& keyguide, float pressWeight);
    // [GameCSS] templatecommon.css:2974-2977：弹窗居中排列相同的按键组件，尺寸由图标与标签计算。
    // [GameCSS] templatecommon.css:2974-2977: modals center the same keyguide components, sizing them from icons and labels.
    struct KeyguideInputState { bool pressed=false, hovered=false; unsigned down=0; };
    KeyguideInputState ReadKeyguideInput(const UiModel& model, const KeyguideButton& key,
        const std::vector<OverlayAction>& actions, const MouseState& mouse, bool selected=false, bool saveAlias=false);
    bool UpdateKeyguideHold(KeyguideButton& key, HoldGesture& hold, const KeyguideInputState& input, bool interrupted, ULONGLONG now);
    // [GameHTML] keyguide.thtml:49-63 图标组与标签分开，键盘和手柄按统一顺序组装。
    // [GameHTML] keyguide.thtml:49-63 keep icon groups separate from labels and share ordering across prompts.
    bool SetKeyguideIcons(KeyguideButton& key, bool gamepad, std::uint32_t code);
    float MeasureKeyguideButton(const UiTheme& theme, const KeyguideButton& keyguide);
    void LayoutKeyguideButton(const UiTheme& theme, KeyguideButton& key, const gfx::Rect& area);
    // [GameCSS] templatecommon.css:519,2972,2975,2978：内容命中区排除外边距，双按键使用 40px 高度及 25px 间距。
    // [GameCSS] templatecommon.css:519,2972,2975,2978: content hit bounds exclude margins; button pairs use a 40px height and 25px gap.
    gfx::Rect KeyguideContentBounds(const KeyguideButton& key);
    bool HitTestKeyguide(const KeyguideButton& key, float x, float y);
    void LayoutKeyguidePair(const UiTheme& theme, KeyguideButton& first, KeyguideButton& second, const gfx::Rect& area);
    // [GameCSS] keyguide.css:316-329 .keyguide-hover：菜单和独立弹窗共用悬停目标、导航焦点与 150ms 展开。
    // [GameCSS] keyguide.css:316-329 .keyguide-hover: menu and standalone dialogs share hover targets, navigation focus and the 150ms reveal.
    void UpdateModalKeyguideFocus(ModalActionBar& bar, const std::vector<OverlayAction>& actions, const MouseState& mouse);
    int ModalKeyguideHighlightIndex(const ModalActionBar& bar, const MouseState& mouse);
    float UpdateKeyguideHighlight(int target, ULONGLONG now, int& previous, ULONGLONG& started);
    void LayoutModalKeyguides(const UiTheme& theme, ModalActionBar& actions, const gfx::Rect& panel);
    // [GameHTML] modalmessage.thtml:28-60：复用标题、正文、双按钮结构及原生布局。
    // [GameHTML] modalmessage.thtml:28-60: reuse the title, body, two-button structure and native layout.
    void LayoutMessageModal(UiTheme& theme, const ViewportMetrics& vp, InputDevice dev,
        ModalActionBar& bar, gfx::Rect& panel, const std::string& message,
        const std::vector<std::string>& labels, bool savePrompt, bool preferSingleLine = false);
    void RenderMessageModal(const RenderContext& ctx, const ModalActionBar& actions, const gfx::Rect& panel,
        const std::wstring& title, const std::wstring& message);
    // [GameHTML] knowledgepanel2.html:386-424；[GameCSS] knowledgepanel2.css:158-196：知识弹窗面板与关闭按键组。
    // [GameHTML] knowledgepanel2.html:386-424; [GameCSS] knowledgepanel2.css:158-196: knowledge popup panel and its dismissal keyguide.
    void LayoutKnowledgePanel(UiTheme& theme, const ViewportMetrics& vp, InputDevice dev,
        ModalActionBar& bar, KnowledgePanelLayout& layout, const std::string& title,
        const std::string& message, const std::string& closeLabel, std::uint32_t imageWidth,
        std::uint32_t imageHeight);
    // [GameHTML] knowledgepanel2.html:397-424：绘制标题牌、分类、描述牌与图片，并复用弹窗按键组。
    // [GameHTML] knowledgepanel2.html:397-424: draw the title plaque, category, description plaque and image, reusing the modal keyguides.
    void RenderKnowledgePanel(const RenderContext& ctx, const ModalActionBar& bar,
        const KnowledgePanelLayout& layout, gfx::Bitmap* image, const std::wstring& category,
        const std::wstring& title, const std::wstring& message);
    void RenderModalBackdrop(const RenderContext& ctx, float alpha);
    void RenderExternalTextEditor(const RenderContext& ctx, const ExternalTextEditor& editor);
    // 绘制全屏半透明背景遮罩
    // Draw the full-screen translucent backdrop
    void RenderBackdrop(const RenderContext& ctx, float renderW, float renderH);
    // 绘制顶部页签栏与装饰线
    // Draw the top tab bar and decoration lines
    void RenderChromeAndTabbar(const RenderContext& ctx);
    // 绘制设置搜索栏（位于列表上方右侧）
    // Draw the settings search bar (positioned above the right edge of the list)
    void RenderSearchBar(const RenderContext& ctx);
    // 绘制左侧设置列表（含滚动条）
    // Draw the left settings list (including the scrollbar)
    void RenderSettingList(const RenderContext& ctx);
    // 在自绘页面或自绘行内复用原生控件行绘制（支持省略背景与仅绘制控件体）
    // Reuse native setting-row rendering inside a custom page or custom row (supports omitting background or control-only layout)
    void RenderEmbeddedRow(const RenderContext& ctx, const DisplayRow& row, bool focused, bool hovered,
                           std::uint32_t drawFlags, bool isEditing = false, bool isCapturing = false);
    // 设置列表页最近一帧的公共命令覆盖统计：页面的绘制走公共命令后，测试与诊断读它核对覆盖与缺口。
    // Public command coverage of the settings list page for the latest frame, read by tests and diagnostics to check
    // coverage and gaps once the page draws through public commands.
    const gfx::PublicRouteStats& SettingListRouteStats();
    // 绘制右侧说明面板
    // Draw the right description panel
    void RenderDetailsPanel(const RenderContext& ctx);
    // 绘制自定义页面
    // Draw a custom page
    void RenderCustomPage(const RenderContext& ctx);
    // 绘制设置页签内嵌自绘页面（保留顶部页签栏）
    // Draw a custom-canvas settings tab (preserving the top tabbar)
    void RenderCustomTab(const RenderContext& ctx, const RegisteredCustomPageBinding& binding);
    // 绘制底部按键提示栏
    // Draw the bottom keyguide bar
    void RenderKeyguideBar(const RenderContext& ctx);
    // 绘制保存提示模态框
    // Draw the save-prompt modal
    void RenderSavePromptModal(const RenderContext& ctx);
    // 绘制通用确认弹窗（按钮确认 / 文件覆盖确认）
    // Draw the generic confirmation modal (button confirmation / file overwrite confirmation)
    void RenderConfirmModal(const RenderContext& ctx);
    // 绘制游戏设置风格文件浏览 / 保存模态框
    // Draw the game-settings-styled file browser / save dialog modal
    void RenderFileBrowserModal(const RenderContext& ctx);
    // [GameHTML] modalmessage.thtml:18-60：带图标的盘符列表复用搜索弹窗底板与按键组。
    // [GameHTML] modalmessage.thtml:18-60: the drive icon list shares the search modal ribbon and keyguides.
    void RenderDriveModal(const RenderContext& ctx);
    // 绘制多行文本编辑模态框
    // Draw the multiline text editor modal
    void RenderMultilineEditModal(const RenderContext& ctx);
    // 绘制手柄虚拟键盘
    // Draw the gamepad virtual keyboard
    void RenderVirtualKeyboard(const RenderContext& ctx);
    // 绘制游戏原生风格的 TSF/IMM32 输入法候选词弹窗
    // Draw the game-native TSF/IMM32 IME candidate popup
    void RenderImeCandidatePopup(const RenderContext& ctx);
    // 绘制设置行提示：鼠标模式贴近光标，焦点模式贴靠焦点行，始终限制在可见视口内。
    // Draw the setting-row tooltip: near the cursor in pointer mode, attached to the focused row in focus mode, always kept inside the visible viewport.
    gfx::Rect LayoutRowTooltip(const RenderContext& ctx, float textWidth, float textHeight);
    void RenderRowTooltip(const RenderContext& ctx);
    // 候选按实际字宽排布；浮窗与虚拟键盘共用同一套可见范围计算。
    // 候选使用实测文字宽度，并共用可见范围布局。
    // Candidates use measured text and a shared visible-range layout.
    struct ImeCandidateItem {
        std::wstring label;
        float width = 0;
        // 实际字宽与容器内边距共用，保证每个词的文字在各自区域居中。
        // Measured label and per-item inset keep every word centered in its own bounds.
        float textWidth = 0;
        float inset = 0;
        std::uint32_t index = 0;
    };
    std::vector<ImeCandidateItem> LayoutImeCandidates(const UiTheme& theme, const ImeCandidateSnapshot& candidates,
                                                     float availableWidth, bool numbered, float gap = 0);
    // 绘制可点击的虚拟手柄测试面板
    // Draw the clickable virtual gamepad test overlay
    void RenderVirtualGamepad(const RenderContext& ctx);
    // [GameHTML] clickeffectpanel.html:73 #ClickEffect：在控件上方、光标下方绘制不可拾取的点击动画。
    // [GameHTML] clickeffectpanel.html:73 #ClickEffect: draw the non-pickable click animation above controls and below the cursor.
    void RenderMouseClickEffect(const RenderContext& ctx);
    // 绘制鼠标光标（菜单打开时）
    // Draw the mouse cursor (while the menu is open)
    void RenderCursor(const RenderContext& ctx);
} // namespace Widgets

} // namespace cmm::ui
