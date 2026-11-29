#pragma once

#include "cmm_tsf_ime.h"
#include "cmm_binding_filter.h"

#include <windows.h>
#include <xinput.h>

#include <atomic>
#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

// 本文件：OverlayInput 统一输入控制器声明 —— 游戏窗口 WndProc 子类化、IAT 输入屏蔽、键盘/鼠标/手柄与线程安全 IME 输入
// This file: declares the OverlayInput unified input controller — game-window WndProc subclassing, IAT input suppression, keyboard/mouse/gamepad and thread-safe IME input.

namespace cmm {

// 输入设备类型
// Input device type
enum class InputDevice : std::uint8_t {
    // 键盘鼠标
    // Keyboard & mouse
    KeyboardMouse = 0,
    // 手柄
    // Gamepad
    Gamepad
};

// 叠加层动作（由输入采样翻译成的高层动作）
// Overlay actions (high-level actions translated from input sampling)
enum class OverlayAction : std::uint16_t {
    // 无动作
    // No action
    None = 0,
    // 切换菜单开关
    // Toggle the menu open/closed
    ToggleOpen,
    // 返回或关闭
    // Go back or close
    BackOrClose,
    // 向上导航
    // Navigate up
    NavUp,
    // 向下导航
    // Navigate down
    NavDown,
    // 向左导航
    // Navigate left
    NavLeft,
    // 向右导航
    // Navigate right
    NavRight,
    // 激活当前项
    // Activate the current item
    Activate,
    // 恢复默认值
    // Reset to the default value
    ResetDefault,
    // 保存设置
    // Save settings
    SaveSettings,
    // 上一个页签
    // Previous tab
    PrevTab,
    // 下一个页签
    // Next tab
    NextTab,
    // 打开设置搜索框（Ctrl+F）
    // Open settings search bar (Ctrl+F)
    Search,
    ImePreviousPage,
    ImeNextPage,
    VirtualBackspace,
    VirtualAlternate,
    // 编辑文件浏览器目录路径。
    // Edit the file browser directory path.
    EditPath,
    // 在默认浏览器打开当前模组的外部主页。
    // Open the current mod's external homepage in the default browser.
    OpenModHomepage,
    // 轮盘快捷菜单按键或手柄组合刚按下（上升沿）。
    // The radial quick menu key or pad combo was just pressed (rising edge).
    RadialTrigger
};

// 鼠标状态快照（由窗口消息采集，供 UI 每帧消费并清空事件位）
// Mouse state snapshot (collected from window messages, consumed and event-cleared by the UI each frame)
struct MouseState {
    // 点击位置独立于本帧末尾的鼠标位置，单个原生特效只需保留最新一次按下。
    // Keep the click position separate from the final pointer position; the single native effect needs only the latest press.
    struct ClickEffectEvent {
        float x = 0;
        float y = 0;
        ULONGLONG tick = 0;
        bool pending = false;
    } clickEffect;
    float x = 0.0f;
    float y = 0.0f;
    bool  valid = false;
    bool  moved = false;
    bool  leftDown = false;
    bool  leftClicked = false;
    unsigned clickCount = 0;
    bool shiftHeld = false;
    bool  leftReleased = false;
    bool  rightClicked = false;
    float wheelDelta = 0.0f;
};

// 按键绑定捕获模式
// Keybind capture mode
enum class KeybindCaptureMode : std::uint8_t {
    // 仅捕获键盘
    // Keyboard only
    KeyboardOnly = 0,
    // 仅捕获手柄
    // Gamepad only
    GamepadOnly
};

// 按键绑定捕获结果
// Keybind capture result
struct KeybindCaptureResult {
    bool        completed = false;
    bool        cancelled = false;
    std::string bindingStr; // 空字符串表示清除绑定
                            // Empty string means clearing the binding
};

// 文本编辑按键动作（支持单行/多行导航、选区与剪贴板）
// Text-editing key actions (single/multi-line navigation, selection and clipboard support)
enum class TextKeyAction : std::uint8_t {
    Backspace = 0,
    Delete,
    MoveLeft,
    MoveRight,
    MoveUp,
    MoveDown,
    Home,
    End,
    InsertNewline,
    SelectAll,
    Copy,
    Cut,
    Paste,
    Confirm,
    Cancel,
    InsertText,
    Undo,
    Redo
};

// 单次文本编辑按键事件
// Single text-edit key event
struct TextKeyEvent {
    TextKeyAction action = TextKeyAction::Confirm;
    bool          shiftHeld = false;
    bool          ctrlHeld = false;
    std::string   text;
};

// Present 叠加层统一输入控制器：负责游戏窗口 WndProc 子类化、IAT 输入屏蔽、键盘/鼠标/手柄/线程安全 IME 输入
// Unified input controller for the Present overlay: game-window WndProc subclassing, IAT input suppression, keyboard/mouse/gamepad/thread-safe IME input
class OverlayInput {
public:
    // 单例访问器
    // Singleton accessor
    static OverlayInput& Instance();

