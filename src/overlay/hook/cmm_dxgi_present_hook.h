#pragma once

#include "cmm_present_backend.h"

#include <windows.h>
#include <cstdint>
#include <functional>

namespace cmm::hook {

// Present 每帧准备回调（菜单关闭时仍调用以轮询热键；返回 true 表示本帧需要绘制）
using PresentFramePrepareCallback = std::function<bool(HWND gameWindow)>;
// 菜单请求关闭通知回调
using PresentRequestCloseCallback = std::function<void()>;

// 与 CrimsonRoute 一致的 DXGI / Streamline Present Hook 引擎：
// - 独立函数 Hook 事务层（MH_QueueEnableHook/MH_ApplyQueued + 原子回滚 + 入口跳板诊断）
// - 系统 DXGI 与 Streamline sl.interposer.dll 导出独立挂接（Streamline 优先防抢占）
// - 捕获 CreateSwapChain / CreateSwapChainForHwnd / ForCoreWindow / ForComposition
// - D3D12 DIRECT 队列与规范 COM 身份校验（防止 OptiScaler/Streamline 辅助链误配）
// - 非阻塞 ResizeBuffers / ResizeBuffers1 状态机 + 逐缓冲 presentation queue 捕获
// - SetColorSpace1 色彩空间校验与延迟重绑
// - 消费者到提供者逆序安全卸载 + ScopedRuntimeHookCall 在途排空
class DxgiPresentHookEngine {
public:
    static DxgiPresentHookEngine& Instance();

    bool Start(HMODULE selfModule,
               PresentFramePrepareCallback prepareCb,
               PresentRenderCallback renderCb,
               PresentRequestCloseCallback closeCb);
    void Stop();

    // 后台线程周期检查后加载的 sl.interposer.dll
    void PollLateLoadedStreamline();

    HWND GetCapturedGameWindow() const noexcept;
    bool IsSwapChainHooked() const noexcept;

    std::uint32_t GetDxgiExportHookMask() const noexcept;
    std::uint32_t GetStreamlineExportHookMask() const noexcept;
    std::uint32_t GetFactoryMethodHookMask() const noexcept;
    std::uint32_t GetSwapChainHookMask() const noexcept;

private:
    DxgiPresentHookEngine() = default;
    ~DxgiPresentHookEngine() { Stop(); }
};

} // namespace cmm::hook
