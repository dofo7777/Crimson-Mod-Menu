#pragma once

#include <windows.h>
#include <xinput.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace cmm {

enum class InputDevice : std::uint8_t {
    KeyboardMouse = 0,
    Gamepad
};

enum class OverlayAction : std::uint16_t {
    None = 0,
    ToggleOpen,
    BackOrClose,
    NavUp,
    NavDown,
    NavLeft,
    NavRight,
    Activate,
    ResetDefault,
    SaveSettings,
    PrevTab,
    NextTab
};

struct MouseState {
    float x = 0.0f;
    float y = 0.0f;
    bool  valid = false;
    bool  moved = false;
    bool  leftDown = false;
    bool  leftClicked = false;
    bool  leftReleased = false;
    bool  rightClicked = false;
    float wheelDelta = 0.0f;
};

enum class KeybindCaptureMode : std::uint8_t {
    KeyboardOnly = 0,
    GamepadOnly
};

struct KeybindCaptureResult {
    bool        completed = false;
    bool        cancelled = false;
    std::string bindingStr; // 空字符串表示清除绑定
};

// 文本编辑按键动作（支持单行/多行导航、选区与剪贴板）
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
    Cancel
};

struct TextKeyEvent {
    TextKeyAction action = TextKeyAction::Confirm;
    bool          shiftHeld = false;
};

// Present 叠加层统一输入控制器：负责游戏窗口 WndProc 子类化、IAT 输入屏蔽、键盘/鼠标/手柄/线程安全 IME 输入
class OverlayInput {
public:
    static OverlayInput& Instance();

    void AttachToWindow(HWND gameHwnd);
    void DetachFromWindow();

    void SetMenuOpen(bool open);
    bool IsMenuOpen() const noexcept { return m_menuOpen.load(std::memory_order_acquire); }

    void UpdateFrame();
    bool HandleWin32Message(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    std::vector<OverlayAction> ConsumePendingActions();
    OverlayAction ConsumePendingAction();
    MouseState GetMouseStateAndClearEvents();

    struct TextEditEvents {
        std::string               appendedUtf8;
        std::vector<TextKeyEvent> keyEvents;
        int                       backspaceCount = 0; // 兼容旧单测字段
        bool                      confirm = false;
        bool                      cancel = false;
        // IME 组合状态
        std::string               imeComposition;
        std::string               imeCommitted;
        int                       imeCursorPos = -1;
        bool                      imeActive = false;
    };

    // 线程安全切换文本编辑态（通过 PostMessage 切回窗口线程操作 IMM32，避免跨线程崩溃）
    void SetTextEditing(bool editing, bool multiline = false);
    bool IsTextEditing() const noexcept { return m_textEditing.load(std::memory_order_acquire); }
    // 更新 IME 候选窗定位（客户区物理像素坐标）
    void SetImeCaretClientPos(int clientX, int clientY, int lineHeight);
    TextEditEvents ConsumeTextEditEvents();

    // 剪贴板 UTF-8 读写辅助（用于 Ctrl+C / Ctrl+V / Ctrl+X）
    static std::string ReadClipboardUtf8(HWND owner);
    static void WriteClipboardUtf8(HWND owner, const std::string& utf8);

    void StartKeybindCapture(KeybindCaptureMode mode = KeybindCaptureMode::KeyboardOnly);
    void CancelKeybindCapture();
    bool IsCapturingKeybind() const noexcept { return m_capturingKeybind.load(std::memory_order_acquire); }
    KeybindCaptureMode GetKeybindCaptureMode() const noexcept { return m_captureMode.load(std::memory_order_acquire); }
    KeybindCaptureResult ConsumeKeybindCaptureResult();

    InputDevice GetActiveDevice() const noexcept { return m_activeDevice.load(std::memory_order_acquire); }
    void SetActiveDevice(InputDevice dev) noexcept { m_activeDevice.store(dev, std::memory_order_release); }

    void Reset();
    HWND GetAttachedWindow() const noexcept { return m_attachedHwnd.load(std::memory_order_acquire); }

    void SetToggleBindings(std::string_view keyBinding, std::string_view padBinding);
    bool MatchesToggleKey(UINT vk) const noexcept;
    std::uint32_t GetTogglePadMask() const noexcept { return m_togglePadMask.load(std::memory_order_acquire); }

private:
    OverlayInput() = default;
    ~OverlayInput() { DetachFromWindow(); }

    static LRESULT CALLBACK SubclassWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void PushAction(OverlayAction action);
    void UpdateGamepad();
    void UpdateCursorFallback();
    void SyncImeOnWindowThread(HWND hwnd);
    void UpdateImeCandidatePositionOnWindowThread(HWND hwnd);
    bool HandleImeMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* outResult);

    void InstallGameInputSuppression();
    void UninstallGameInputSuppression();

    mutable std::mutex           m_mutex;
    std::atomic<bool>            m_menuOpen{false};
    std::atomic<bool>            m_textEditing{false};
    std::atomic<bool>            m_textMultiline{false};
    std::atomic<bool>            m_capturingKeybind{false};
    std::atomic<KeybindCaptureMode> m_captureMode{KeybindCaptureMode::KeyboardOnly};
    std::atomic<InputDevice>     m_activeDevice{InputDevice::KeyboardMouse};
    std::atomic<HWND>            m_attachedHwnd{nullptr};
    WNDPROC                      m_origWndProc = nullptr;
    HCURSOR                      m_savedCursor = nullptr;

    // 线程安全 IME 同步状态（由渲染线程写入，窗口线程消费）
    std::atomic<int>             m_imeCaretX{0};
    std::atomic<int>             m_imeCaretY{0};
    std::atomic<int>             m_imeLineH{24};
    std::atomic<bool>            m_imePosDirty{false};

    std::vector<OverlayAction>   m_pendingActions;
    MouseState                   m_mouseState{};
    TextEditEvents               m_textEvents{};
    KeybindCaptureResult         m_keybindResult{};

    // IME 持续组合串（在两次 WM_IME_COMPOSITION 之间保持）
    std::string                  m_imeComp;
    std::string                  m_imePendingCommit;
    int                          m_imeCursorPos = -1;
    bool                         m_imeActive = false;

    bool                         m_prevF5Down = false;
    bool                         m_prevToggleComboDown = false;
    std::atomic<std::uint32_t>   m_toggleKeyCode{VK_F5};
    std::atomic<std::uint32_t>   m_toggleKeyMods{0};
    std::atomic<std::uint32_t>   m_togglePadMask{XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_BACK};
    WORD                         m_prevGamepadButtons = 0;
    BYTE                         m_prevLeftTrigger = 0;
    BYTE                         m_prevRightTrigger = 0;
    int                          m_lastNavDir = 0;
    ULONGLONG                    m_navHoldStartTick = 0;
    ULONGLONG                    m_lastNavRepeatTick = 0;

    std::uint32_t                m_capturePadPeakMask = 0;
    ULONGLONG                    m_captureStartTick = 0;
};

} // namespace cmm
