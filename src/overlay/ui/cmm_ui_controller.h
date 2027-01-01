#pragma once

#include "cmm_ui_model.h"
#include "cmm_ui_controls.h"
#include "cmm_ui_theme.h"
#include "cmm_ui_click_effect.h"
#include "cmm_radial_menu.h"

#include "rendering/cmm_gfx.h"
#include "rendering/cmm_gfx.h"
#include <windows.h>

#include <utility>
#include <string>
#include <vector>

// 本文件：UiController 控制器声明 —— 响应式视口布局、输入处理、文本编辑与各类行值调整的调度中枢
// This file: declares the UiController — the hub for responsive viewport layout, input processing, text editing, and row-value adjustments.

namespace cmm::ui {

// 模组菜单 UI 控制器：负责响应式视口布局、键鼠/手柄/滚动条/滑块/多行文本与 IME 交互、组件渲染调度
// Mod-menu UI controller: owns responsive viewport layout, keyboard/mouse/gamepad/scrollbar/slider/multiline-text and IME interaction, and widget render scheduling
class UiController {
public:
    UiController() = default;
    ~UiController() { Release(); }

    // 初始化主题与模型（渲染目标、自身模块句柄）；文本格式的字体栈由绘制目标提供，不再需要 DWrite 工厂。
    // Initialize theme and model (render target, own module handle); the drawing target supplies the format
    // font stack, so no DWrite factory is needed.
    bool Initialize(gfx::Surface* dc, HMODULE selfModule);
    // 释放全部 UI 资源
    // Release all UI resources
    void Release();

    // 渲染一帧：布局 -> 输入 -> 重建视图 -> 组件绘制；返回 false 表示请求关闭菜单
    // Render one frame: layout -> input -> rebuild view -> widget drawing; returns false to request closing the menu
    bool RenderFrame(gfx::Surface* dc, ViewportMetrics vp,
                     const std::string& currentLanguage);

    // [GameHTML] modalmessage.thtml:34-60：独立模态层先阻断下层输入，再复用原生弹窗绘制。
    // [GameHTML] modalmessage.thtml:34-60: standalone modals block underlying input and reuse native dialog rendering.
    void SetDialogBlocking(bool blocking);
    void RenderToasts(gfx::Surface* dc, const ViewportMetrics& vp, const std::string& language, uint64_t now);
    void RenderDialog(gfx::Surface* dc, const ViewportMetrics& vp, const std::string& language);
    bool MenuAboveCustomPage() const noexcept { return m_model.menuAboveCustomPage; }
    bool HasDialogVisual() const noexcept { return m_dialogModel.confirmModal.active || m_dialogModel.multilineModal.active; }
    // 轮盘快捷菜单：状态由叠加层在 Present 线程驱动，菜单关闭时也可独立显示。
    // Radial quick menu: driven by the overlay on the Present thread and shown independently of the full menu.
    RadialMenu& Radial() noexcept { return m_radial; }
    const RadialMenu& Radial() const noexcept { return m_radial; }
    // 绘制并推进轮盘一帧；返回 false 表示轮盘已完全关闭。
    // Draw and advance the radial by one frame; returns false once it is fully closed.
    bool RenderRadial(gfx::Surface* dc, const ViewportMetrics& vp, const std::string& language);
    // 通过原生完整菜单浏览模组与控件；选择完成或取消后返回轮盘。
    // Browse mods and controls through the native full menu; return to the wheel after selection or cancellation.
    void BeginRadialSelection();
    bool ConsumeRadialReturnRequest() noexcept { return std::exchange(m_radialReturnRequested, false); }
    // 菜单打开通知（记录打开动画起始节拍）
    // Menu-opened notification (records the open-animation start tick)
    void NotifyOpened();
    // 菜单关闭通知（记录关闭淡出动画起始节拍）
    // Menu-closing notification (records the close fade-out animation start tick)
    void NotifyClosing();
    // 查询是否正在播放关闭淡出动画
    // Query whether the close fade-out animation is active
    bool IsClosing() const noexcept { return m_model.isClosing; }
    // 从详情页返回模组列表（若有未保存修改则触发保存提示弹窗）
    // Return from the detail page to the mod list (triggers save prompt if unsaved changes exist)
    void ReturnToModList();
    // 强制直接从详情页返回模组列表（不触发弹窗）
    // Forcibly return from the detail page to the mod list directly (bypassing prompt)
    void ReturnToModListDirect();

