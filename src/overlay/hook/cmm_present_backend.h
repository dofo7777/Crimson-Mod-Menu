#pragma once

#include <windows.h>
#include <d2d1.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <d3d12.h>
#include <dwrite.h>
#include <dxgi1_4.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>

// 本文件：PresentBackend 渲染后端声明 —— D3D12 原生命令列表合成、D3D11 兼容路径与软件 D2D DIB 回退，覆盖 SDR/scRGB/HDR10
// This file: declares the PresentBackend render backend — native D3D12 command-list compositing, the D3D11 compatibility path, and the software D2D DIB fallback, covering SDR/scRGB/HDR10.

namespace cmm::hook {

// 渲染回调：由 Present 钩子在软件 D2D DIB 上完成本帧 UI 绘制，返回 false 表示请求关闭菜单
// Render callback: invoked by the Present hook to draw the UI frame on the software D2D DIB; returning false requests closing the menu
using PresentRenderCallback = std::function<bool(ID2D1RenderTarget* dc, float width, float height)>;

// 判断是否为支持的颜色空间（对齐 CrimsonRoute IsSupportedPresentColorSpace）
// Whether the color space is supported (aligned with CrimsonRoute IsSupportedPresentColorSpace)
bool IsSupportedPresentColorSpace(DXGI_COLOR_SPACE_TYPE colorSpace) noexcept;

// 查询窗口所在显示器的 Windows SDR 白参考亮度（nits）
// Query the Windows SDR white reference level (nits) of the monitor hosting the window
bool QueryMonitorSdrWhiteNits(HWND hwnd, float* outNits);

// 从交换链读取绑定的 HWND
// Read the bound HWND from a swap chain
HWND GetSwapChainWindow(IDXGISwapChain* swapChain);

// COM 规范身份标识比较（用于验证 Queue 与 SwapChain 是否属于同一 D3D12 Device）
// Canonical COM identity comparison (verifies that a queue and a swap chain belong to the same D3D12 device)
std::uintptr_t CanonicalComIdentityToken(IUnknown* obj);
bool SameCanonicalComIdentity(IUnknown* left, IUnknown* right);
bool QueueMatchesSwapChainDevice(IDXGISwapChain* swapChain, ID3D12CommandQueue* queue);

// Present 渲染后端：D3D12 原生命令列表 + D3D11 兼容 + 软件 D2D DIB 合成
// Present render backend: native D3D12 command lists + D3D11 compatibility + software D2D DIB compositing
// 零 D3D11On12、零第三方代理设备冲突，完整支持 SDR sRGB / scRGB / HDR10 PQ (Full & Studio)
// Zero D3D11On12 and zero third-party proxy-device conflicts; full support for SDR sRGB / scRGB / HDR10 PQ (Full & Studio)
class PresentBackend {
public:
    // 后台缓冲与帧槽上限（魔法数字 8：DXGI 交换链最多 8 个 backbuffer，帧槽与之对齐）
    // Back-buffer and frame-slot cap (magic number 8: a DXGI swap chain has at most 8 back buffers; frame slots are aligned with that)
    static constexpr std::size_t kMaxBackBuffers = 8;
    static constexpr std::size_t kFrameSlots     = 8;

    PresentBackend() = default;
    ~PresentBackend() { ReleaseAll(); }

    PresentBackend(const PresentBackend&) = delete;
    PresentBackend& operator=(const PresentBackend&) = delete;

    // 尝试无等待释放 GPU 资源（用于 ResizeBuffers 回调内，绝不阻塞游戏线程）
    // Try to release GPU resources without waiting (used inside the ResizeBuffers callback; never blocks the game thread)
    bool TryReleaseGpuResourcesWithoutWait();

    // 释放 GPU 资源（waitForGpu=true 仅用于卸载阶段等待 GPU 空闲）
    // Release GPU resources (waitForGpu=true only during unload, when waiting for the GPU to go idle)
    void ReleaseGpuResources(bool waitForGpu);

