#include "cmm_overlay.h"
#include "cmm_font_loader.h"
#include "cmm_overlay_input.h"
#include "cmm_overlay_renderer.h"
#include "hook/cmm_dxgi_present_hook.h"
#include "../bridge/cmm_i18n.h"
#include "../core/cmm_log.h"
#include "audio/cmm_ui_audio.h"

// 本文件：cmm::Overlay 实现 —— 单例生命周期、菜单开关、Present 钩子启动/停止与后台线程
// This file: implements cmm::Overlay — singleton lifecycle, menu open/close, Present hook start/stop, and the background worker thread.

namespace cmm {

// 返回全局单例
// Return the global singleton
Overlay& Overlay::Instance() {
    static Overlay s_instance;
    return s_instance;
}

bool Overlay::BlocksModHotkeys() const {
    const auto& input = OverlayInput::Instance();
    return IsOpen() || IsClosing() || m_openRequested.load(std::memory_order_acquire) || IsRadialVisible() ||
        input.IsMenuOpen() || input.IsTextEditing() || input.IsCapturingKeybind() || input.HasPendingMenuToggle() ||
        ModRegistry::Instance().GetActiveDialog() != nullptr || OverlayRenderer::Instance().Controller().HasDialogVisual();
}

// 打开菜单：置位标志并同步通知输入与渲染器
// Open the menu: set the flag and notify the input and renderer subsystems
void Overlay::Open() {
    m_openRequested.store(false, std::memory_order_release);
    m_lastToggleTick = GetTickCount64();
    m_isClosing.store(false, std::memory_order_release);
    m_isOpen.store(true, std::memory_order_release);
    OverlayInput::Instance().SetMenuOpen(true);
    OverlayRenderer::Instance().NotifyOpened();
    LogInfo("Present Mod Menu opened");
}

// 开始关闭菜单：淡出完成前继续隔离输入，结束后由关闭键守卫吞掉剩余 Esc 周期。
// Begin closing the menu: isolate input throughout the fade, then let the closing-key guard consume the remaining Esc cycle.
void Overlay::Close() {
    const bool wasOpen = m_isOpen.exchange(false, std::memory_order_acq_rel);
    m_lastToggleTick = GetTickCount64();
    if (wasOpen) {
        m_isClosing.store(true, std::memory_order_release);
        OverlayRenderer::Instance().NotifyClosing();
        LogInfo("Present Mod Menu closing");
    }
}

// 淡出动画结束：清除正在关闭标志
// Fade-out animation finished: clear closing flag
void Overlay::FinishClose() {
    m_isClosing.store(false, std::memory_order_release);
    OverlayInput::Instance().SetMenuOpen(IsOpen() || IsRadialVisible() || ModRegistry::Instance().GetActiveDialog() != nullptr || OverlayRenderer::Instance().Controller().HasDialogVisual());
    LogInfo("Present Mod Menu closed");
}

// 切换菜单开关；250ms 内的重复触发会被忽略（防抖）
// Toggle the menu; repeats within 250 ms are ignored (debounce)
void Overlay::ToggleOpen() {
    const ULONGLONG now = GetTickCount64();
    if (now - m_lastToggleTick < 250) return;
    m_lastToggleTick = now;
    if (IsOpen()) Close();
    else Open();
}

bool Overlay::IsRadialVisible() const {
    return OverlayRenderer::Instance().Controller().Radial().IsVisible();
}

// 轮盘复用菜单的输入隔离（窗口子类化、原始输入、XInput 与 IAT 屏蔽）；打开前已按住的键在关闭后照常交还游戏。
// The radial reuses the menu's input isolation (window subclass, raw input, XInput and IAT suppression); keys held before opening are handed back on close as usual.
void Overlay::OpenRadial() {
    auto& input = OverlayInput::Instance();
    auto& radial = OverlayRenderer::Instance().Controller().Radial();
    input.SetRadialActive(true);
    input.SetMenuOpen(true);
    radial.Open(input.IsRadialTriggerHeld(), GetTickCount64());
#ifndef CMM_UNIT_TESTS
    // 光标居中，鼠标方向从轮盘中心起算；游戏的 SetCursorPos 在隔离期间已被屏蔽。
    // Center the cursor so mouse direction starts at the wheel center; the game's SetCursorPos is suppressed meanwhile.
    if (HWND hwnd = input.GetAttachedWindow(); hwnd && IsWindow(hwnd)) {
        RECT rc{};
        if (GetClientRect(hwnd, &rc)) {
            POINT center{(rc.right - rc.left) / 2, (rc.bottom - rc.top) / 2};
            if (ClientToScreen(hwnd, &center)) SetCursorPos(center.x, center.y);
        }
    }
#endif
    LogInfo("Radial quick menu opened");
}

void Overlay::FinishRadialClose() {
    auto& input = OverlayInput::Instance();
    input.SetRadialActive(false);
    input.SetMenuOpen(IsOpen() || IsClosing() || ModRegistry::Instance().GetActiveDialog() != nullptr ||
                      OverlayRenderer::Instance().Controller().HasDialogVisual());
    LogInfo("Radial quick menu closed");
}

// 弹窗不改变菜单开关；复用现有钩子隔离及窗口线程光标恢复路径。
// Dialogs do not toggle the menu; reuse hook isolation and window-thread cursor restoration.
void Overlay::PrepareDialogs() {
    auto& registry = ModRegistry::Instance();
    registry.DispatchDialogResults();
    const bool active = registry.GetActiveDialog() != nullptr || OverlayRenderer::Instance().Controller().HasDialogVisual();
    OverlayInput::Instance().SetMenuOpen(IsOpen() || IsClosing() || active || IsRadialVisible());
    OverlayRenderer::Instance().Controller().SetDialogBlocking(active);
}

// 后台线程入口：以多线程 COM 初始化后进入主循环，退出前反初始化 COM
// Background thread entry: initializes multithreaded COM, runs the main loop, then uninitializes COM on exit
DWORD WINAPI Overlay::WorkerThreadEntry(void* param) {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    static_cast<Overlay*>(param)->WorkerLoop();
    if (SUCCEEDED(hr)) CoUninitialize();
    return 0;
}

// 后台线程主循环：监听游戏选项目录文件变更（零轮询热同步语言），并维护后加载的 Streamline 与游戏窗口句柄
// Background loop: watches the game option directory for file-change events (zero-poll language sync) and maintains late-loaded Streamline & game window handle
void Overlay::WorkerLoop() {
    HANDLE dirWatch = INVALID_HANDLE_VALUE;
    const std::wstring optDir = I18nManager::ResolveGameOptionDirectory();
    if (!optDir.empty()) {
        // 仅监听顶层目录（不递归存档子目录）的文件写入与重命名事件
        // Watch only the top-level directory (non-recursive, excluding save slots) for write and rename notifications
        dirWatch = FindFirstChangeNotificationW(
            optDir.c_str(),
            FALSE,
            FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME);
    }

    for (;;) {
        HANDLE waitHandles[2] = { m_stopEvent, dirWatch };
        const DWORD handleCount = (dirWatch != INVALID_HANDLE_VALUE) ? 2u : 1u;
        const DWORD waitRes = WaitForMultipleObjects(handleCount, waitHandles, FALSE, 200);
        if (waitRes == WAIT_OBJECT_0) {
            break;
        }
        if (dirWatch != INVALID_HANDLE_VALUE && waitRes == WAIT_OBJECT_0 + 1) {
            // 收到系统文件变更通知：重新解析 user_engine_option_save.xml 并重新武装监听句柄
            // OS file-change notification received: re-parse user_engine_option_save.xml and re-arm the watch handle
            if (I18nManager::Instance().RefreshDetectedGameLanguage()) {
                LogInfo("I18nManager: detected in-game language changed -> %s",
                        I18nManager::Instance().GetActiveLanguage().c_str());
            }
            if (!FindNextChangeNotification(dirWatch)) {
                FindCloseChangeNotification(dirWatch);
                dirWatch = INVALID_HANDLE_VALUE;
            }
        }
        hook::DxgiPresentHookEngine::Instance().PollLateLoadedStreamline();
        HWND captured = hook::DxgiPresentHookEngine::Instance().GetCapturedGameWindow();
        if (captured && IsWindow(captured)) {
            m_gameWindow.store(captured, std::memory_order_release);
        }
    }

    if (dirWatch != INVALID_HANDLE_VALUE) {
        FindCloseChangeNotification(dirWatch);
    }
}

// 安装 Present 钩子并启动后台线程；返回是否全部成功
// Install the Present hook and start the background thread; returns whether everything succeeded
bool Overlay::Start(HMODULE selfModule) {
    m_selfModule = selfModule;
    m_stopping.store(false, std::memory_order_release);
    audio::Initialize(selfModule);

    // 每帧准备回调：附加输入、消费待处理动作，返回 true 表示本帧需要绘制菜单
    // Per-frame prepare callback: attaches input, consumes pending actions, returns true when the menu should be drawn this frame
    auto prepareCb = [this](HWND gameHwnd) -> bool {
        if (gameHwnd && IsWindow(gameHwnd)) {
            m_gameWindow.store(gameHwnd, std::memory_order_release);
            OverlayInput::Instance().AttachToWindow(gameHwnd);
        }
        if (m_openRequested.exchange(false, std::memory_order_acq_rel) && !IsOpen()) Open();
        PrepareDialogs();
        OverlayInput::Instance().UpdateFrame();
        if (!IsOpen() && !IsClosing() && !ModRegistry::Instance().GetActiveDialog() &&
            !OverlayRenderer::Instance().Controller().HasDialogVisual() && !IsRadialVisible()) {
            const auto acts = OverlayInput::Instance().ConsumePendingActions();
            const ULONGLONG now = GetTickCount64();
            for (OverlayAction a : acts) {
                // 关闭后 200ms 内忽略残余 ToggleOpen，防止刚关又弹回。
                // Ignore residual ToggleOpen within 200 ms after closing to prevent close-then-reopen bounce.
                if (a == OverlayAction::ToggleOpen && (now - m_lastToggleTick >= 200)) {
                    Open();
                    break;
                }
                // 轮盘只在完整菜单关闭、游戏窗口在前台时由触发键打开（前台已在输入采样中检查）。
                // The radial opens from its trigger only while the full menu is closed and the game is foreground (checked during input sampling).
                if (a == OverlayAction::RadialTrigger) {
                    OpenRadial();
                    break;
                }
            }
        }
        // 只要菜单打开、正在播放关闭淡出动画，或有已启用的游戏叠加层，就需要进入渲染管线
        // Enter the render pipeline whenever the menu is open, fading out, or any game overlay layer is enabled
        return IsOpen() || IsClosing() || IsRadialVisible() || ModRegistry::Instance().HasEnabledOverlayLayers() || ModRegistry::Instance().HasDialogWork() || OverlayRenderer::Instance().Controller().HasDialogVisual();
    };

    // 渲染回调：每帧先清屏为全透明（避免关闭菜单后叠加层仍激活时残留菜单旧帧），再绘制游戏叠加层与菜单 UI
    // Render callback: clear to transparent every frame first (prevents frozen menu frame when overlay layers remain active after closing), then render overlays and menu UI
    auto renderCb = [this](ID2D1RenderTarget* dc, float width, float height) -> bool {
        if (!dc) return true;
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        dc->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));