    bool IsInDetail() const noexcept { return m_model.inDetail; }
    std::size_t GetCurrentTabIndex() const noexcept { return m_model.activeTabIndex; }
    std::size_t GetSelectedRowIndex() const noexcept { return m_model.selectedRowIndex; }

#ifdef CMM_UNIT_TESTS
    friend struct RadialFavoritesTestAccess;
    friend struct NativeInputTestAccess;
    friend struct DialogExitTestAccess;
    friend struct RestartRequiredTestAccess;
    friend struct BindingStepTestAccess;
    friend struct NativeClickEffectTestAccess;
    friend struct ControlRefinementTestAccess;
    // 公共命令路径测试读取本帧布局
    // The public route test reads this frame's layout
    friend struct PublicPageRouteTestAccess;
    friend struct ModHomepageTestAccess;
    friend struct VisibleItemsTestAccess;
    friend struct ModEnablerTestAccess;
    friend struct AudioInputTestAccess;
    friend struct DeferredTargetTestAccess;
    friend struct FileBrowserTestAccess;
    friend struct TooltipTestAccess;
    // 测试只读视图，用于验证输入路由、模态状态与响应式布局。
    // Read-only test view for input routing, modal state and responsive-layout assertions.
    const UiModel& GetModelForTests() const noexcept { return m_model; }
#endif

    // 主题访问器
    // Theme accessor
    UiTheme& GetTheme() noexcept { return m_theme; }
    const UiTheme& GetTheme() const noexcept { return m_theme; }
    // 返回主菜单主题，供窗口线程按相同字体宽度读取候选。
    // Return the main menu theme so the window thread can measure candidates with the same font.
    static const UiTheme& SharedTheme() noexcept;
    static const UiTheme* SharedThemePtr() noexcept { return &SharedTheme(); }
    static UiController* ActiveRenderController() noexcept;