    // 彻底释放全部资源（包括 D2D/DWrite 工厂）
    // Release everything, including the D2D/DWrite factories
    void ReleaseAll();

    // 绑定 D3D12 交换链（传入已验证的 DIRECT 队列，本函数接管其引用并在失败时释放）
    // Bind a D3D12 swap chain (takes over the reference of the validated DIRECT queue and releases it on failure)
    bool BindD3D12(IDXGISwapChain* swapChain, ID3D12CommandQueue* directQueue,
                   DXGI_COLOR_SPACE_TYPE hintedColorSpace, bool colorSpaceHintValid);

    // 绑定 D3D11 交换链
    // Bind a D3D11 swap chain
    bool BindD3D11(IDXGISwapChain* swapChain,
                   DXGI_COLOR_SPACE_TYPE hintedColorSpace, bool colorSpaceHintValid);

    // 确保软件 D2D DIB 渲染目标就绪
    // Ensure the software D2D DIB render target is ready
    bool EnsureSoftwareDib(HMODULE selfModule);
    // 尝试初始化硬件 GPU D2D 渲染目标（独立 D3D11 + 共享纹理直通 D3D12，失败时自动回退软件 DIB）
    // Try to initialize a hardware GPU D2D target (standalone D3D11 + shared-texture passthrough to D3D12; falls back to the software DIB on failure)
    bool EnsureGpuD2dTarget(HMODULE selfModule);

    // 渲染一帧并提交至当前交换链 backbuffer；返回绘制结果与是否保持打开
    // Render one frame and submit it to the current swap-chain back buffer; returns the draw result and whether to stay open
    struct FrameResult {
        bool keepOpen = true;
        bool recreateTarget = false;
        bool submitted = false;
        // 交换链尺寸/格式/缓冲数已与绑定时不同（未被钩住的 resize 或同地址重建），需要重新绑定
        // The swap chain's size/format/buffer count differs from the bound state (untracked resize or recreate at the same address); a rebind is needed
        bool swapChainChanged = false;
    };
    FrameResult RenderAndSubmit(IDXGISwapChain* swapChain, ID3D12CommandQueue* perFrameQueue,
                                HMODULE selfModule, const PresentRenderCallback& renderCb);

    bool IsBound() const noexcept { return m_bound; }
    // 颜色通知线程只读取已发布的绑定状态，不访问正在重建的渲染资源。
    // The color notification thread only reads published bind state, never resources being rebuilt.
    bool MatchesBoundColorSpace(IDXGISwapChain* chain, DXGI_COLOR_SPACE_TYPE color) const noexcept {
        return m_colorSpaceChain.load(std::memory_order_acquire) == chain &&
            m_boundColorSpace.load(std::memory_order_acquire) == static_cast<int>(color);
    }
    bool IsD3D12() const noexcept { return m_isD3D12; }
    IDXGISwapChain* GetBoundSwapChain() const noexcept { return m_swapChain; }
    HWND GetBoundWindow() const noexcept { return m_hwnd; }
    UINT GetWidth() const noexcept { return m_width; }
    UINT GetHeight() const noexcept { return m_height; }
    bool IsGpuSubmitFailed() const noexcept { return m_gpuSubmitFailed.load(std::memory_order_acquire); }
    // 获取当前色彩模式：0=SDR, 1=scRGB (FP16), 2=HDR10_PQ (10-bit)
    // Get current color mode: 0=SDR, 1=scRGB (FP16), 2=HDR10_PQ (10-bit)
    int GetColorMode() const noexcept { return static_cast<int>(m_colorMode + 0.1f); }
    // 获取 HDR 参考白电平亮度（nits）
    // Get HDR reference paper white luminance (in nits)
    float GetPaperWhiteNits() const noexcept { return m_sdrWhiteNits; }

private:
    // 释放软件 DIB 资源
    // Release the software DIB resources
    void ReleaseSoftwareDib();
    // 释放硬件 GPU D2D 目标资源
    // Release the hardware GPU D2D target resources
    void ReleaseGpuD2dTarget();
    // 等待 D3D12 队列空闲
    // Wait for the D3D12 queue to go idle
    void WaitD3D12Idle();
    bool IsD3D12GpuIdle() const noexcept;
    // 按格式与窗口配置交换链色彩空间（SDR sRGB / scRGB / HDR10 PQ）
    // Configure the swap-chain color space for the format and window (SDR sRGB / scRGB / HDR10 PQ)
    void ConfigureColorSpace(DXGI_FORMAT fmt, HWND wnd,
                             DXGI_COLOR_SPACE_TYPE hintedColorSpace, bool colorSpaceHintValid);
    // 通过 D3D12 命令队列提交当前帧
    // Submit the current frame through a D3D12 command queue
    bool SubmitD3D12(IDXGISwapChain* swapChain, ID3D12CommandQueue* queueOverride);
    // 通过 D3D11 设备上下文提交当前帧
    // Submit the current frame through a D3D11 device context
    bool SubmitD3D11(IDXGISwapChain* swapChain);
    // 交换链当前描述是否仍与绑定状态一致
    // Whether the swap chain's current desc still matches the bound state
    bool SwapChainMatchesBinding(IDXGISwapChain* swapChain) const;

