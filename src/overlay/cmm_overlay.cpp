#include "api/cmm_draw_scope.h"
#include "cmm_frame_work.h"
#include "cmm_overlay.h"

#include <algorithm>
#include <utility>
#include "cmm_font_loader.h"
#include "cmm_key_icons.h"
#include "cmm_overlay_input.h"
#include "cmm_overlay_assets.h"
#include "cmm_overlay_renderer.h"
#include "ui/cmm_ui_hud.h"
#include "hook/cmm_dxgi_present_hook.h"
#include "hook/cmm_hook_diagnostics.h"
#include "hook/cmm_function_hooks.h"
#include <MinHook.h>
#include "hook/cmm_managed_hooks.h"
#include "../bridge/cmm_i18n.h"
#include "../core/cmm_log.h"
#include "../core/cmm_diagnostics.h"
#include "../core/cmm_environment.h"
#include "audio/cmm_ui_audio.h"
#include "core/cmm_game_session.h"
#include "core/cmm_config.h"

// 本文件：cmm::Overlay 实现 —— 单例生命周期、菜单开关、Present 钩子启动/停止与后台线程
// This file: implements cmm::Overlay — singleton lifecycle, menu open/close, Present hook start/stop, and the background worker thread.

namespace cmm {

// 返回全局单例
// Return the global singleton
Overlay& Overlay::Instance() {
    static auto* s_instance = new Overlay;
    return *s_instance;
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
    m_lastClose = MenuToggleClock::now();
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

// 关闭后忽略残余开关热键，避免立即重新打开。
// Ignore residual hotkey actions just after closing.
bool Overlay::TryOpenFromHotkey(MenuToggleClock::time_point now) {
    if (!MenuToggleReady(m_lastClose, now)) return false;
    Open();
    return true;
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
    registry.DispatchStoredModEnabledStates();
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

// 组装 Hook 诊断上下文：输入子系统提供 IAT、XInput 与子类状态，Present 后端由调用方给出
// Build the hook diagnostics context: the input subsystem supplies IAT, XInput and subclass state while the caller states the Present backend
static hook::HookDiagnosticsContext BuildHookDiagnosticsContext(bool presentBackend) {
    const OverlayInput::InputHookDiagnostics input = OverlayInput::Instance().ReadHookDiagnostics();
    hook::HookDiagnosticsContext context{};
    context.present_backend = presentBackend;
    context.input.iat_mask = input.iatMask;
    context.input.iat_slots = input.iatSlots;
    context.input.xinput_modules = input.xinputModules;
    context.input.subclass_windows = input.subclassWindows;
    return context;
}

// 后台线程主循环：监听游戏选项目录文件变更（零轮询热同步语言），并维护后加载的 Streamline 与游戏窗口句柄
// Background loop: watches the game option directory for file-change events (zero-poll language sync) and maintains late-loaded Streamline & game window handle
void Overlay::WorkerLoop() {
    // 后台线程预热共享渲染工厂、合成着色器与静态环境快照，避免首次打开菜单或诊断页时卡顿
    // Prewarm shared render factories, composite shaders and static environment snapshot on the worker thread to prevent first-open hitches
    if (!UsesComposition()) hook::DxgiPresentHookEngine::Instance().Prewarm();
    OverlayAssets::Instance().PrewarmWebpResources(m_selfModule);
    (void)GetEnvironmentSnapshot();
    InitializeGameSession();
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

    ULONGLONG nextCompositionTick = GetTickCount64();
    ULONGLONG nextMaintenance = 0;
    // 合成节拍独立于低精度系统时钟，避免 16ms 超时被取整到两个时钟周期。旧系统沿用超时等待。
    // Pace composition independently of coarse system ticks so a 16ms timeout cannot round to two ticks. Older systems retain timed waits.
    HANDLE frameTimer = nullptr;
    if (UsesComposition()) {
        frameTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                             TIMER_MODIFY_STATE | SYNCHRONIZE);
        LARGE_INTEGER due{};
        due.QuadPart = -1;
        if (frameTimer && !SetWaitableTimer(frameTimer, &due, 16, nullptr, nullptr, FALSE)) {
            CloseHandle(frameTimer);
            frameTimer = nullptr;
        }
    }
    // 后台线程启动节拍：准备回调缺席告警以它为基准计算等待时间
    // Worker start tick: the missing prepare-callback warning measures its wait from here
    const ULONGLONG workerStartTick = GetTickCount64();
    for (;;) {
        HANDLE waitHandles[4] = {m_stopEvent};
        DWORD handleCount = 1;
        const DWORD directoryIndex = dirWatch != INVALID_HANDLE_VALUE ? handleCount++ : MAXDWORD;
        if (directoryIndex != MAXDWORD) waitHandles[directoryIndex] = dirWatch;
        const HANDLE moduleEvent = hook::DxgiPresentHookEngine::Instance().ModuleNotificationEvent();
        const DWORD moduleIndex = handleCount;
        if (moduleEvent) waitHandles[handleCount++] = moduleEvent;
        const DWORD timerIndex = handleCount;
        if (frameTimer) waitHandles[handleCount++] = frameTimer;
        const ULONGLONG beforeWait = GetTickCount64();
        const DWORD frameWait = nextCompositionTick > beforeWait ? static_cast<DWORD>(nextCompositionTick - beforeWait) : 0;
        const DWORD waitRes = UsesComposition()
            ? DcompBackend::WaitForWorkerEvents(handleCount, waitHandles, frameTimer ? 250 : frameWait)
            : WaitForMultipleObjects(handleCount, waitHandles, FALSE, 250);
        if (waitRes == WAIT_OBJECT_0) {
            break;
        }
        // 会话探测遍历游戏视图，模块检查会唤醒写线程。按 Present 后端的维护节拍运行，模块通知仍立即处理。
        // Session probes scan game views and module checks wake the writer. Match Present maintenance cadence and handle module events immediately.
        const ULONGLONG now = GetTickCount64();
        const bool maintenance = !UsesComposition() || now >= nextMaintenance ||
                                 (moduleEvent && waitRes == WAIT_OBJECT_0 + moduleIndex);
        if (maintenance) {
            nextMaintenance = now + 250;
            ModuleInventoryTick();
            PollGameSession();
            hook::DxgiPresentHookEngine::Instance().PollLateLoadedStreamline();
            hook::DxgiPresentHookEngine::Instance().PollSwapChainHookIntegrity();
            hook::TickHookDiagnostics(BuildHookDiagnosticsContext(!UsesComposition()));
            OverlayInput::Instance().PollLateLoadedInputHooks();
        }
        if (dirWatch != INVALID_HANDLE_VALUE && waitRes == WAIT_OBJECT_0 + directoryIndex) {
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
        // 每次会话只报一次：可绘制钩子已就绪但准备回调从未执行，说明我们的 Present 钩子没有进入调用链
        // Reported once per session: drawable hooks are ready yet the prepare callback never ran, so our Present
        // hook is absent from the call chain
        if (!m_prepareAbsentLogged && now - workerStartTick >= 20000 &&
            (UsesComposition() || hook::DxgiPresentHookEngine::Instance().IsSwapChainHooked()) &&
            m_prepareCalls.load(std::memory_order_relaxed) == 0) {
            m_prepareAbsentLogged = true;
            const HWND latched = m_gameWindow.load(std::memory_order_acquire);
            LogInfo("prepare_callback_absent=1; elapsed_ms=%llu; present_entries=%llu; "
                    "latched_window=0x%p; valid=%d; visible=%d; iconic=%d",
                    static_cast<unsigned long long>(now - workerStartTick),
                    static_cast<unsigned long long>(
                        hook::DxgiPresentHookEngine::Instance().GetPresentEntryCount()),
                    static_cast<void*>(latched),
                    (latched && IsWindow(latched)) ? 1 : 0,
                    (latched && IsWindowVisible(latched)) ? 1 : 0,
                    (latched && IsIconic(latched)) ? 1 : 0);
            // 附带输出交换链钩子完整性快照，把钩子不在链上的具体机制（换表、槽位改写、入口被占据）留进日志
            // Also emit a swap-chain hook integrity snapshot so the exact bypass mechanism (table swap, slot rewiring, foreign entry) is captured in the log
            hook::DxgiPresentHookEngine::Instance().LogSwapChainIntegritySnapshot();
        }
        if (UsesComposition()) {
            const ULONGLONG start = GetTickCount64();
            if (frameTimer ? waitRes == WAIT_OBJECT_0 + timerIndex : start >= nextCompositionTick) {
                nextCompositionTick = start + 16;
                m_composition.Tick();
            }
        }
        HWND captured = UsesComposition() ? m_composition.GameWindow() : hook::DxgiPresentHookEngine::Instance().GetCapturedGameWindow();
        if (UsesComposition() || (captured && IsWindow(captured))) {
            m_gameWindow.store(captured, std::memory_order_release);
        }
    }

    if (frameTimer) CloseHandle(frameTimer);
    if (UsesComposition()) m_composition.Release();
    if (dirWatch != INVALID_HANDLE_VALUE) {
        FindCloseChangeNotification(dirWatch);
    }
}

// 安装 Present 钩子并启动后台线程；返回是否全部成功
// Install the Present hook and start the background thread; returns whether everything succeeded
bool Overlay::Start(HMODULE selfModule) {
    m_selfModule = selfModule;
    const auto config = HostConfigStore::Instance().GetSnapshot();
    m_backend.store(config.renderer == OverlayRendererMode::DirectComposition
                        ? CRIMSON_OVERLAY_BACKEND_DIRECT_COMPOSITION : CRIMSON_OVERLAY_BACKEND_PRESENT,
                    std::memory_order_release);
    m_stopping.store(false, std::memory_order_release);
    m_stopSafe.store(false, std::memory_order_release);
    OverlayInput::Instance().SetShuttingDown(false);
    audio::Initialize(selfModule);
    FontLoader::Instance().Initialize(selfModule);

    // 每帧准备回调：附加输入、消费待处理动作，返回 true 表示本帧需要绘制菜单
    // Per-frame prepare callback: attaches input, consumes pending actions, returns true when the menu should be drawn this frame
    hook::PresentFramePrepareCallback prepareCb = [this](HWND gameHwnd) -> bool {
        if (m_stopping.load(std::memory_order_acquire)) return false;
        m_prepareCalls.fetch_add(1, std::memory_order_relaxed);
        // 性能诊断采样：关闭时只读一次原子量，不做任何统计
        // Performance diagnostics sampling: a disabled run performs one atomic read and no sampling
        if (Diagnostics::Instance().Enabled()) {
            std::uint64_t frameIndex = 0;
            float frameSeconds = 0.0f;
            if (!UsesComposition()) {
                hook::DxgiPresentHookEngine::Instance().GetFrameStats(&frameIndex, nullptr, nullptr, &frameSeconds);
            }
            Diagnostics::Instance().Tick(frameIndex, frameSeconds);
        }
        if (gameHwnd && IsWindow(gameHwnd)) {
            m_gameWindow.store(gameHwnd, std::memory_order_release);
            OverlayInput::Instance().AttachToWindow(gameHwnd);
        }
        // 仅当可见游戏窗口已附加且交换链钩子可呈现时才允许打开菜单，防止启动过早打开导致输入被吞而菜单无法绘制
        // Allow opening only after a visible game window is attached and swap-chain hooks can render, preventing early-boot opens from swallowing input without rendering
        const bool readyToOpen = gameHwnd && IsWindow(gameHwnd) && IsWindowVisible(gameHwnd) && !IsIconic(gameHwnd) &&
            (UsesComposition() || hook::DxgiPresentHookEngine::Instance().IsSwapChainHooked()) &&
            OverlayInput::Instance().GetAttachedWindow() == gameHwnd;
        if (readyToOpen && m_openRequested.exchange(false, std::memory_order_acq_rel) && !IsOpen()) Open();
        // 就绪判定失败时补一行限频原因，把"按了热键没反应"变成可诊断的日志
        // Emit one rate-limited reason line when readiness fails, turning "the hotkey did nothing" into a diagnosable entry
        const auto logDroppedOpen = [this, gameHwnd](const char* source) {
            const ULONGLONG tick = GetTickCount64();
            if (tick - m_lastDroppedOpenTick < 5000) return;
            m_lastDroppedOpenTick = tick;
            const bool renderable = UsesComposition() ||
                hook::DxgiPresentHookEngine::Instance().IsSwapChainHooked();
            LogInfo("open_dropped=1; source=%s; window=0x%p; valid=%d; visible=%d; iconic=%d; "
                    "swap_chain_hooked=%d; attached=%d",
                    source, static_cast<void*>(gameHwnd),
                    (gameHwnd && IsWindow(gameHwnd)) ? 1 : 0,
                    (gameHwnd && IsWindowVisible(gameHwnd)) ? 1 : 0,
                    (gameHwnd && IsIconic(gameHwnd)) ? 1 : 0,
                    renderable ? 1 : 0,
                    (OverlayInput::Instance().GetAttachedWindow() == gameHwnd) ? 1 : 0);
        };
        if (!readyToOpen && !IsOpen() && !m_requestDroppedLogged &&
            m_openRequested.load(std::memory_order_acquire)) {
            m_requestDroppedLogged = true;
            logDroppedOpen("request");
        }
        PrepareDialogs();
        OverlayInput::Instance().UpdateFrame();
        // 诊断页占用曲线：每秒一次，页面不可见时回调自行跳过，不进入采样。
        // Diagnostics usage curves: once per second; the sink itself skips sampling while its page is hidden.
        Diagnostics::Instance().TickUsage();
        if (!IsOpen() && !IsClosing() && !ModRegistry::Instance().GetActiveDialog() &&
            !OverlayRenderer::Instance().Controller().HasDialogVisual() && !IsRadialVisible()) {
            const ULONGLONG now = GetTickCount64();
            if (m_radialHoldPending) {
                if (readyToOpen && m_radialOpenHold.Update(OverlayInput::Instance().IsRadialTriggerHeld(), false, now, 300)) {
                    m_radialHoldPending = false;
                    m_radialPromptDisappearTick = 0;
                    OpenRadial();
                } else if (!readyToOpen || !m_radialOpenHold.running) {
                    m_radialOpenHold.Cancel();
                    m_radialHoldPending = false;
                    m_radialPromptDisappearTick = readyToOpen ? now : 0;
                }
            } else {
                const auto acts = OverlayInput::Instance().ConsumePendingActions();
                // 热键动作因未就绪被丢弃时同样记录原因，覆盖"按了开关热键却毫无反应"的场景
                // Record the same reason when hotkey actions are discarded for readiness, covering "the toggle key did nothing"
                if (!readyToOpen && std::find(acts.begin(), acts.end(), OverlayAction::ToggleOpen) != acts.end()) {
                    logDroppedOpen("hotkey");
                }
                if (readyToOpen) {
                    for (OverlayAction a : acts) {
                        if (a == OverlayAction::ToggleOpen && TryOpenFromHotkey(MenuToggleClock::now())) break;
                        // 轮盘只在完整菜单关闭、游戏窗口在前台时由触发键长按打开（前台已在输入采样中检查）。
                        // The radial opens from holding its trigger only while the full menu is closed and the game is foreground (checked during input sampling).
                        if (a == OverlayAction::RadialTrigger) {
                            m_radialHoldPending = true;
                            m_radialPromptAppearTick = now;
                            m_radialPromptDisappearTick = 0;
                            m_radialOpenHold.Cancel();
                            m_radialOpenHold.Update(true, true, now, 300);
                            break;
                        }
                    }
                }
            }
            // [GameSeq] cd_seq_ui_rootkeyguide_dialog_show (0..540 piece = 150ms OutQuart _opacity) 与
            // cd_seq_ui_rootkeyguide_dialog_hide (780..840 piece _opacity 1->0 OutQuart)；文字与按键只做透明度变化。
            // [GameSeq] 1:1 opacity keyframes from cd_seq_ui_rootkeyguide_dialog_show/hide (3600 pieces/s, OutQuart); no scaling on text/key.
            const auto outQuart = [](float x) {
                const float inv = 1.0f - std::clamp(x, 0.0f, 1.0f);
                return 1.0f - inv * inv * inv * inv;
            };
            if (m_radialHoldPending) {
                const float pieces = static_cast<float>(now - m_radialPromptAppearTick) * 3.6f;
                m_radialPromptAlpha = outQuart(pieces / 540.0f);
            } else if (m_radialPromptDisappearTick != 0) {
                const float pieces = static_cast<float>(now - m_radialPromptDisappearTick) * 3.6f;
                m_radialPromptAlpha = pieces < 780.0f ? 1.0f : (1.0f - outQuart((pieces - 780.0f) / 60.0f));
                if (pieces >= 840.0f) {
                    m_radialPromptDisappearTick = 0;
                    m_radialPromptAlpha = 0.0f;
                }
            } else {
                m_radialPromptAlpha = 0.0f;
            }
        } else if (m_radialHoldPending || m_radialPromptDisappearTick != 0) {
            m_radialOpenHold.Cancel();
            m_radialHoldPending = false;
            m_radialPromptDisappearTick = 0;
            m_radialPromptAlpha = 0.0f;
        }
        // 只要菜单打开、正在播放关闭淡出动画，或有已启用的游戏叠加层，就需要进入渲染管线
        // 模组按键提示只画在菜单第三层页面的提示条里，因此不参与这里的门控
        // Enter the render pipeline whenever the menu is open, fading out, or any game overlay layer is enabled
        // Mod key hints only ride the menu's own third-level keyguide bar, so they do not gate rendering here
        // 紧凑性能叠加层始终显示，因此它单独就能让渲染管线保持运转
        // The compact performance overlay is always visible, so it alone keeps the render pipeline running
        const auto& registry = ModRegistry::Instance();
        const bool menuWork = IsOpen() || IsClosing() || IsRadialVisible() || m_radialHoldPending ||
            m_radialPromptAlpha > 0.001f || registry.HasToastWork() || registry.HasDialogWork() ||
            OverlayRenderer::Instance().Controller().HasDialogVisual();
        const bool compactHud = ui::CompactPerformanceOverlayEnabled();
        const bool commandLayers = registry.HasEnabledOverlayLayers();
        nativeHudOnlyFrame = compactHud && !menuWork && !commandLayers;
        nativeOnlyFrame = !menuWork && !compactHud && !UsesComposition() &&
                          !commandLayers && registry.HasPresentLayers();
        return menuWork || compactHud || nativeOnlyFrame || commandLayers;
    };

    // 渲染回调：每帧先清屏为全透明（避免关闭菜单后叠加层仍激活时残留菜单旧帧），再绘制游戏叠加层与菜单 UI
    // Render callback: clear to transparent every frame first (prevents frozen menu frame when overlay layers remain active after closing), then render overlays and menu UI
    hook::PresentRenderCallback renderCb = [this](gfx::Surface* dc, float width, float height) -> bool {
        if (!dc) return true;
        // 宿主自身绘制耗时：与模组层并排进诊断，先取整段时钟，收尾时扣掉模组回调占用的时长。
        // Host draw cost: sampled alongside the mod layers, timing the whole callback first and subtracting the mod callbacks at the end.
        LARGE_INTEGER qpcFrequency{}, hostStart{}, modStart{}, modEnd{}, hostEnd{};
        const bool measureHost = Diagnostics::Instance().Enabled() && QueryPerformanceFrequency(&qpcFrequency) != 0 &&
                                 qpcFrequency.QuadPart > 0;
        if (measureHost) QueryPerformanceCounter(&hostStart);
        // 仅轮询后台字体任务完成状态，不阻塞渲染（就绪前先使用系统兜底字体，就绪后自动切换为游戏字体）。
        // Poll the background font task without blocking rendering (use system fallback fonts until ready, then switch automatically).
        (void)FontLoader::Instance().IsReady();
        dc->SetTransform(gfx::Matrix::Identity());
        dc->Clear(gfx::MakeColor(0.0f, 0.0f, 0.0f, 0.0f));

        // 渲染已启用的第三方模组游戏画面叠加层
        // Render enabled third-party mod game screen overlay layers
        CrimsonOverlayRenderContext oCtx{};
        // 旧绘制槽位对命令叠加层始终为空指针，绘制统一走公开的绘制命令。
        // The legacy drawing slots stay null for command overlays; drawing goes through the public draw commands.
        oCtx.d2d1_render_target = nullptr;
        oCtx.dwrite_factory = nullptr;
        oCtx.width = width;
        oCtx.height = height;
        oCtx.menu_open = IsOpen() ? 1 : 0;
        oCtx.hdr_mode = UsesComposition() ? 0 : hook::DxgiPresentHookEngine::Instance().GetColorMode();
        oCtx.paper_white_nits = UsesComposition() ? 80.0f : hook::DxgiPresentHookEngine::Instance().GetPaperWhiteNits();
        const std::string lang = I18nManager::Instance().GetActiveLanguage();
        // 使用 thread_local 缓存避免跨渲染线程竞争
        // Use thread_local cache to avoid races across render threads
        static thread_local std::wstring s_cachedFontFamily;
        s_cachedFontFamily = FontLoader::Instance().ResolveFontFamilyForLanguage(lang);
        oCtx.font_family_name = s_cachedFontFamily.c_str();
        // DirectWrite 字体集已从加载器移除，旧集合槽位保持空指针；模组按字体族名与字体字节取字体。
        // The DirectWrite collection is gone from the loader, so the legacy collection slot stays null; mods take the family name and font bytes instead.
        oCtx.font_collection = nullptr;
        if (measureHost) QueryPerformanceCounter(&modStart);
        ModRegistry::Instance().RenderOverlayLayers(oCtx, dc);
        if (measureHost) QueryPerformanceCounter(&modEnd);

        // 自动透明度：菜单打开且配置启用、后端为 PRESENT 时，声明游戏帧副本需求以采样亮度。
        // Auto-opacity: while the menu is open, config is enabled, and the backend is PRESENT, declare
        // game-frame copy demand so brightness can be sampled.
        {
            const auto hostCfg = HostConfigStore::Instance().GetSnapshot();
            const bool wantAutoOpacity = hostCfg.auto_opacity_enabled && !UsesComposition();
            hook::DxgiPresentHookEngine::Instance().SetAutoOpacityGameFrameDemand(
                wantAutoOpacity && (IsOpen() || IsClosing()));
        }

        // 若菜单处于打开或关闭淡出状态，在最上层绘制模组菜单 UI
        // If the menu is open or fading out, render the Mod Menu UI on the topmost layer
        if (IsOpen() || IsClosing()) {
            const bool keep = OverlayRenderer::Instance().RenderFrame(dc, width, height, lang);
            if (OverlayRenderer::Instance().Controller().ConsumeRadialReturnRequest()) {
                Close();
                OpenRadial();
            }
            else if (IsOpen() && (!keep || OverlayRenderer::Instance().IsClosing())) Close();
            else if (!keep && IsClosing()) FinishClose();
        }
        // 轮盘绘制在菜单之上、独立弹窗之下；淡出结束后交还输入。
        // The radial draws above the menu and below standalone dialogs; input is handed back once its fade-out ends.
        if (IsRadialVisible()) {
            auto& controller = OverlayRenderer::Instance().Controller();
            const bool keep = controller.RenderRadial(dc, width, height, lang);
            const bool add = controller.Radial().ConsumeAddRequest();
            const bool menu = controller.Radial().ConsumeMenuRequest();
            if ((menu || add) && !IsOpen()) {
                OverlayInput::Instance().SetRadialActive(false);
                Open();
                if (add) controller.BeginRadialSelection();
            }
            if (!keep) FinishRadialClose();
        }
        // [GameCSS] keyguidepanel.css:20 .keyguide-list-wrap (bottom:43px, right:125px)：打开轮盘前按住触发键时在游戏同位置绘制长按计时提示。
        // 设计选择：直接移除过于复杂的 .interaction-dialog-keyguide-bg（cd_common_bg_02）背景，仅保留按键提示与长按计时器。
        // [GameCSS] keyguidepanel.css:20 .keyguide-list-wrap (bottom:43px, right:125px): draw the hold-timer prompt at the game's position before opening the wheel.
        // Design choice: omit the overly complex .interaction-dialog-keyguide-bg (cd_common_bg_02) backdrop and keep only the keyguide prompt and hold timer.
        if (m_radialPromptAlpha > 0.001f && !IsRadialVisible() && !IsOpen()) {
            auto& controller = OverlayRenderer::Instance().Controller();
            auto& theme = controller.GetTheme();
            theme.EnsureResources(dc, m_selfModule, lang);
            const auto vp = ui::ComputeViewportMetrics(width, height);
            const auto& input = OverlayInput::Instance();
            const bool pad = input.GetActiveDevice() == InputDevice::Gamepad;
            const std::uint32_t padMask = input.GetRadialPadMask();
            const auto icon = pad ? PadIconRectForBit(padMask ? std::countr_zero(padMask) : 9u)
                                  : KeyIconRectForVK(input.GetRadialKeyCode());
            ui::KeyguideButton guide{};
            guide.iconAtlas = pad ? AtlasId::Keyguide00 : AtlasId::Keyguide01;
            guide.iconSrc = {icon.x, icon.y, icon.x + icon.w, icon.y + icon.h};
            guide.label = ui::Utf8ToWide(I18nManager::Instance().GetText("cmm_radial_title", "Quick Menu"));
            guide.holdMs = 300;
            guide.holding = m_radialHoldPending;
            guide.holdProgress = m_radialOpenHold.progress;
            guide.iconOnRight = true;
            const float w = ui::Widgets::MeasureKeyguideButton(theme, guide);
            const float right = vp.viewW - 125.0f;
            const float bottom = vp.viewH - 43.0f;
            guide.bounds = {right - w, bottom - 40.0f, right, bottom};
            dc->SetTransform(gfx::Matrix::Scale(vp.scale, vp.scale) *
                             gfx::Matrix::Translation(vp.originX, vp.originY));
            const bool fading = m_radialPromptAlpha < 0.999f;
            // 淡出只调整整层不透明度；绘制目标不支持内容包围盒，裁剪沿用当前视口。
            // The fade only scales whole-layer opacity; the target has no content bounds, so the active clip applies.
            if (fading) dc->PushLayer(m_radialPromptAlpha);
            ui::RenderContext ctx{};
            ctx.dc = dc;
            ctx.theme = &theme;
            ctx.viewport = vp;
            ctx.langCode = lang;
            ctx.device = pad ? InputDevice::Gamepad : InputDevice::KeyboardMouse;
            ctx.keyguidesInteractive = true;
            ctx.keyguideHoverAlpha = 1.0f;
            ui::Widgets::RenderKeyguideButton(ctx, guide);
            if (fading) dc->PopLayer();
            dc->SetTransform(gfx::Matrix::Identity());
        }
        // [GameHTML] alertsystemoverview.html:39 ToastMessage：不捕获输入，菜单关闭时也绘制。
        // [GameHTML] alertsystemoverview.html:39 ToastMessage: no input capture, also drawn with the menu closed.
        OverlayRenderer::Instance().Controller().RenderToasts(dc,width,height,lang,GetTickCount64());
        // [GameHTML] modalmessage.thtml:12 fit-all：独立弹窗在菜单、自绘页面和游戏叠加层之上绘制。
        // [GameHTML] modalmessage.thtml:12 fit-all: standalone dialogs render above menus, custom pages and game overlays.
        if (ModRegistry::Instance().GetActiveDialog() || OverlayRenderer::Instance().Controller().HasDialogVisual()) {
            OverlayInput::Instance().SetMenuOpen(true);
            OverlayRenderer::Instance().Controller().RenderDialog(dc, width, height, lang);
        }
        // 紧凑性能叠加层画在最后：它高于模组层、菜单与独立弹窗，任何时候都读得到数字。
        // The compact performance overlay is drawn last so it sits above mod layers, the menu and standalone dialogs and
        // stays readable at all times.
        if (ui::CompactPerformanceOverlayEnabled()) {
            static const auto drawApi = [] {
                CrimsonModMenuApiV1 table{};
                CrimsonModMenu_GetApi(1, &table, sizeof(table));
                return table;
            }();
            dc->SetTransform(gfx::Matrix::Identity());
            cmm::api::DrawScope scope(dc);
            ui::RenderCompactPerformanceOverlay(drawApi, width, height);
        }

        // 扣掉模组回调之后的剩余时长才是菜单、轮盘、提示条与独立弹窗自身的开销。
        // What remains after subtracting the mod callbacks is the menu, radial, prompt and standalone dialog cost.
        if (measureHost) {
            QueryPerformanceCounter(&hostEnd);
            const std::int64_t total = hostEnd.QuadPart - hostStart.QuadPart;
            const std::int64_t mods = modEnd.QuadPart - modStart.QuadPart;
            Diagnostics::Instance().RecordOverlayCallback(kHostModId, "host", total > mods ? total - mods : 0,
                                                          qpcFrequency.QuadPart);
        }
        return true;
    };

    hook::PresentPreFgHasLayersCallback hasPreFgLayersCb = []() -> bool {
        return ModRegistry::Instance().HasEnabledPreFgOverlayLayers();
    };

    // 关闭请求回调：菜单淡出结束后彻底停止渲染
    // Close-request callback: runs once menu fade-out completes
    auto closeCb = [this](bool targetUnavailable) {
        if (targetUnavailable) {
            if (!IsOpen() && !IsClosing() && !IsRadialVisible()) return;
            LogWarn("present_target_unavailable=1; action=release_menu_input");
            if (IsRadialVisible()) {
                OverlayRenderer::Instance().Controller().Radial().Reset();
                FinishRadialClose();
            }
            if (IsOpen()) Close();
        }
        FinishClose();
    };

    if (UsesComposition()) {
        m_composition.Configure(selfModule, std::exchange(prepareCb, {}), std::exchange(renderCb, {}));
    }
    // 独立合成优先使用 DXGI 提供的游戏窗口，也可通过工作线程自行查找。
    // Independent composition prefers the DXGI game window and can discover it on its own worker.
    if (!hook::DxgiPresentHookEngine::Instance().Start(selfModule, std::move(prepareCb), std::move(renderCb),
                                                        std::move(closeCb), UsesComposition(),
                                                        config.isolate_direct_composition,
                                                        std::move(hasPreFgLayersCb))) {
        // 引擎启动失败（引擎内部已事务回滚）：同步清理本层已初始化的字体加载器与 DComp 回调，不留下半启动状态
        // Engine start failed (the engine has already rolled back transactionally): also clean up the font loader and DComp
        // callbacks initialized at this layer, so no half-started state remains
        const bool wasComposition = UsesComposition();
        m_backend.store(CRIMSON_OVERLAY_BACKEND_UNKNOWN, std::memory_order_release);
        if (wasComposition) m_composition.Configure(nullptr, {}, {});
        FontLoader::Instance().Shutdown();
        audio::Shutdown();
        return false;
    }
    // Present 钩子安装完成后立即留一条基线快照，便于后续对比哪一项从未就绪
    // Emit a baseline snapshot right after the Present hooks are installed so the log shows which entry never became ready
    hook::LogHookDiagnosticsSnapshot("present_bootstrap", BuildHookDiagnosticsContext(!UsesComposition()));

    // 创建停止事件与后台维护线程
    // Create the stop event and the background maintenance thread
    m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!m_stopEvent) { Stop(); return false; }
    m_workerThread = CreateThread(nullptr, 0, WorkerThreadEntry, this, 0, nullptr);
    if (!m_workerThread) { Stop(); return false; }
    return true;
}

// 停止叠加层：串行化执行，依次停止线程、输入子系统、Present 钩子与字体加载器；上次失败不锁定，下次调用可重试，成功后才返回 true
// Stop the overlay: serialized, then stops the thread, input subsystem, Present hook, and font loader in order; a previous
// failure is not latched so a later call can retry, and only success returns true
bool Overlay::Stop() {
    std::lock_guard stopLock(m_stopMutex);
    if (m_stopSafe.load(std::memory_order_acquire)) return true;
    m_stopping.store(true, std::memory_order_release);
    m_isClosing.store(false, std::memory_order_release);
    m_openRequested.store(false, std::memory_order_release);
    OverlayInput::Instance().SetShuttingDown(true);
    if (m_stopEvent) SetEvent(m_stopEvent);
    if (m_workerThread) {
        if (WaitForSingleObject(m_workerThread, 5000) != WAIT_OBJECT_0) return false;
        CloseHandle(m_workerThread);
        m_workerThread = nullptr;
    }
    if (m_stopEvent) { CloseHandle(m_stopEvent); m_stopEvent = nullptr; }
    // 先停止渲染和附加回调，再恢复窗口线程输入；失败时保留全部仍被引用的状态。
    // Stop rendering and attach callbacks before restoring window input; retain all referenced state on failure.
    if (!hook::DxgiPresentHookEngine::Instance().Stop()) return false;
    m_backend.store(CRIMSON_OVERLAY_BACKEND_UNKNOWN, std::memory_order_release);
    m_isOpen.store(false);
    m_isClosing.store(false);
    m_openRequested.store(false);
    OverlayInput::Instance().DetachFromWindow();
    if (!OverlayInput::Instance().IsSafeToUnload() || !hook::WaitForRuntimeHookCallsToDrain(5000)) return false;
    // 先恢复托管钩子入口并保留已发布跳板，再释放宿主自己的 MinHook 状态。
    // Restore managed targets and retain published trampolines before releasing the host MinHook state.
    if (!hook::ManagedHookManager::Instance().Shutdown()) return false;
    const auto uninitialized = MH_Uninitialize();
    if (uninitialized != MH_OK && uninitialized != MH_ERROR_NOT_INITIALIZED) return false;
    ModRegistry::Instance().ClearDialogs();
    OverlayRenderer::Instance().Controller().SetDialogBlocking(false);
    // 轮盘状态与输入标志随宿主停止一起清空，避免下次注入残留旧条目。
    // Clear radial state and its input flag with the host so a later injection never inherits stale entries.
    OverlayRenderer::Instance().Controller().Radial().Reset();
    OverlayInput::Instance().SetRadialActive(false);
    ui::ReleaseCompactPerformanceOverlayResources();
    OverlayRenderer::Instance().Release();
    FontLoader::Instance().Shutdown();
    audio::Shutdown();
    m_stopSafe.store(true, std::memory_order_release);
    return true;
}

} // namespace cmm