    // 自绘文本框复用当前帧上下文与全局输入焦点。
    // Custom text fields reuse the current frame context and global input focus.
    std::uint32_t DrawExternalTextEditor(const std::shared_ptr<ExternalTextEditor>& editor, gfx::Surface* dc,
                                         const gfx::Rect& bounds, const CrimsonTextEditorStyle* style);
    // 自绘页面/自绘行中绘制已注册控件并接管输入，返回 CrimsonControlDrawState 位掩码。
    // Draw a registered control inside a custom page or row with host input, returning CrimsonControlDrawState flags.
    std::uint32_t DrawEmbeddedControl(const char* mod_id, const char* tab_key, const char* item_key,
                                      float left, float top, float right, float bottom,
                                      const CrimsonControlDrawOptions* options);
    // 设置或清除自绘页面中嵌入式控件的共享焦点。
    // Set or clear shared focus on an embedded control inside a custom page.
    bool FocusEmbeddedControl(const char* mod_id, const char* tab_key, const char* item_key);
    // 自绘页面/自绘行中绘制按键提示图标或按键按钮，返回 CrimsonControlDrawState 位掩码。
    // Draw a keyguide icon or keyguide button inside a custom page or row, returning CrimsonControlDrawState flags.
    std::uint32_t DrawEmbeddedKeyguide(float left, float top, float right, float bottom,
                                       const CrimsonKeyguideDrawOptions* options);
    std::uint32_t DrawEmbeddedScrollbar(float left, float top, float right, float bottom,
                                        const CrimsonScrollbarDrawOptions* options, float* out_new_offset);
    std::uint32_t DrawEmbeddedTabBar(float left, float top, float right, float bottom,
                                     const CrimsonTabBarDrawOptions* options, std::uint32_t* out_new_index);
    std::uint32_t DrawEmbeddedSectionHeader(float left, float top, float right, float bottom,
                                            const CrimsonSectionHeaderDrawOptions* options);
    bool DrawEmbeddedPanelSheet(float left, float top, float right, float bottom, float opacity);
    bool BeginEmbeddedScrollArea(float left, float top, float right, float bottom,
                                 const CrimsonScrollbarDrawOptions* options, float* out_new_offset);
    void EndEmbeddedScrollArea();

#ifdef CMM_UNIT_TESTS
    UiModel& TestModel() noexcept { return m_model; }
    UiModel& TestDialogModel() noexcept { return m_dialogModel; }
#endif

private:
    void RenderInputDialog(gfx::Surface* dc, ViewportMetrics vp, const std::string& language,
                           const std::shared_ptr<const DialogRequest>& request);
    // 按当前列表焦点或详情页模组解析网址，统一键盘、手柄与鼠标入口。
    // Resolve the focused list entry or detail-page mod URL for keyboard, gamepad and mouse actions.
    std::string CurrentModHomepageUrl(const std::string& langCode) const;
    void OpenCurrentModHomepage(const std::string& langCode);
    // 按视口度量与设备计算本帧布局（1920x1080 设计坐标）
    // Compute this frame's layout from the viewport metrics and device (1920x1080 design coordinates)
    void ComputeLayout(const ViewportMetrics& vp, InputDevice dev, const std::string& langCode);
    // 重建模型；编辑或录制目标行消失时取消对应操作
    // Rebuild the model; cancel a text edit or binding capture whose target row vanished
    void RebuildModel(const std::string& langCode);
    // 消费本帧动作与鼠标状态，驱动导航/激活/文本编辑等交互
    // Consume this frame's actions and mouse state to drive navigation/activation/text-editing interactions
    bool ProcessInputs(const ViewportMetrics& vp, const std::vector<OverlayAction>& actions,
                       const MouseState& mouse, const std::string& langCode);
    bool ProcessInputsCore(const ViewportMetrics& vp, const std::vector<OverlayAction>& actions,
                           const MouseState& mouse, const std::string& langCode);
    // 处理文本编辑框内的鼠标交互与手柄虚拟键盘输入
    // Handle mouse interaction and gamepad virtual-keyboard input while editing text
    void ProcessTextEditInput(const ViewportMetrics& vp, const std::vector<OverlayAction>& actions, const MouseState& mouse);
    // 构建手柄虚拟键盘按键网格与几何布局
    // Build the gamepad virtual keyboard key grid and geometry layout
    void BuildVirtualKeyboardLayout(const ViewportMetrics& vp);
    // 激活虚拟键盘中的指定按键单元格
    // Activate the given key cell on the virtual keyboard
    void ActivateVirtualKey(const VirtualKeyCell& cell, std::size_t maxLen);
    // 构建可点击的虚拟手柄测试面板几何布局
    // Build the clickable virtual gamepad test panel geometry layout
    void BuildVirtualGamepadLayout(const ViewportMetrics& vp);
    // 处理虚拟手柄测试面板的鼠标点击，将模拟手柄事件注入当前帧动作队列或文本编辑态；返回 true 表示点击已被面板消费
    // Handle mouse clicks on the virtual gamepad test panel, injecting simulated gamepad actions or text-edit ops; returns true when consumed
    bool HandleVirtualGamepadClick(const MouseState& mouse, std::vector<OverlayAction>& actions);
    // [GameHTML] keyguide.thtml:530、modalmessage.thtml:126：过滤长按动作，并让鼠标与手柄测试面板走同一计时器。
    // [GameHTML] keyguide.thtml:530, modalmessage.thtml:126: gate hold actions and share timers with mouse and virtual gamepad input.
    void ProcessProtectedConfirmation(const std::vector<OverlayAction>& actions, const MouseState& mouse, ULONGLONG now);
    void ProcessHoldInputs(std::vector<OverlayAction>& actions, MouseState& mouse, ULONGLONG now);
    bool ProcessTabActions(std::vector<OverlayAction>& actions, MouseState& mouse, ULONGLONG now);
    // 按本帧输入、滚动与弹窗状态更新设置行提示的目标与计时。
    // Update the setting-row tooltip target and timing from this frame's input, scrolling and modal state.
    void UpdateRowTooltip(const ViewportMetrics& vp, InputDevice dev, const MouseState& mouse,
                          bool keyInput, bool blocked, ULONGLONG now);

