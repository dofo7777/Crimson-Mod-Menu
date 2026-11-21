#pragma once

#include <windows.h>
#include <d2d1.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dwrite.h>
#include <dxgi1_4.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>

namespace cmm::hook {

// 渲染回调：由 Present 钩子在软件 D2D DIB 上完成本帧 UI 绘制，返回 false 表示请求关闭菜单
using PresentRenderCallback = std::function<bool(ID2D1RenderTarget* dc, float width, float height)>;

// 判断是否为支持的颜色空间（对齐 CrimsonRoute IsSupportedPresentColorSpace）
bool IsSupportedPresentColorSpace(DXGI_COLOR_SPACE_TYPE colorSpace) noexcept;

// 查询窗口所在显示器的 Windows SDR 白参考亮度（nits）
bool QueryMonitorSdrWhiteNits(HWND hwnd, float* outNits);

// 从交换链读取绑定的 HWND
HWND GetSwapChainWindow(IDXGISwapChain* swapChain);

// COM 规范身份标识比较（用于验证 Queue 与 SwapChain 是否属于同一 D3D12 Device）
std::uintptr_t CanonicalComIdentityToken(IUnknown* obj);
bool SameCanonicalComIdentity(IUnknown* left, IUnknown* right);
bool QueueMatchesSwapChainDevice(IDXGISwapChain* swapChain, ID3D12CommandQueue* queue);

// Present 渲染后端：D3D12 原生命令列表 + D3D11 兼容 + 软件 D2D DIB 合成
// 零 D3D11On12、零第三方代理设备冲突，完整支持 SDR sRGB / scRGB / HDR10 PQ (Full & Studio)
class PresentBackend {
public:
    static constexpr std::size_t kMaxBackBuffers = 8;
    static constexpr std::size_t kFrameSlots     = 8;

    PresentBackend() = default;
    ~PresentBackend() { ReleaseAll(); }

    PresentBackend(const PresentBackend&) = delete;
    PresentBackend& operator=(const PresentBackend&) = delete;

    // 尝试无等待释放 GPU 资源（用于 ResizeBuffers 回调内，绝不阻塞游戏线程）
    bool TryReleaseGpuResourcesWithoutWait();

    // 释放 GPU 资源（waitForGpu=true 仅用于卸载阶段等待 GPU 空闲）
    void ReleaseGpuResources(bool waitForGpu);

    // 彻底释放全部资源（包括 D2D/DWrite 工厂）
    void ReleaseAll();

    // 绑定 D3D12 交换链（传入已验证的 DIRECT 队列，本函数接管其引用并在失败时释放）
    bool BindD3D12(IDXGISwapChain* swapChain, ID3D12CommandQueue* directQueue,
                   DXGI_COLOR_SPACE_TYPE hintedColorSpace, bool colorSpaceHintValid);

    // 绑定 D3D11 交换链
    bool BindD3D11(IDXGISwapChain* swapChain,
                   DXGI_COLOR_SPACE_TYPE hintedColorSpace, bool colorSpaceHintValid);

    // 确保软件 D2D DIB 渲染目标就绪
    bool EnsureSoftwareDib(HMODULE selfModule);
    // 尝试初始化硬件 GPU D2D 渲染目标（独立 D3D11 + 共享纹理直通 D3D12，失败时自动回退软件 DIB）
    bool EnsureGpuD2dTarget(HMODULE selfModule);

    // 渲染一帧并提交至当前交换链 backbuffer；返回绘制结果与是否保持打开
    struct FrameResult {
        bool keepOpen = true;
        bool recreateTarget = false;
        bool submitted = false;
    };
    FrameResult RenderAndSubmit(IDXGISwapChain* swapChain, ID3D12CommandQueue* perFrameQueue,
                                HMODULE selfModule, const PresentRenderCallback& renderCb);

    bool IsBound() const noexcept { return m_bound; }
    bool IsD3D12() const noexcept { return m_isD3D12; }
    IDXGISwapChain* GetBoundSwapChain() const noexcept { return m_swapChain; }
    HWND GetBoundWindow() const noexcept { return m_hwnd; }
    UINT GetWidth() const noexcept { return m_width; }
    UINT GetHeight() const noexcept { return m_height; }
    bool IsGpuSubmitFailed() const noexcept { return m_gpuSubmitFailed.load(std::memory_order_acquire); }

private:
    void ReleaseSoftwareDib();
    void ReleaseGpuD2dTarget();
    void WaitD3D12Idle();
    bool IsD3D12GpuIdle() const noexcept;
    void ConfigureColorSpace(DXGI_FORMAT fmt, HWND wnd,
                             DXGI_COLOR_SPACE_TYPE hintedColorSpace, bool colorSpaceHintValid);
    bool SubmitD3D12(IDXGISwapChain* swapChain, ID3D12CommandQueue* queueOverride);
    bool SubmitD3D11(IDXGISwapChain* swapChain);

    bool                  m_bound = false;
    bool                  m_isD3D12 = false;
    IDXGISwapChain*       m_swapChain = nullptr;
    IDXGISwapChain3*      m_swapChain3 = nullptr;
    HWND                  m_hwnd = nullptr;
    UINT                  m_width = 0;
    UINT                  m_height = 0;
    UINT                  m_bufferCount = 0;
    DXGI_FORMAT           m_format = DXGI_FORMAT_UNKNOWN;
    float                 m_colorMode = 0.0f; // 0=SDR, 1=scRGB, 2=HDR10_PQ
    float                 m_sdrWhiteNits = 200.0f;
    float                 m_studioRange = 0.0f;
    std::atomic<bool>     m_gpuSubmitFailed{false};

    // 软件 D2D DIB 资源
    ID2D1Factory*         m_d2dFactory = nullptr;
    IDWriteFactory*       m_dwriteFactory = nullptr;
    ID2D1DCRenderTarget*  m_d2dTarget = nullptr;
    HDC                   m_dibDc = nullptr;
    HBITMAP               m_dibBitmap = nullptr;
    HGDIOBJ               m_dibPrevObj = nullptr;
    std::uint8_t*         m_dibPixels = nullptr;
    UINT                  m_dibStride = 0;

    // 硬件 GPU D2D 资源（独立 D3D11 设备 + 共享纹理）
    bool                  m_gpuOverlayAttempted = false;
    bool                  m_gpuOverlayActive = false;
    ID3D11Device*         m_gpuD3d11Device = nullptr;
    ID3D11DeviceContext*  m_gpuD3d11Ctx = nullptr;
    ID3D11Texture2D*      m_gpuD3d11Tex = nullptr;
    ID3D11Query*          m_gpuD3d11Query = nullptr;
    ID2D1RenderTarget*    m_gpuD2dTarget = nullptr;

    // D3D12 资源
    ID3D12Device*               m_d3d12Device = nullptr;
    ID3D12CommandQueue*         m_d3d12Queue = nullptr;
    ID3D12DescriptorHeap*       m_rtvHeap = nullptr;
    UINT                        m_rtvStride = 0;
    std::array<ID3D12Resource*, kMaxBackBuffers> m_backBuffers{};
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
    ID3D11Device*             m_d3d11Device = nullptr;
    ID3D11DeviceContext*      m_d3d11Ctx = nullptr;
    std::array<ID3D11RenderTargetView*, kMaxBackBuffers> m_d3d11Rtvs{};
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