    // 绑定状态
    // Bind state
    bool                  m_bound = false;
    std::atomic<IDXGISwapChain*> m_colorSpaceChain{nullptr};
    std::atomic<int> m_boundColorSpace{-1};
    bool                  m_isD3D12 = false;
    // 仅作身份比较，不持有引用：持有交换链引用会阻止游戏销毁并重建它（DLSS/显示模式切换）
    // Identity comparison only, no reference held: holding one would stop the game from destroying and recreating it (DLSS / display-mode switch)
    IDXGISwapChain*       m_swapChain = nullptr;
    HWND                  m_hwnd = nullptr;
    UINT                  m_width = 0;
    UINT                  m_height = 0;
    UINT                  m_bufferCount = 0;
    DXGI_FORMAT           m_format = DXGI_FORMAT_UNKNOWN;
    // 色彩模式：0=SDR, 1=scRGB, 2=HDR10_PQ
    // Color mode: 0=SDR, 1=scRGB, 2=HDR10_PQ
    float                 m_colorMode = 0.0f;
    float                 m_sdrWhiteNits = 200.0f;
    float                 m_studioRange = 0.0f;
    // GPU 提交是否失败（失败后回退软件 DIB）
    // Whether GPU submission failed (falls back to the software DIB afterwards)
    std::atomic<bool>     m_gpuSubmitFailed{false};

    // 软件 D2D DIB 资源
    // Software D2D DIB resources
    ID2D1Factory*         m_d2dFactory = nullptr;
    IDWriteFactory*       m_dwriteFactory = nullptr;
    ID2D1DCRenderTarget*  m_d2dTarget = nullptr;
    HDC                   m_dibDc = nullptr;
    HBITMAP               m_dibBitmap = nullptr;
    HGDIOBJ               m_dibPrevObj = nullptr;
    std::uint8_t*         m_dibPixels = nullptr;
    UINT                  m_dibStride = 0;