    // 删除当前选区文本
    // Delete the current selection
    void DeleteSelectedText();
    // 在光标处插入 UTF-8 文本（受最大长度限制）
    // Insert UTF-8 text at the caret (clamped to maxLen)
    void InsertTextAtCaret(const std::string& utf8, std::size_t maxLen);
    // 垂直移动光标（可扩展选区）
    // Move the caret vertically (optionally extending the selection)
    void MoveCaretVertical(int lineDelta, bool extendSelection);
    gfx::Rect EditingTextRect() const;
    // 用排版命中测试把虚拟鼠标坐标映射为 UTF-8 字节偏移（支持单行与多行鼠标点击定位与拖拽选区）
    // Map virtual mouse coordinates to a UTF-8 byte offset via the layout hit test (for single- and multi-line click/drag selection)
    std::size_t HitTestTextByteOffset(const std::string& utf8, const gfx::Rect& textRect,
                                      float mouseX, float mouseY, float scrollY, bool multiline) const;

    // 按方向调整行值（开关/枚举/滑块/数字等）
    // Adjust a row's value in the given direction (toggle/enum/slider/number etc.)
    void AdjustRowValue(DisplayRow& row, int direction);
    // 用虚拟鼠标 X 坐标设置滑块值
    // Set the slider value from the virtual mouse X coordinate
    void SetSliderFromMouseX(DisplayRow& row, float virtualMouseX);
    // 结束滑块拖动；拖动中有修改且开启自动保存时只在此保存一次
    // End a slider drag; with auto-save on, a drag that changed the value saves once here
    void EndSliderDrag();
    // 激活行（进入详情、触发按钮、开始绑定捕获等）
    // Activate a row (enter details, fire a button, start bind capture, etc.)
    void ActivateRow(DisplayRow& row, bool dispatchCustomInput = true);
    // 已选中的交互自绘行可消费导航；纯展示行不进入此分发路径。
    // Selected interactive custom rows may consume navigation; display-only rows never enter this dispatch path.
    bool DispatchFocusedCustomRowAction(OverlayAction action);
    // 提交文本编辑结果
    // Commit the text-edit result
    void CommitTextEdit();
    // 取消文本编辑
    // Cancel text editing
    void CancelTextEdit();
    // 恢复当前页默认值
    // Reset the current page to defaults
    void ResetCurrentPageDefaults(const std::string& langCode);
    // 模组列表中切换焦点模组的启停（键盘 R、手柄 Y 或点击按键提示）
    // Toggle the focused mod's enabled state in the mod list (keyboard R, gamepad Y or clicking the key guide)
    bool ToggleFocusedModEnabled();
    // 被禁用的模组不能进入设置页，提示玩家先启用。
    // A disabled mod cannot open its settings; tell the player to enable it first.
    bool RejectDisabledMod(const std::string& modId);
    // 保存当前模组设置（可能弹出保存提示）
    // Save the current mod's settings (may raise the save prompt)
    void SaveCurrentMod(const std::string& langCode);
    // 自动保存当前活动模组
    // Auto-save the active mod
    void AutoSaveActiveMod();
    // 静默保存全部模组
    // Silently save all mods
    void SaveAllModsSilent();
    // 执行保存提示弹窗的指定选项（0=保存, 1=不保存, 2=取消）；返回 false 表示关闭菜单
    // Execute the selected save-prompt choice (0=Save, 1=Discard, 2=Cancel); returns false to close the menu
    bool ExecuteSavePromptChoice(int choice);
    // 统一处理关闭菜单请求（若存在未保存修改则弹出保存询问弹窗）；返回 false 表示立即关闭菜单
    // Unified menu-close request handler (opens save prompt when unsaved changes exist); returns false to close immediately
    bool RequestCloseMenu();
    // 按稳定的 mod_id 查询当前模组是否有未保存修改，避免注册表变化后快照数字下标指向其他模组
    // Query unsaved changes for the active mod by its stable mod_id, avoiding snapshot numeric indices
    // that may point at a different mod after registry changes
    bool ActiveModHasUnsavedChanges() const;