    // 子类化游戏窗口以接收输入消息
    // Subclass the game window to receive input messages
    void AttachToWindow(HWND gameHwnd);
    // 恢复原 WndProc 并解除子类化
    // Restore the original WndProc and remove the subclass
    void DetachFromWindow();

    // 设置菜单开启状态（开启时屏蔽游戏输入）
    // Set menu-open state (game input is suppressed while open)
    void SetMenuOpen(bool open);
    bool IsMenuOpen() const noexcept { return m_menuOpen.load(std::memory_order_acquire); }

    // 每帧输入采样（键盘热键、手柄轮询、鼠标光标回退）
    // Per-frame input sampling (keyboard hotkeys, gamepad polling, mouse cursor fallback)
    void UpdateFrame();
    // 测试叠加层使用真实 XInput 状态处理器，包括按住、录制和文本编辑。
    // The test overlay uses the real XInput state processor, including holds, binding capture and text editing.
    void SetVirtualGamepadState(const XINPUT_GAMEPAD& gamepad);
    // 处理一条 Win32 消息；返回 true 表示已消费该消息
    // Handle one Win32 message; returns true when the message was consumed
    bool HandleWin32Message(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    // 取出并清空本帧累积的待处理动作队列
    // Drain and clear the pending action queue accumulated this frame
    std::vector<OverlayAction> ConsumePendingActions();
    // 待处理的菜单开关优先于模组热键，避免打开菜单的同一次按键穿透。
    // Pending menu toggles take priority over mod hotkeys so the press opening the menu cannot leak through.
    bool HasPendingMenuToggle() const;
    struct ShortcutPress { std::uint32_t code; bool gamepad; };
    std::vector<ShortcutPress> ConsumeShortcutPresses();
    OverlayAction ConsumePendingAction();
    // 取出鼠标状态快照并清空其中的事件位
    // Take the mouse state snapshot and clear its event bits
    MouseState GetMouseStateAndClearEvents();

    // 文本编辑事件集合（追加文本、按键事件、IME 组合状态）
    // Text-edit event set (appended text, key events, IME composition state)
    struct TextEditEvents {
        std::string               appendedUtf8;
        std::vector<TextKeyEvent> keyEvents;
        int                       backspaceCount = 0; // 兼容旧单测字段
                                                    // Legacy single-test compatibility field
        bool                      confirm = false;
        bool                      cancel = false;
        // IME 组合状态与 TSF/IMM32 候选词快照
        // IME composition state and TSF/IMM32 candidate snapshot
        std::string               imeComposition;
        std::string               imeCommitted;
        int                       imeCursorPos = -1;
        bool                      imeActive = false;
        ImeCandidateSnapshot      imeCandidates{};
    };

    // 线程安全切换文本编辑态（通过 PostMessage 切回窗口线程操作 IMM32，避免跨线程崩溃）
    // Thread-safely toggle text-editing state (switches back to the window thread via PostMessage to touch IMM32, avoiding cross-thread crashes)
    void SetTextEditing(bool editing, bool multiline = false);
    bool IsTextEditing() const noexcept { return m_textEditing.load(std::memory_order_acquire); }
    // 更新 IME 候选窗定位（客户区物理像素坐标）
    // Update IME candidate-window position (client-area physical pixel coordinates)
    void SetImeCaretClientPos(int clientX, int clientY, int lineHeight);
    // 取出并清空文本编辑事件
    // Drain and clear text-edit events
    TextEditEvents ConsumeTextEditEvents();

    // 虚拟输入排入窗口线程，使用同一个 TSF 文档与输入隔离边界。
    // Queue virtual input on the window thread using one TSF document and the existing input isolation boundary.
    bool QueueVirtualKey(UINT key, wchar_t fallback = 0, bool shift = false);
    bool QueueVirtualCharacter(wchar_t character);
    void SelectImeCandidate(std::uint32_t absoluteIndex);
    void BrowseImeCandidate(std::uint32_t absoluteIndex, bool previous);
    void SetVirtualImeEnabled(bool enabled);
    void SelectInputMethod(std::uint32_t id);
    void RefreshInputMethods();
    bool VirtualImeEnabled() const { return m_virtualImeEnabled.load(std::memory_order_acquire); }


    // 剪贴板 UTF-8 读写辅助（用于 Ctrl+C / Ctrl+V / Ctrl+X）
    // Clipboard UTF-8 read/write helpers (used by Ctrl+C / Ctrl+V / Ctrl+X)
    static std::string ReadClipboardUtf8(HWND owner);
    static bool WriteClipboardUtf8(HWND owner, const std::string& utf8);

    // 开始按键绑定捕获（键盘或手柄）
    // Start keybind capture (keyboard or gamepad)
    void StartKeybindCapture(KeybindCaptureMode mode = KeybindCaptureMode::KeyboardOnly, const BindingFilter& filter = {});
    bool AcceptsCapturedBinding(bool gamepad,std::uint32_t code) const;
    // 取消按键绑定捕获
    // Cancel keybind capture
    void CancelKeybindCapture();
    bool IsCapturingKeybind() const noexcept { return m_capturingKeybind.load(std::memory_order_acquire); }
    KeybindCaptureMode GetKeybindCaptureMode() const noexcept { return m_captureMode.load(std::memory_order_acquire); }
    // 取出并清空捕获结果
    // Drain and clear the capture result
    KeybindCaptureResult ConsumeKeybindCaptureResult();

    // 当前活动输入设备
    // Currently active input device
    InputDevice GetActiveDevice() const noexcept { return m_activeDevice.load(std::memory_order_acquire); }
    // 长按确认读取真实持续状态；位 0 为键盘，位 1 为手柄，不依赖强制显示的设备类型。
    // Hold confirmation reads sustained physical state: bit 0 is keyboard and bit 1 is gamepad, independent of forced UI device.
    unsigned HeldActionSources(OverlayAction action) const noexcept;
    // 文本确认分别标记 Enter、Tab 和 Start；多行模式禁止 Enter 触发保存。
    // Text confirmation separates Enter, Tab and Start; multiline mode excludes Enter from saving.
    unsigned HeldTextConfirmSources() const noexcept;
    void SetActiveDevice(InputDevice dev) noexcept { m_activeDevice.store(dev, std::memory_order_release); }

    // 重置全部输入状态
    // Reset all input state
    void Reset();
    HWND GetAttachedWindow() const noexcept { return m_attachedHwnd.load(std::memory_order_acquire); }

    // 设置菜单开关的自定义绑定（键盘串 + 手柄掩码）
    // Set custom toggle bindings (keyboard string + gamepad mask)
    void SetToggleBindings(std::string_view keyBinding, std::string_view padBinding);
    // 判断虚拟键码是否匹配开关绑定
    // Whether the virtual key matches the toggle binding
    bool MatchesToggleKey(UINT vk) const noexcept;
    std::uint32_t GetTogglePadMask() const noexcept { return m_togglePadMask.load(std::memory_order_acquire); }

    // 轮盘快捷菜单绑定（空串表示该侧不触发）；与菜单开关键相同的绑定让位给菜单开关。
    // Radial quick menu bindings (an empty string disables that side); a binding equal to the menu toggle yields to the toggle.
    void SetRadialBindings(std::string_view keyBinding, std::string_view padBinding);
    bool MatchesRadialKey(UINT vk) const noexcept;
    std::uint32_t GetRadialPadMask() const noexcept { return m_radialPadMask.load(std::memory_order_acquire); }
    // 轮盘打开期间由叠加层置位：允许再次按下触发键产生 RadialTrigger 以关闭轮盘。
    // Set by the overlay while the radial is open: lets another trigger press emit RadialTrigger to close it.
    void SetRadialActive(bool active) noexcept { m_radialActive.store(active, std::memory_order_release); }
    bool IsRadialActive() const noexcept { return m_radialActive.load(std::memory_order_acquire); }
    // 触发键或手柄组合当前是否仍被按住（游戏窗口在前台时）。
    // Whether the trigger key or pad combo is still held (while the game window is foreground).
    bool IsRadialTriggerHeld() const noexcept {
        return m_radialKeyHeld.load(std::memory_order_acquire) || m_radialPadHeld.load(std::memory_order_acquire);
    }
    // 每帧键盘触发键状态（UpdateFrame 读取物理键后调用；单测可直接驱动）。
    // Per-frame keyboard trigger state (called by UpdateFrame with the physical key; unit tests may drive it directly).
    void ProcessRadialKeyState(bool keyDown, bool foreground);
    // 最近一帧偏移更大的摇杆方向，范围 -1..1，Y 轴向上为正。
    // Direction of the more deflected stick in the latest frame, -1..1 with Y pointing up.
    struct StickVector { float x = 0.0f; float y = 0.0f; };
    StickVector GetRadialStick() const noexcept {
        return { m_radialStickX.load(std::memory_order_acquire), m_radialStickY.load(std::memory_order_acquire) };
    }

private:
    OverlayInput() = default;
    ~OverlayInput() { DetachFromWindow(); }

    // WndProc 子类化回调
    // Subclassed WndProc callback
    static LRESULT CALLBACK SubclassWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    // 压入一个待处理动作（线程安全）
    // Push a pending action (thread-safe)
    void PushAction(OverlayAction action);
    // 轮询 XInput 手柄状态并翻译为动作
    // Poll XInput gamepad state and translate it into actions
    void UpdateGamepad();
    void ProcessGamepadState(const XINPUT_STATE& state);
    std::atomic<bool> m_virtualGamepadActive{false};
    // 菜单打开时的鼠标光标回退采样
    // Mouse cursor fallback sampling while the menu is open
    void UpdateCursorFallback();
    // 在窗口线程同步 IME 开关状态
    // Synchronize IME on/off state on the window thread
    void SyncImeOnWindowThread(HWND hwnd);
    // 在窗口线程更新 IME 候选窗位置
    // Update the IME candidate-window position on the window thread
    void UpdateImeCandidatePositionOnWindowThread(HWND hwnd);
    // 处理 IMM32 IME 消息；返回 true 表示已处理
    // Handle IMM32 IME messages; returns true when handled
    void ProcessVirtualKeyOnWindowThread(HWND window, UINT key, wchar_t fallback, bool shift);
    bool HandleImeMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* outResult);

