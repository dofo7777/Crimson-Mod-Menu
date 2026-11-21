#pragma once

#include <windows.h>
#include <atomic>

namespace cmm {

// DXGI Present Hook 叠加层宿主（复用 CrimsonRoute 同款 D3D12 原生 DIB 上传合成 + Streamline 解包 + HDR/SDR 支持）
class Overlay {
public:
    static Overlay& Instance();

    // 安装 DXGI Factory / SwapChain / Present 钩子并启动后台输入维护线程
    bool Start(HMODULE selfModule);
    void Stop();

    // 菜单开启/关闭状态控制
    bool IsOpen() const noexcept { return m_isOpen.load(std::memory_order_acquire); }
    void Open();
    void Close();
    void ToggleOpen();

    HWND GetGameWindow() const noexcept { return m_gameWindow.load(std::memory_order_acquire); }

private:
    Overlay() = default;
    ~Overlay() { Stop(); }

    static DWORD WINAPI WorkerThreadEntry(void* param);
    void WorkerLoop();

    HMODULE            m_selfModule = nullptr;
    HANDLE             m_workerThread = nullptr;
    HANDLE             m_stopEvent = nullptr;
    std::atomic<bool>  m_isOpen{false};
    std::atomic<bool>  m_stopping{false};
    std::atomic<HWND>  m_gameWindow{nullptr};
    ULONGLONG          m_lastToggleTick = 0;
};

} // namespace cmm