    // 打开游戏设置风格文件浏览/保存模态框
    // Open the game-settings-styled file browser / save dialog modal
    void OpenFileBrowserForRow(const DisplayRow& row);
    // 刷新文件浏览器当前目录的子目录与文件列表
    // Refresh the subdirectory and file entries for the file browser's current directory
    void RefreshFileBrowserEntries();
    void QueueFileBrowserIO(FileBrowserRequest request);
    void PollFileBrowserIO();
    // 执行文件浏览器确认选择（保存模式下检测覆盖并按需弹出覆盖确认框）
    // Execute file browser confirmation (in save mode, checks overwrite and opens confirm modal when needed)
    void CommitFileBrowserSelection();
    // 使用共享文本引擎编辑文件名，键鼠与手柄共用入口。
    // Edit a filename through the shared text engine for both mouse and gamepad activation.
    void BeginFileNameEdit();
    void BeginFileBrowserTextEdit(bool path);
    // 开始内置文本编辑的共用入口（数值、文本、颜色行、文件浏览器与搜索栏）
    // Shared entry point for starting a built-in text edit (number, text and color rows, file browser, search bar)
    void BeginTextEdit(std::string text, std::size_t rowIndex, bool multiline, bool numeric, bool hexColor,
                       bool resetKeyboardCursor);
    void CommitFileBrowserDirectory();
    // 最终提交选中的文件路径到对应设置项并关闭文件浏览器
    // Commit the final selected file path to the target setting item and close the file browser
    void CommitFileBrowserPath(const std::string& fullPath);
    // 执行通用确认弹窗选择（0 = 是/确认，1 = 否/取消）
    // Execute the generic confirm modal choice (0 = Yes/Confirm, 1 = No/Cancel)
    void ExecuteConfirmModalChoice(int choice);
    // 打开居中弹窗式设置搜索
    // Open the centered spotlight-style settings search modal
    void OpenSearchModal();
    // 跳转到搜索弹窗中选中的结果（模组或指定页签的设置项）并关闭搜索弹窗
    // Jump to the selected result in the search modal (mod or tab/item) and close the modal
    void JumpToSearchResult(std::size_t resultIndex);
    void ClearSearchQuery();
    // 选择器搜索与设置搜索共用清空语义，清空时保留编辑会话和输入法保护。
    // Picker and settings searches share clear semantics, preserving the editing session and IME protection.
    void ClearBrowserSearch();
    void CaptureModalExit(unsigned id);
    void CloseFileBrowser();
    // [GameHTML] modalmessage.thtml:18-26：盘符弹窗沿用共用退出快照与淡出。
    // [GameHTML] modalmessage.thtml:18-26: the drive modal shares exit snapshots and fading.
    void CloseDriveMenu();