    // 安装游戏输入屏蔽（IAT 钩子）
    // Install game-input suppression (IAT hooks)
    void InstallGameInputSuppression();
    // 卸载游戏输入屏蔽
    // Remove game-input suppression
    void UninstallGameInputSuppression();

    mutable std::mutex           m_mutex;
    std::atomic<bool>            m_menuOpen{false};
    std::atomic<bool>            m_textEditing{false};
    std::atomic<bool>            m_virtualImeEnabled{false};
    std::atomic<unsigned>        m_editSession{0};
    std::atomic<bool>            m_textMultiline{false};
    std::atomic<unsigned> m_editModifiers{0};
    std::atomic<bool>            m_capturingKeybind{false};
    std::atomic<KeybindCaptureMode> m_captureMode{KeybindCaptureMode::KeyboardOnly};
    std::atomic<InputDevice>     m_activeDevice{InputDevice::KeyboardMouse};
    std::atomic<unsigned>        m_holdKeys{0};
    std::atomic<unsigned>        m_holdPad{0};
    std::atomic<HWND>            m_attachedHwnd{nullptr};
    // 原始窗口过程与保存的光标
    // Original window procedure and saved cursor
    WNDPROC                      m_origWndProc = nullptr;
    HCURSOR                      m_savedCursor = nullptr;