        // 渲染已启用的第三方模组游戏画面叠加层
        // Render enabled third-party mod game screen overlay layers
        CrimsonOverlayRenderContext oCtx{};
        oCtx.d2d1_render_target = dc;
        oCtx.dwrite_factory = OverlayRenderer::Instance().GetDWriteFactory();
        oCtx.width = width;
        oCtx.height = height;
        oCtx.menu_open = IsOpen() ? 1 : 0;
        oCtx.hdr_mode = hook::DxgiPresentHookEngine::Instance().GetColorMode();
        oCtx.paper_white_nits = hook::DxgiPresentHookEngine::Instance().GetPaperWhiteNits();
        const std::string lang = I18nManager::Instance().GetActiveLanguage();
        oCtx.font_collection = FontLoader::Instance().GetFontCollection();
        // 使用 thread_local 缓存避免跨渲染线程竞争
        // Use thread_local cache to avoid races across render threads
        static thread_local std::wstring s_cachedFontFamily;
        s_cachedFontFamily = FontLoader::Instance().ResolveFontFamilyForLanguage(lang);
        oCtx.font_family_name = s_cachedFontFamily.c_str();
        ModRegistry::Instance().RenderOverlayLayers(oCtx);

        // 若菜单处于打开或关闭淡出状态，在最上层绘制模组菜单 UI
        // If the menu is open or fading out, render the Mod Menu UI on the topmost layer
        if (IsOpen() || IsClosing()) {
            const bool keep = OverlayRenderer::Instance().RenderFrame(dc, width, height, lang);
            if (IsOpen() && (!keep || OverlayRenderer::Instance().IsClosing())) Close();
            else if (!keep && IsClosing()) FinishClose();
        }
        // 轮盘绘制在菜单之上、独立弹窗之下；淡出结束后交还输入。
        // The radial draws above the menu and below standalone dialogs; input is handed back once its fade-out ends.
        if (IsRadialVisible()) {
            auto& controller = OverlayRenderer::Instance().Controller();
            const bool keep = controller.RenderRadial(dc, width, height, lang);
            if (controller.Radial().ConsumeMenuRequest() && !IsOpen()) Open();
            if (!keep) FinishRadialClose();
        }
        // [GameHTML] modalmessage.thtml:12 fit-all：独立弹窗在菜单、自绘页面和游戏叠加层之上绘制。
        // [GameHTML] modalmessage.thtml:12 fit-all: standalone dialogs render above menus, custom pages and game overlays.
        if (ModRegistry::Instance().GetActiveDialog() || OverlayRenderer::Instance().Controller().HasDialogVisual()) {
            OverlayInput::Instance().SetMenuOpen(true);
            OverlayRenderer::Instance().Controller().RenderDialog(dc, width, height, lang);
        }