    // 硬件 GPU D2D 资源（独立 D3D11 设备 + 共享纹理）
    // Hardware GPU D2D resources (standalone D3D11 device + shared texture)
    bool                  m_gpuOverlayAttempted = false;
    bool                  m_gpuOverlayActive = false;
    ID3D11Device*         m_gpuD3d11Device = nullptr;
    ID3D11DeviceContext*  m_gpuD3d11Ctx = nullptr;
    ID3D11Texture2D*      m_gpuD3d11Tex = nullptr;
    // 共享 fence 在 GPU 队列间交接纹理，避免 CPU 轮询和跨帧读写竞争。
    // Shared fences hand textures between GPU queues without CPU polling or cross-frame read/write races.
    ID3D11DeviceContext4* m_gpuContext4 = nullptr;
    ID3D11Fence*         m_gpuFence11 = nullptr;
    ID3D12Fence*         m_gpuFence12 = nullptr;
    UINT64               m_gpuFenceValue = 0, m_gpuWriteDone = 0, m_gpuReadDone = 0;
    ID2D1RenderTarget*    m_gpuD2dTarget = nullptr;

    // D3D12 资源
    // D3D12 resources
    ID3D12Device*               m_d3d12Device = nullptr;
    ID3D12CommandQueue*         m_d3d12Queue = nullptr;
    ID3D12DescriptorHeap*       m_rtvHeap = nullptr;
    UINT                        m_rtvStride = 0;
    // 不跨帧持有 backbuffer：每帧 GetBuffer、重写 RTV、提交后立即释放，否则 ResizeBuffers/重建交换链会失败
    // No back buffer is held across frames: each frame GetBuffer, rewrite the RTV and release right after submission; otherwise ResizeBuffers / swap-chain recreation fails
    ID3D12RootSignature*        m_rootSig = nullptr;
    ID3D12PipelineState*        m_psoBlend = nullptr;
    ID3D12PipelineState*        m_psoOverwrite = nullptr;
    ID3D12DescriptorHeap*       m_srvHeap = nullptr;
    UINT                        m_srvStride = 0;
    ID3D12Resource*             m_overlayTex = nullptr;
    D3D12_RESOURCE_STATES       m_overlayTexState = D3D12_RESOURCE_STATE_COPY_DEST;
    ID3D12Resource*             m_sceneTex = nullptr;
    D3D12_RESOURCE_STATES       m_sceneTexState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    UINT                        m_uploadRowPitch = 0;
    // 每帧槽的命令分配器/命令列表/上传缓冲（环形复用，避免每帧分配）
    // Per-frame-slot command allocators/lists/upload buffers (ring-reused to avoid per-frame allocation)
    std::array<ID3D12CommandAllocator*, kFrameSlots>    m_allocators{};
    std::array<ID3D12GraphicsCommandList*, kFrameSlots> m_cmdLists{};
    std::array<ID3D12Resource*, kFrameSlots>            m_uploadBuffers{};
    std::array<std::uint8_t*, kFrameSlots>              m_uploadMapped{};
    std::array<UINT64, kFrameSlots>                     m_slotFenceValues{};
    ID3D12Fence*                m_fence = nullptr;
    HANDLE                      m_fenceEvent = nullptr;
    UINT64                      m_nextFenceValue = 0;
    std::size_t                 m_nextSlot = 0;

    // D3D11 资源
    // D3D11 resources
    ID3D11Device*             m_d3d11Device = nullptr;
    ID3D11DeviceContext*      m_d3d11Ctx = nullptr;
    ID3D11Texture2D*          m_d3d11OverlayTex = nullptr;
    ID3D11ShaderResourceView* m_d3d11OverlaySrv = nullptr;
    ID3D11Texture2D*          m_d3d11SceneTex = nullptr;
    ID3D11ShaderResourceView* m_d3d11SceneSrv = nullptr;
    ID3D11VertexShader*       m_d3d11Vs = nullptr;
    ID3D11PixelShader*        m_d3d11Ps = nullptr;
    ID3D11Buffer*             m_d3d11Cb = nullptr;
    ID3D11BlendState*         m_d3d11Blend = nullptr;
    ID3D11BlendState*         m_d3d11Overwrite = nullptr;
    ID3D11RasterizerState*    m_d3d11Raster = nullptr;
    ID3D11SamplerState*       m_d3d11Sampler = nullptr;
};

} // namespace cmm::hook