    // 线程安全 IME 同步状态（由渲染线程写入，窗口线程消费）
    // Thread-safe IME sync state (written by the render thread, consumed by the window thread)
    std::atomic<int>             m_imeCaretX{0};
    std::atomic<int>             m_imeCaretY{0};
    std::atomic<int>             m_imeLineH{24};
    std::atomic<bool>            m_imePosDirty{false};
    // 若游戏原本解绑了 IMM 上下文，记录是否由我们在编辑期间临时恢复默认上下文（仅窗口线程访问）
    // Whether we temporarily restored the default IMM context while editing because the game detached it (window thread only)
    bool                         m_restoredDefaultImc = false;

    // 受互斥锁保护的待消费队列与状态
    // Pending queues and state protected by the mutex
    std::vector<OverlayAction>   m_pendingActions;
    // 输入回调使用固定队列，只有渲染端消费时复制事件。
    // Input callbacks use a fixed queue; events are copied only by the rendering consumer.
    std::array<ShortcutPress, 32> m_shortcutPresses{};
    std::size_t m_shortcutPressCount = 0;
    MouseState                   m_mouseState{};
    TextEditEvents               m_textEvents{};
    wchar_t                     m_pendingHighSurrogate = 0;
    ULONGLONG                   m_lastTextClickTick = 0;
    POINT                       m_lastTextClickPos{};
    unsigned                    m_textClickCount = 0;
    BindingFilter m_captureFilter;
    KeybindCaptureResult         m_keybindResult{};