        return true;
    };

    // 关闭请求回调：菜单淡出结束后彻底停止渲染
    // Close-request callback: runs once menu fade-out completes
    auto closeCb = [this]() {
        FinishClose();
    };

    if (!hook::DxgiPresentHookEngine::Instance().Start(selfModule, std::move(prepareCb), std::move(renderCb), std::move(closeCb))) {
        audio::Shutdown();
        return false;
    }

    // 创建停止事件与后台维护线程
    // Create the stop event and the background maintenance thread
    m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!m_stopEvent) return false;
    m_workerThread = CreateThread(nullptr, 0, WorkerThreadEntry, this, 0, nullptr);
    return m_workerThread != nullptr;
}

// 停止叠加层：只执行一次，依次停止线程、输入子系统、Present 钩子与字体加载器
// Stop the overlay: runs only once, then stops the thread, input subsystem, Present hook, and font loader in order
void Overlay::Stop() {
    if (m_stopping.exchange(true, std::memory_order_acq_rel)) return;
    ModRegistry::Instance().ClearDialogs();
    OverlayRenderer::Instance().Controller().SetDialogBlocking(false);
    OverlayRenderer::Instance().Controller().Radial().Reset();
    OverlayInput::Instance().SetRadialActive(false);
    Close();

    if (m_stopEvent) SetEvent(m_stopEvent);
    if (m_workerThread) {
        WaitForSingleObject(m_workerThread, 3000);
        CloseHandle(m_workerThread);
        m_workerThread = nullptr;
    }
    if (m_stopEvent) {
        CloseHandle(m_stopEvent);
        m_stopEvent = nullptr;
    }

    OverlayInput::Instance().DetachFromWindow();
    hook::DxgiPresentHookEngine::Instance().Stop();
    FontLoader::Instance().Shutdown();
    audio::Shutdown();
}

} // namespace cmm
