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
using PresentRequestCloseCallback = std::function<void(bool targetUnavailable)>;
// 是否存在已启用且偏好帧生成前直绘的叠加层（无层时跳过全部预合成查询与同步）
// Whether any enabled overlay layer prefers pre-frame-generation drawing (skips all pre-FG queries when false)
using PresentPreFgHasLayersCallback = std::function<bool()>;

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
// - SetColorSpace1 色彩空间校验与原地更新
// - SetColorSpace1 color-space validation and in-place updates
// - 消费者到提供者逆序安全卸载 + ScopedRuntimeHookCall 在途排空
// - Safe reverse-order (consumer to provider) unhooking + ScopedRuntimeHookCall in-flight drain
class DxgiPresentHookEngine {
public:
    // 单例访问器
    // Singleton accessor
    static DxgiPresentHookEngine& Instance();

    // 任一启用图层均可为整帧请求插帧前绘制。
    // Any enabled layer can request pre-FG placement for the entire frame.
    bool Start(HMODULE selfModule,
               PresentFramePrepareCallback prepareCb,
               PresentRenderCallback renderCb,
               PresentRequestCloseCallback closeCb, bool allowWindowDiscovery = false,
               bool isolateComposition = false,
               PresentPreFgHasLayersCallback hasPreFgLayersCb = {});
    // 卸载全部钩子并释放捕获状态
    // Remove all hooks and release captured state
    bool Stop();

    // 后台线程周期检查后加载的 sl.interposer.dll
    // Periodically checks (from the background thread) for a late-loaded sl.interposer.dll
    void PollLateLoadedStreamline();
    // 后台线程周期校验交换链钩子：槽位目标变化时给新目标增量补装内联钩子，入口被移除或覆盖时只记录诊断，不与第三方抢钩
    // Periodically verifies swap-chain hooks from the background thread: additively reinstalls inline hooks on new slot targets, and only logs diagnostics when entries were removed or overlaid, never fighting third-party hooks
    void PollSwapChainHookIntegrity();
    // 输出全部观察链的钩子完整性快照（虚表是否换过、槽位目标模块、函数入口是否仍指向本模块），函数地址打码，只记模块名
    // Logs hook-integrity snapshots for all watched chains (whether vtables were swapped, slot target modules, whether entries still point at this module), with function addresses redacted and only module names recorded
    void LogSwapChainIntegritySnapshot();
    HANDLE ModuleNotificationEvent() const noexcept;

    // 获取捕获到的游戏窗口
    // Get the captured game window
    HWND GetCapturedGameWindow() const noexcept;
    // 交换链钩子是否已安装
    // Whether the swap-chain hook is installed
    bool IsSwapChainHooked() const noexcept;
    // 预热共享 GPU 绘制资源与合成着色器，避免首次打开菜单时卡顿。
    // Prewarm shared GPU drawing resources and composite shaders to avoid first-open hitches.
    void Prewarm() noexcept;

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

    // Present 入口累计调用次数，用于区分"我们的 Present 钩子不在链上"与"钩子已调用但在内部提前返回"
    // Cumulative Present entry count, used to separate "our Present hook is not in the chain" from
    // "the hook ran and returned early inside"
    std::uint64_t GetPresentEntryCount() const noexcept;

    // 获取当前色彩模式：0=SDR, 1=scRGB (FP16), 2=HDR10_PQ (10-bit)
    // Get current color mode: 0=SDR, 1=scRGB (FP16), 2=HDR10_PQ (10-bit)
    int GetColorMode() const noexcept;
    // 获取 HDR 参考白电平亮度（nits）
    // Get HDR reference paper white luminance (in nits)
    float GetPaperWhiteNits() const noexcept;
    // 获取当前绑定的 DXGI 色彩空间（DXGI_COLOR_SPACE_TYPE）；呈现后端未绑定时返回 -1
    // Get the currently bound DXGI color space (DXGI_COLOR_SPACE_TYPE); -1 while the present backend is unbound
    int GetBoundColorSpace() const noexcept;
    // 查询最近一帧的呈现统计：帧序号、Present 前的 QPC 值、时钟频率与帧间隔秒数
    // Query the latest present statistics: frame index, QPC read before Present, clock frequency and frame interval in seconds
    void GetFrameStats(std::uint64_t* out_frame_index, std::int64_t* out_present_qpc,
                       double* out_qpc_frequency, float* out_frame_seconds) const noexcept;
    // 帧号计数器：自进程启动以来被接受的呈现帧数，单调递增且不随统计快照重置
    // Frame counter: accepted presented frames since process start, monotonically increasing and not reset with the stats snapshot
    std::uint64_t GetFrameCounter() const noexcept;

    // 游戏帧平均亮度（0.0-1.0）；仅 PRESENT 后端且菜单打开时定期更新，其余情况返回 0.5。
    // Average game-frame brightness (0.0-1.0); updated periodically only on the PRESENT backend while the menu
    // is open; returns 0.5 otherwise.
    float GetGameFrameBrightness() const noexcept;
    // 声明/撤销自动透明度所需的游戏帧副本需求（由 Overlay 根据菜单开关与配置调用）。
    // Declare/revoke the game-frame copy demand needed by auto-opacity (called by Overlay from menu state and config).
    void SetAutoOpacityGameFrameDemand(bool wanted) noexcept;

    // 呈现后端当前绑定状态，供诊断页展示渲染路径与后台缓冲规格
    // Current present-backend binding, used by the diagnostics page for the render path and back-buffer size
    struct BackendSnapshot {
        bool bound = false;
        bool d3d12 = false;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        int color_mode = 0;
        float paper_white_nits = 0.0f;
        bool gpu_submit_failed = false;
    };
    BackendSnapshot GetBackendSnapshot() const noexcept;

private:
    DxgiPresentHookEngine() = default;
    ~DxgiPresentHookEngine() { Stop(); }
};

#ifdef CMM_UNIT_TESTS
// 仅供单元测试：直接驱动捕获表与游戏窗口锁定规则，无需 GPU
// Unit tests only: drive the capture table and the game-window latch rule directly, without a GPU
namespace testing {
bool CheckSwapChainHookCache();
bool CheckWindowReplacement(IDXGISwapChain* chain, IDXGISwapChain* inner, HWND window);
bool ShouldReplaceOverlayGameWindow(HWND latched, HWND candidate, bool candidateCaptured);
// 检查交换链钩子组合是否足以同时呈现和 resize
// Check whether a swap-chain hook combination supports both presenting and resizing
bool HasDrawableSwapChainHooks(std::uint32_t mask);
void ResetCapturedSwapChains();
void RegisterCapturedSwapChain(std::uintptr_t identity, HWND outputWindow);
std::size_t CountCapturedSwapChainsForWindow(HWND outputWindow);
void StoreResizePresentQueues(std::uintptr_t identity, bool valid, unsigned bufferCount);
PresentTarget TestPresentTarget(IDXGISwapChain* chain, ID3D12CommandQueue* queue);
PresentTarget TestResizeTarget(IDXGISwapChain3* chain, UINT count, IUnknown* const* queues);
bool CheckNativeQueue(IDXGISwapChain3* chain, ID3D12CommandQueue* initial,
                      IUnknown* const* queues, ID3D12CommandQueue* expected);
// -1 无记录，0 创建期队列，1 逐缓冲队列，2 等待有效队列
// -1 missing, 0 creation queue, 1 per-buffer queues, 2 waiting for a valid queue
int CapturedPresentQueueOverride(std::uintptr_t identity);
} // namespace testing
#endif

} // namespace cmm::hook
