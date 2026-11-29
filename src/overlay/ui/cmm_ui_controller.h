#pragma once

#include "cmm_ui_model.h"
#include "cmm_ui_theme.h"
#include "cmm_ui_click_effect.h"

#include <d2d1_1.h>
#include <dwrite.h>
#include <windows.h>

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

    // 初始化主题与模型（渲染目标、DWrite 工厂、自身模块句柄）
    // Initialize theme and model (render target, DWrite factory, own module handle)
    bool Initialize(ID2D1RenderTarget* dc, IDWriteFactory* dwriteFactory, HMODULE selfModule);
    // 释放全部 UI 资源
    // Release all UI resources
    void Release();

    // 渲染一帧：布局 -> 输入 -> 重建视图 -> 组件绘制；返回 false 表示请求关闭菜单
    // Render one frame: layout -> input -> rebuild view -> widget drawing; returns false to request closing the menu
    bool RenderFrame(ID2D1RenderTarget* dc, float screenWidth, float screenHeight,
                     const std::string& currentLanguage);

    // [GameHTML] modalmessage.thtml:34-60：独立模态层先阻断下层输入，再复用原生弹窗绘制。
    // [GameHTML] modalmessage.thtml:34-60: standalone modals block underlying input and reuse native dialog rendering.
    void SetDialogBlocking(bool blocking);
    void RenderDialog(ID2D1RenderTarget* dc, float width, float height, const std::string& language);
    bool HasDialogVisual() const noexcept { return m_dialogModel.confirmModal.active; }
    // 非模态通知在菜单关闭时也绘制于最上层；从不读取、消费或阻断输入。
    // Non-modal toasts render topmost even while the menu is closed; they never read, consume or block input.
    void RenderToasts(ID2D1RenderTarget* dc, float width, float height, const std::string& language);
    void RenderToastsAt(ID2D1RenderTarget* dc, float width, float height, const std::string& language, ULONGLONG now);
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
    IDWriteFactory* GetDWriteFactory() const noexcept { return m_dwriteFactory; }

#ifdef CMM_UNIT_TESTS
    friend struct NativeInputTestAccess;
    friend struct DialogExitTestAccess;
    friend struct RestartRequiredTestAccess;
    friend struct BindingStepTestAccess;
    friend struct NativeClickEffectTestAccess;
    friend struct ControlRefinementTestAccess;
    friend struct ModHomepageTestAccess;
    friend struct AudioInputTestAccess;
    // 测试只读视图，用于验证输入路由、模态状态与响应式布局。
    // Read-only test view for input routing, modal state and responsive-layout assertions.
    const UiModel& GetModelForTests() const noexcept { return m_model; }
#endif

    // 主题访问器
    // Theme accessor
    const UiTheme& GetTheme() const noexcept { return m_theme; }

    // 自绘文本框复用当前帧上下文与全局输入焦点。
    // Custom text fields reuse the current frame context and global input focus.
    std::uint32_t DrawExternalTextEditor(const std::shared_ptr<ExternalTextEditor>& editor, ID2D1RenderTarget* dc,
                                         const D2D1_RECT_F& bounds, const CrimsonTextEditorStyle* style);

#ifdef CMM_UNIT_TESTS
    UiModel& TestModel() noexcept { return m_model; }
    UiModel& TestDialogModel() noexcept { return m_dialogModel; }
#endif

private:
    // 按当前列表焦点或详情页模组解析网址，统一键盘、手柄与鼠标入口。
    // Resolve the focused list entry or detail-page mod URL for keyboard, gamepad and mouse actions.
    std::string CurrentModHomepageUrl(const std::string& langCode) const;
    void OpenCurrentModHomepage(const std::string& langCode);
#ifdef CMM_UNIT_TESTS
    // 测试替换系统启动入口，避免单元测试实际启动浏览器。
    // Tests replace shell dispatch so unit tests never launch a real browser.
    void (*m_openHomepageForTests)(const std::wstring&) = nullptr;
#endif
    // 按视口度量与设备计算本帧布局（1920x1080 设计坐标）
    // Compute this frame's layout from the viewport metrics and device (1920x1080 design coordinates)
    void ComputeLayout(const ViewportMetrics& vp, InputDevice dev, const std::string& langCode);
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
    bool ProcessTabActions(std::vector<OverlayAction>& actions, MouseState& mouse);

    // 删除当前选区文本
    // Delete the current selection
    void DeleteSelectedText();
    // 在光标处插入 UTF-8 文本（受最大长度限制）
    // Insert UTF-8 text at the caret (clamped to maxLen)
    void InsertTextAtCaret(const std::string& utf8, std::size_t maxLen);
    // 垂直移动光标（可扩展选区）
    // Move the caret vertically (optionally extending the selection)
    void MoveCaretVertical(int lineDelta, bool extendSelection);
    D2D1_RECT_F EditingTextRect() const;
    // 用 DirectWrite 命中测试把虚拟鼠标坐标映射为 UTF-8 字节偏移（支持单行与多行鼠标点击定位与拖拽选区）
    // Map virtual mouse coordinates to a UTF-8 byte offset via DirectWrite HitTestPoint (for single- and multi-line click/drag selection)
    std::size_t HitTestTextByteOffset(const std::string& utf8, const D2D1_RECT_F& textRect,
                                      float mouseX, float mouseY, float scrollY, bool multiline) const;

    // 按方向调整行值（开关/枚举/滑块/数字等）
    // Adjust a row's value in the given direction (toggle/enum/slider/number etc.)
    void AdjustRowValue(DisplayRow& row, int direction);
    // 用虚拟鼠标 X 坐标设置滑块值
    // Set the slider value from the virtual mouse X coordinate
    void SetSliderFromMouseX(DisplayRow& row, float virtualMouseX);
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

    // 打开游戏设置风格文件浏览/保存模态框
    // Open the game-settings-styled file browser / save dialog modal
    void OpenFileBrowserForRow(const DisplayRow& row);
    // 刷新文件浏览器当前目录的子目录与文件列表
    // Refresh the subdirectory and file entries for the file browser's current directory
    void RefreshFileBrowserEntries();
    // 执行文件浏览器确认选择（保存模式下检测覆盖并按需弹出覆盖确认框）
    // Execute file browser confirmation (in save mode, checks overwrite and opens confirm modal when needed)
    void CommitFileBrowserSelection();
    // 使用共享文本引擎编辑文件名，键鼠与手柄共用入口。
    // Edit a filename through the shared text engine for both mouse and gamepad activation.
    void BeginFileNameEdit();
    void BeginFileBrowserTextEdit(bool path);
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

    IDWriteFactory* m_dwriteFactory = nullptr;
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
    // 每条可见通知的排版缓存与当前纵向位置，用于平滑补位。
    // Per-toast layout cache and current vertical position, used to slide the stack smoothly.
    struct ToastSlot {
        std::uint64_t id = 0, revision = 0;
        std::wstring mod, title, text;
        float height = 0, y = 0;
    };
    std::vector<ToastSlot> m_toastSlots;
    ULONGLONG m_toastTick = 0;
    // 视图状态模型
    // View state model
    UiModel         m_model;
    const struct RenderContext* m_currentContext = nullptr;
    MouseState m_frameMouse{};
    MouseClickEffect m_clickEffect;
    std::uint64_t m_frameNumber = 0;
    std::string m_customPageKey;
    float m_frameSeconds = 0;
};

} // namespace cmm::ui