    // IME 持续组合串（在两次 WM_IME_COMPOSITION 之间保持）
    // Ongoing IME composition string (persisted between WM_IME_COMPOSITION messages)
    std::string                  m_imeComp;
    std::string                  m_imePendingCommit;
    int                          m_imeCursorPos = -1;
    bool                         m_imeActive = false;

    // 上一帧的按键状态（用于边沿检测与 WndProc 冲突兜底）
    // Previous-frame key states (used for edge detection and WndProc-conflict fallback)
    bool                         m_prevF5Down = false;
    bool                         m_prevEscDown = false;
    ULONGLONG                    m_toggleRisingTick = 0;
    ULONGLONG                    m_escRisingTick = 0;
    bool                         m_toggleFallbackFired = false;
    bool                         m_escFallbackFired = false;
    std::atomic<ULONGLONG>       m_lastWndProcToggleTick{0};
    std::atomic<ULONGLONG>       m_lastWndProcEscTick{0};
    std::atomic<ULONGLONG>       m_lastPollToggleTick{0};
    std::atomic<ULONGLONG>       m_lastPollEscTick{0};
    bool                         m_prevToggleComboDown = false;
    // 菜单开关绑定：键盘虚拟键码 + 修饰键
    // Menu toggle binding: keyboard VK code + modifiers
    std::atomic<std::uint32_t>   m_toggleKeyCode{VK_F5};
    std::atomic<std::uint32_t>   m_toggleKeyMods{0};
    // 菜单开关手柄组合键掩码（默认 LB + Back）
    // Menu toggle gamepad combo mask (default LB + Back)
    std::atomic<std::uint32_t>   m_togglePadMask{XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_BACK};
    // 上一帧手柄按键/扳机值（用于边沿与持续导航）
    // Previous-frame gamepad buttons/triggers (for edge detection and hold-to-repeat navigation)
    WORD                         m_prevGamepadButtons = 0;
    BYTE                         m_prevLeftTrigger = 0;
    BYTE                         m_prevRightTrigger = 0;
    // 导航持续重复状态：方向、起始节拍与上次重复节拍
    // Navigation auto-repeat state: direction, start tick and last repeat tick
    int                          m_lastNavDir = 0;
    ULONGLONG                    m_navHoldStartTick = 0;
    ULONGLONG                    m_lastNavRepeatTick = 0;

    // 手柄绑定捕获期间记录到的峰值掩码与捕获起始节拍
    // Peak mask recorded during gamepad bind capture and capture start tick
    std::uint32_t                m_capturePadPeakMask = 0;
    ULONGLONG                    m_captureStartTick = 0;
    // 轮盘快捷菜单绑定与触发状态（默认 F6 与 RB + View）
    // Radial quick menu bindings and trigger state (default F6 and RB + View)
    std::atomic<std::uint32_t>   m_radialKeyCode{VK_F6};
    std::atomic<std::uint32_t>   m_radialKeyMods{0};
    std::atomic<std::uint32_t>   m_radialPadMask{XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_RIGHT_SHOULDER};
    std::atomic<bool>            m_radialActive{false};
    std::atomic<bool>            m_radialKeyHeld{false};
    std::atomic<bool>            m_radialPadHeld{false};
    std::atomic<float>           m_radialStickX{0.0f};
    std::atomic<float>           m_radialStickY{0.0f};
    bool                         m_prevRadialKeyDown = false;
    bool                         m_prevRadialPadDown = false;
    bool RadialEdgeAllowed() const noexcept;

    // 待确认的单键修饰键按下状态（用于支持单独 Shift / Ctrl / Alt 绑定录制）
    // Pending modifier key pressed state (supports capturing standalone Shift / Ctrl / Alt)
    std::atomic<UINT>            m_pendingModifierVk{0};
};

} // namespace cmm
