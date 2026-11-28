#pragma once

#include "cmm_present_backend.h"

#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <functional>

// 本文件：DxgiPresentHookEngine 引擎声明 —— DXGI/Streamline 双路 Present 钩子、交换链捕获与每帧回调接入
// This file: declares the DxgiPresentHookEngine — dual DXGI/Streamline Present hooking, swap-chain capture, and per-frame callback wiring.

namespace cmm::hook {

// Present 每帧准备回调（菜单关闭时仍调用以轮询热键；返回 true 表示本帧需要绘制）
// Per-frame prepare callback (still called while the menu is closed to poll hotkeys; return true when this frame should be drawn)
using PresentFramePrepareCallback = std::function<bool(HWND gameWindow)>;
// 菜单请求关闭通知回调
// Callback notifying that the menu requests to close
using PresentRequestCloseCallback = std::function<void()>;

// 与 CrimsonRoute 一致的 DXGI / Streamline Present Hook 引擎：
// DXGI / Streamline Present hook engine aligned with CrimsonRoute:
// - 独立函数 Hook 事务层（MH_QueueEnableHook/MH_ApplyQueued + 原子回滚 + 入口跳板诊断）
// - Independent function-hook transaction layer (MH_QueueEnableHook/MH_ApplyQueued + atomic rollback + entry-trampoline diagnostics)
// - 系统 DXGI 与 Streamline sl.interposer.dll 导出独立挂接（Streamline 优先防抢占）
// - Hooks the system DXGI and Streamline sl.interposer.dll exports independently (Streamline first to prevent preemption)
// - 捕获 CreateSwapChain / CreateSwapChainForHwnd / ForCoreWindow / ForComposition
// - Captures CreateSwapChain / CreateSwapChainForHwnd / ForCoreWindow / ForComposition
// - D3D12 DIRECT 队列与规范 COM 身份校验（防止 OptiScaler/Streamline 辅助链误配）
// - D3D12 DIRECT queue and canonical COM identity validation (prevents OptiScaler/Streamline side-chain mismatches)
// - 非阻塞 ResizeBuffers / ResizeBuffers1 状态机 + 逐缓冲 presentation queue 捕获
// - Non-blocking ResizeBuffers / ResizeBuffers1 state machine + per-buffer presentation queue capture
// - SetColorSpace1 色彩空间校验与延迟重绑
// - SetColorSpace1 color-space validation and deferred rebinding
// - 消费者到提供者逆序安全卸载 + ScopedRuntimeHookCall 在途排空
// - Safe reverse-order (consumer to provider) unhooking + ScopedRuntimeHookCall in-flight drain
class DxgiPresentHookEngine {
public:
    // 单例访问器
    // Singleton accessor
    static DxgiPresentHookEngine& Instance();

    // 安装全部钩子并注册每帧准备/渲染/关闭回调
    // Install all hooks and register the per-frame prepare/render/close callbacks
    bool Start(HMODULE selfModule,
               PresentFramePrepareCallback prepareCb,
               PresentRenderCallback renderCb,
               PresentRequestCloseCallback closeCb);
    // 卸载全部钩子并释放捕获状态
    // Remove all hooks and release captured state
    void Stop();

    // 后台线程周期检查后加载的 sl.interposer.dll
    // Periodically checks (from the background thread) for a late-loaded sl.interposer.dll
    void PollLateLoadedStreamline();

    // 获取捕获到的游戏窗口
    // Get the captured game window
    HWND GetCapturedGameWindow() const noexcept;
    // 交换链钩子是否已安装
    // Whether the swap-chain hook is installed
    bool IsSwapChainHooked() const noexcept;

    // DXGI 导出函数钩子位掩码（诊断用）
    // Bitmask of hooked DXGI exports (diagnostics)
    std::uint32_t GetDxgiExportHookMask() const noexcept;
    // Streamline 导出函数钩子位掩码（诊断用）
    // Bitmask of hooked Streamline exports (diagnostics)
    std::uint32_t GetStreamlineExportHookMask() const noexcept;
    // Factory 方法钩子位掩码（诊断用）
    // Bitmask of hooked factory methods (diagnostics)
    std::uint32_t GetFactoryMethodHookMask() const noexcept;
    // SwapChain 方法钩子位掩码（诊断用）
    // Bitmask of hooked swap-chain methods (diagnostics)
    std::uint32_t GetSwapChainHookMask() const noexcept;

    // 获取当前色彩模式：0=SDR, 1=scRGB (FP16), 2=HDR10_PQ (10-bit)
    // Get current color mode: 0=SDR, 1=scRGB (FP16), 2=HDR10_PQ (10-bit)
    int GetColorMode() const noexcept;
    // 获取 HDR 参考白电平亮度（nits）
    // Get HDR reference paper white luminance (in nits)
    float GetPaperWhiteNits() const noexcept;

private:
    DxgiPresentHookEngine() = default;
    ~DxgiPresentHookEngine() { Stop(); }
};

#ifdef CMM_UNIT_TESTS
// 仅供单元测试：直接驱动捕获表与游戏窗口锁定规则，无需 GPU
// Unit tests only: drive the capture table and the game-window latch rule directly, without a GPU
namespace testing {
bool ShouldReplaceOverlayGameWindow(HWND latched, HWND candidate, bool candidateCaptured);
void ResetCapturedSwapChains();
void RegisterCapturedSwapChain(std::uintptr_t identity, HWND outputWindow);
std::size_t CountCapturedSwapChainsForWindow(HWND outputWindow);
void StoreResizePresentQueues(std::uintptr_t identity, bool valid, unsigned bufferCount);
// 返回 -1=无记录，0=使用创建期队列，1=使用逐缓冲队列
// Returns -1 = no record, 0 = creation queue in use, 1 = per-back-buffer queues in use
int CapturedPresentQueueOverride(std::uintptr_t identity);
} // namespace testing
#endif

} // namespace cmm::hook