    // 只在关闭时保存弹窗所需内容，避免逐帧复制整个设置列表。
    // Capture only the modal's required content on close, avoiding per-frame copies of the settings list.
    struct ModalExit {
        std::unique_ptr<UiModel> model;
        ULONGLONG started = 0;
        float initialAlpha = 1;
        MouseState mouse;
        float buttonAlpha = 1;
    };
    ModalExit m_modalExits[7];

    // 控制器只保留自身模块句柄与主题资源；文本格式由主题按语言字体栈创建。
    // The controller keeps only its own module handle and the theme; the theme builds text formats from the
    // language font stack.
    HMODULE         m_selfModule = nullptr;
    // 主题资源（画刷/文本格式）
    // Theme resources (brushes / text formats)
    UiTheme         m_theme;
    UiModel m_dialogModel;
    CrimsonDialogHandle m_dialogHandle = 0;
    bool m_dialogBlocking = false;
    ULONGLONG m_dialogStarted = 0;
    ULONGLONG m_dialogExitStarted = 0;
    float m_dialogExitAlpha = 1;
    MouseState m_dialogMouse;
    // [GameHTML] knowledgepanel2.html:386-424：知识弹窗保留分类文本、分区几何与上传后的模组图片。
    // [GameHTML] knowledgepanel2.html:386-424: knowledge popups retain the category text, section geometry and the uploaded mod image.
    KnowledgePanelLayout m_knowledgePanel;
    std::string m_dialogCategory;
    gfx::Bitmap* m_dialogImage = nullptr;
    // 视图状态模型
    // View state model
    bool m_hostSaveBannerPending = false;
    UiModel         m_model;
    RadialMenu      m_radial;
    bool m_radialReturnRequested = false;
    bool CanAddFocusedToRadial() const;
    bool AddFocusedToRadial();
    const struct RenderContext* m_currentContext = nullptr;
    MouseState m_frameMouse{};
    MouseClickEffect m_clickEffect;
    std::uint64_t m_frameNumber = 0;
    // 本次滑块拖动已修改数值，结束拖动时待自动保存
    // The current slider drag changed a value; auto-save is pending until the drag ends
    bool m_sliderDragSavePending = false;
    std::string m_customPageKey;
    struct PageNavigation {
        bool inDetail = false;
        std::string modId;
        std::string tabKey;
        std::size_t selectedRow = 0;
        float scroll = 0.0f;
    };
    PageNavigation m_pageNavigation;
    bool SelectPageTab(const std::string& modId, const std::string& tabKey, const std::string& langCode);
    void SyncHostControlsPage(const ActiveCustomPage& page, const std::string& langCode);
    bool LeaveHostControlsPage(bool closeMenu);
    // 自定义页面的返回处理：mod 自行打开的页面直接关闭菜单回游戏（淡出结束再关页面），
    // 从列表进入的页面仅关闭页面回到列表。返回 false 表示请求关闭整个菜单。
    // Back handling for custom pages: a mod-raised page closes the whole menu straight to the game
    // (page closes when the fade completes); a list-navigated page just closes back to the list.
    // Returns false when the whole menu should close.
    bool CloseCustomPageForBack();
    float m_frameSeconds = 0;

