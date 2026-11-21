#include "cmm_overlay.h"
#include "cmm_font_loader.h"
#include "cmm_overlay_input.h"
#include "cmm_overlay_renderer.h"
#include "hook/cmm_dxgi_present_hook.h"
#include "../bridge/cmm_i18n.h"
#include "../core/cmm_log.h"

namespace cmm {

Overlay& Overlay::Instance() {
    static Overlay s_instance;
    return s_instance;
}

void Overlay::Open() {
    m_isOpen.store(true, std::memory_order_release);
    OverlayInput::Instance().SetMenuOpen(true);
    OverlayRenderer::Instance().NotifyOpened();
    LogInfo("Present Mod Menu opened");
}

void Overlay::Close() {
    m_isOpen.store(false, std::memory_order_release);
    OverlayInput::Instance().SetMenuOpen(false);
    LogInfo("Present Mod Menu closed");
}

void Overlay::ToggleOpen() {
    const ULONGLONG now = GetTickCount64();
    if (now - m_lastToggleTick < 250) return;
    m_lastToggleTick = now;
    if (IsOpen()) Close();
    else Open();
}

DWORD WINAPI Overlay::WorkerThreadEntry(void* param) {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    static_cast<Overlay*>(param)->WorkerLoop();
    if (SUCCEEDED(hr)) CoUninitialize();
    return 0;
}

void Overlay::WorkerLoop() {
    while (WaitForSingleObject(m_stopEvent, 200) == WAIT_TIMEOUT) {
        hook::DxgiPresentHookEngine::Instance().PollLateLoadedStreamline();
        HWND captured = hook::DxgiPresentHookEngine::Instance().GetCapturedGameWindow();
        if (captured && IsWindow(captured)) {
            m_gameWindow.store(captured, std::memory_order_release);
        }
    }
}

bool Overlay::Start(HMODULE selfModule) {
    m_selfModule = selfModule;
    m_stopping.store(false, std::memory_order_release);

    auto prepareCb = [this](HWND gameHwnd) -> bool {
        if (gameHwnd && IsWindow(gameHwnd)) {
            m_gameWindow.store(gameHwnd, std::memory_order_release);
            OverlayInput::Instance().AttachToWindow(gameHwnd);
        }
        OverlayInput::Instance().UpdateFrame();
        if (!IsOpen()) {
            const auto acts = OverlayInput::Instance().ConsumePendingActions();
            for (OverlayAction a : acts) {
                if (a == OverlayAction::ToggleOpen) {
                    Open();
                    break;
                }
            }
        }
        return IsOpen();
    };

    auto renderCb = [](ID2D1RenderTarget* dc, float width, float height) -> bool {
        const std::string lang = I18nManager::Instance().GetActiveLanguage();
        return OverlayRenderer::Instance().RenderFrame(dc, width, height, lang);
    };

    auto closeCb = [this]() {
        Close();
    };

    if (!hook::DxgiPresentHookEngine::Instance().Start(selfModule, std::move(prepareCb), std::move(renderCb), std::move(closeCb))) {
        return false;
    }

    m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!m_stopEvent) return false;
    m_workerThread = CreateThread(nullptr, 0, WorkerThreadEntry, this, 0, nullptr);
    return m_workerThread != nullptr;
}

void Overlay::Stop() {
    if (m_stopping.exchange(true, std::memory_order_acq_rel)) return;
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
}

} // namespace cmm