    // 以下成员位于 m_frameSeconds 之后以保持前缀布局锁不变
    // Members below follow m_frameSeconds to preserve the prefix layout lock
    KeyguidePress m_guidePress;
    std::size_t   m_pressedButtonRowIndex = SIZE_MAX;
    ULONGLONG     m_pressedButtonRowTick = 0;
    const RenderContext* m_activeRenderContext = nullptr;
    EmbeddedControlSession m_embeddedControls;
    bool m_embeddedDraggingSlider = false;
    bool m_embeddedCapturing = false;
    bool m_embeddedEditing = false;
    DisplayRow m_embeddedCaptureRow{};
    DisplayRow m_embeddedEditRow{};
    std::string m_embeddedDragModId;
    std::string m_embeddedDragTabKey;
    std::string m_embeddedDragItemKey;
    std::string m_activeCustomTabModId;
    std::string m_activeCustomTabKey;
    RegisteredCustomPageBinding m_activeCustomTabBinding{};
    bool m_activeCustomTabEntered = false;
    // 上一帧页签动画所属的页面上下文：用于识别模组列表与模组页面、不同模组或子页之间的切换，
    // 避免两端都停在 activeTabIndex==0 时漏掉页签切换动画。
    // Previous frame's page context for tab animations: detects transitions between the mod menu
    // and mod pages, across different mods, or into child pages even when both use activeTabIndex == 0.
    bool m_animLastInDetail = false;
    bool m_animLastHostControlsPage = false;
    std::string m_animLastModId;
    // 仅在同一页签栏内切换页签时才播放页签标题选中动画；进入页面或首帧默认选中的页签直接处于选中态
    // Play the tab-header checked animation only when switching tabs within the same bar; default-selected tabs on page entry or first frame start settled
    bool m_tabHeaderAnimActive = false;

    std::optional<RegisteredCustomPageBinding> ActiveCustomTabBinding() const;
    void SyncCustomTabLifecycle(const std::optional<RegisteredCustomPageBinding>& current,
                                const std::string& modId, const std::string& tabKey);
    bool ProcessEmbeddedControlInputs(const std::vector<OverlayAction>& actions, const MouseState& mouse,
                                      const std::string& langCode);
    void AdjustEmbeddedControlValue(DisplayRow& row, const std::string& tabKey, int direction);
    void ActivateEmbeddedControl(DisplayRow& row, const std::string& tabKey);
    void SetEmbeddedSliderFromMouseX(DisplayRow& row, const std::string& tabKey, float virtualMouseX);

    // 布局锁（两个配置都会编译）：无守卫前缀的偏移锁定为生产配置。CMM_UNIT_TESTS 数据成员一律置于类尾，
    // 因此带与不带该宏编译时前缀完全一致；任何把守卫成员移回类中、或改动前缀的改动都会让断言失败。
    // Layout lock (compiled in BOTH configurations): the unguarded prefix offsets are locked to the production
    // configuration. CMM_UNIT_TESTS data members live at the end of the class, so the prefix is identical with
    // and without the macro; moving a guarded member back into the middle, or changing the prefix, fails these
    // asserts. Offsets are MSVC x64 values — update them deliberately when the prefix legitimately changes.
    static void VerifyPrefixLayoutLock() noexcept {
        static_assert(offsetof(UiController, m_selfModule) == 560,
            "UiController prefix layout changed: keep CMM_UNIT_TESTS members at the class end and update this lock deliberately");
        // 轮盘保存按下时的图标矩形和贴图，前缀增加 16 字节。
        // Saving the pressed wheel icon rectangle and sprite adds 16 bytes to the prefix.
        static_assert(offsetof(UiController, m_frameSeconds) == 13616,
            "UiController prefix layout changed: keep CMM_UNIT_TESTS members at the class end and update this lock deliberately");
#ifdef CMM_UNIT_TESTS
        static_assert(offsetof(UiController, m_openHomepageForTests) > offsetof(UiController, m_frameSeconds),
            "CMM_UNIT_TESTS data members must stay at the end of UiController so both configurations share one prefix layout");
#endif
    }

#ifdef CMM_UNIT_TESTS
    // 测试替换系统启动入口，避免单元测试实际启动浏览器。必须留在类尾（见上方布局锁）。
    // Tests replace shell dispatch so unit tests never launch a real browser. Must stay at the class end (see
    // the layout lock above).
    void (*m_openHomepageForTests)(const std::wstring&) = nullptr;
    // 测试可替换帧时钟，用假时间验证悬停延迟与淡入。同上，必须留在类尾。
    // Tests may replace the frame clock to verify hover delays and fades with fake time. Likewise last.
    ULONGLONG (*m_clockForTests)() = nullptr;
#endif
};

} // namespace cmm::ui
