#pragma once

#include <windows.h>
#include "crimson_mod_menu_api.h"
#include "rendering/cmm_gfx.h"
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include "rendering/cmm_gpu_draw.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <memory>

// 本文件：GpuBackend 渲染后端声明 —— D3D12 原生命令列表合成与 GPU 绘制，覆盖 SDR/scRGB/HDR10
// This file: declares the GpuBackend render backend — native D3D12 command-list compositing and GPU drawing, covering SDR/scRGB/HDR10.

namespace cmm::hook {

// 渲染回调仅负责绘制，菜单生命周期由界面控制器管理。
// The render callback draws the frame. The UI controller owns the menu lifecycle.
using PresentRenderCallback = std::function<void(gfx::Surface* dc, float width, float height)>;

// 游戏画面副本：宿主自有纹理，供带模糊的层采样；只给宿主层解析器读，绝不交给模组。
// 句柄按后端分开，解析器按当前后端取用，另一侧保持空指针。
// The game-frame copy: a host-owned texture that blurred layers sample. It is readable only by the host's layer
// resolver and is never handed to a mod. The handles are per backend, so the resolver takes the one that matches
// the active backend and the other stays null.
struct GameFrameTexture {
    // D3D12 后端：可读副本资源与它当前所处的资源状态。副本常驻 GENERIC_READ（同时含 COPY_SOURCE 与
    // PIXEL_SHADER_RESOURCE），因此既能当拷贝源铺进层目标，之后也能直接采样，状态跟踪无需跨对象同步。
    // D3D12 backend: the readable copy resource and the state it currently sits in. The copy rests in
    // GENERIC_READ (both COPY_SOURCE and PIXEL_SHADER_RESOURCE), so it can seed layer targets as a copy
    // source and later be sampled directly, with no cross-object state sync.
    ID3D12Resource*       d3d12 = nullptr;
    D3D12_RESOURCE_STATES d3d12State = D3D12_RESOURCE_STATE_GENERIC_READ;
    // D3D11 后端：可读副本的着色器资源视图
    // D3D11 backend: the shader resource view of the readable copy
    ID3D11ShaderResourceView* d3d11 = nullptr;
    unsigned    width = 0;
    unsigned    height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    bool Ready() const noexcept { return d3d12 != nullptr || d3d11 != nullptr; }
};

// 游戏画面副本能力：只有被钩住的 D3D12/D3D11 呈现路径握着游戏交换链，也才谈得上在绘制前拷一帧下来。
// DirectComposition 路径为假；DirectComposition 隔离态同样为假，因为隔离窗口完全脱离游戏交换链。
// Game-frame copy capability: only the hooked D3D12/D3D11 present path owns the game swap chain, so only there can
// a frame be copied before drawing. It is false under DirectComposition, and false in the isolated DirectComposition
// mode as well, because the isolated window is detached from the game swap chain entirely.
bool SupportsGameFrameCapture(CrimsonOverlayBackend backend) noexcept;

// 判断是否为支持的颜色空间
// Whether the color space is supported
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
Microsoft::WRL::ComPtr<IDXGISwapChain> HoldCapturedChain(IDXGISwapChain* key);
bool QueueMatchesSwapChainDevice(IDXGISwapChain* swapChain, ID3D12CommandQueue* queue);

// 每次呈现只选择一次队列与缓冲。目标仅在当前呈现调用中有效。
// Select the queue and buffer together. This target lives only for the current Present call.
struct PresentTarget {
    IDXGISwapChain* chain = nullptr;
    Microsoft::WRL::ComPtr<IDXGISwapChain> retained;
    DXGI_SWAP_CHAIN_DESC display{};
    std::uintptr_t identity = 0;
    bool allowPresentLayers = true;
    Microsoft::WRL::ComPtr<IDXGISwapChain3> chain3;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> presentQueue;
    std::uint64_t revision = 0;
    UINT index = 0;
    bool native = false;
    bool perBuffer = false;
    // 游戏 UI 颜色附件只在本次提交内借用，不能通过代理交换链重新取得。
    // Borrow the game's UI color for this submission only. Never reacquire it through a proxy.
    ID3D12Resource* uiColor = nullptr;
    ID3D12GraphicsCommandList* uiList = nullptr;
    D3D12_RESOURCE_STATES uiState = D3D12_RESOURCE_STATE_COMMON;

    bool Current(const char* stage) const;
#ifdef CMM_UNIT_TESTS
    void SnapshotRevisionForTest();
#endif
    const char* Source() const { return perBuffer ? "resize1" : (native ? "inner_factory" : "factory"); }
};

// UI Hook D3D12 渲染后端：原生命令列表录制、合成与游戏画面采样
// UI Hook D3D12 render backend: native command-list recording, compositing and game-frame capture
// 菜单回调把界面记录进 GPU 实例批次，由原生命令列表一次提交；完整支持 SDR sRGB / scRGB / HDR10 PQ (Full & Studio)
// The menu callback records the UI into a GPU instance batch submitted by one native command list, with full support for SDR sRGB / scRGB / HDR10 PQ (Full & Studio)
class GpuBackend {
public:
    // 后台缓冲与帧槽上限（魔法数字 8：DXGI 交换链最多 8 个 backbuffer，帧槽与之对齐）
    // Back-buffer and frame-slot cap (magic number 8: a DXGI swap chain has at most 8 back buffers; frame slots are aligned with that)
    static constexpr std::size_t kMaxBackBuffers = 8;
    static constexpr std::size_t kFrameSlots     = 8;

    GpuBackend() = default;
    ~GpuBackend() { ReleaseAll(); }

    GpuBackend(const GpuBackend&) = delete;
    GpuBackend& operator=(const GpuBackend&) = delete;

    // 尝试无等待释放 GPU 资源（用于 ResizeBuffers 回调内，绝不阻塞游戏线程）
    // Try to release GPU resources without waiting (used inside the ResizeBuffers callback; never blocks the game thread)
    bool TryReleaseGpuResourcesWithoutWait(bool notifyLayers = true);
    // 调整前通知模组，不等待游戏的命令队列。
    // Notify mods before resize without waiting for the game queue.
    void BeforeResize(IDXGISwapChain* swapChain);
    bool ReadyToRebind() noexcept { return !m_bound || IsD3D12GpuIdle(); }

    // 释放 GPU 资源（waitForGpu=true 用于卸载及交换链替换）
    // Release GPU resources (waitForGpu=true during unload and swap-chain replacement)
    void ReleaseGpuResources(bool waitForGpu);

    // 交换链身份之外是否仍可沿用当前绑定：尺寸、格式与 D3D12 设备一致时，另一条交换链可直接复用同一套后端资源
    // Whether the current binding can still serve this swap chain: another swap chain reuses the same backend resources while size, format and the D3D12 device match
    bool CanSubmitOn(IDXGISwapChain* swapChain) const;
    DXGI_FORMAT DrawFormat() const noexcept { return m_format; }
    static DXGI_FORMAT UiViewFormat(DXGI_FORMAT format) noexcept;
    bool SubmitNativeHud(const PresentTarget& present, bool clearTarget = false);

    // 彻底释放全部资源（包括缓存的合成着色器字节码）
    // Release everything, including the cached composite shader blobs
    void ReleaseAll();

    // 绑定 D3D12 交换链（传入已验证的 DIRECT 队列，本函数接管其引用并在失败时释放）
    // Bind a D3D12 swap chain (takes over the reference of the validated DIRECT queue and releases it on failure)
    bool BindD3D12(IDXGISwapChain* swapChain, ID3D12CommandQueue* directQueue,
                   DXGI_COLOR_SPACE_TYPE hintedColorSpace, bool colorSpaceHintValid,
                   ID3D12Resource* uiColor = nullptr, const DXGI_SWAP_CHAIN_DESC* display = nullptr);

    bool RenderAndSubmit(const PresentTarget& present,
                         HMODULE selfModule, const PresentRenderCallback& renderCb);


    // 游戏画面副本（供带模糊的层采样）。副本在菜单绘制之前从本帧后台缓冲整帧拷入宿主自有纹理，
    // 因此内容就是当前帧、没有延迟，也绝不回读 CPU；没有层声明需求时不拷贝，也不创建纹理。
    // The game-frame copy (sampled by blurred layers). Before the menu draws, the whole current back buffer is
    // copied into a host-owned texture, so the content is this frame with no latency and never comes back to the
    // CPU. Nothing is copied, and no texture is created, while no layer declares the demand.

    // 自动透明度额外声明的游戏帧需求（由 Overlay 根据菜单开关与配置设置），与图层需求取或。
    // Additional game-frame demand declared by auto-opacity (set by Overlay from menu state and config),
    // OR'd with the layer demand.
    void SetAutoOpacityGameFrameDemand(bool wanted) noexcept {
        m_autoOpacityDemand.store(wanted, std::memory_order_release);
    }
    // 宿主自有纹理句柄：只给宿主层解析器读取，绝不交给模组（模组只能通过解析后的层参数间接使用副本）。
    // The host-owned texture handle: readable only by the host's layer resolver and never handed to a mod, which
    // can only reach the copy indirectly through the resolved layer parameters.
    const GameFrameTexture& GameFrameSource() const noexcept { return m_gameFrameSource; }
    // 本后端此刻能否提供副本（已绑定且设备可用）；不具备时访问器保持空句柄。
    // Whether this backend can provide the copy right now (bound with a usable device); when it cannot, the
    // accessor keeps an empty handle.
    bool SupportsGameFrameCapture() const noexcept;

    // 游戏帧平均亮度（0.0-1.0，Rec.709 加权）。仅在菜单打开且声明了游戏帧需求时定期采样更新；
    // 无有效采样时返回 0.5（中性值）。渲染线程无锁读取。
    // Average game-frame brightness (0.0-1.0, Rec.709 weighted). Updated periodically only while the menu is open
    // and game-frame demand is declared; returns 0.5 (neutral) when no valid sample exists. Lock-free read.
    float GetGameFrameBrightness() const noexcept { return m_cachedBrightness.load(std::memory_order_acquire); }
    // 由渲染路径每帧调用；内部按帧数节流（约每 15 帧采样一次）。仅在游戏帧副本可用时执行 GPU 读回。
    // Called every frame from the render path; internally throttled (roughly every 15 frames). Only performs
    // a GPU readback when the game-frame copy is available.
    void PollGameFrameBrightness() noexcept;

    // 提交审计：逐帧记录提交是否真的画了内容。回归测试据此断言没有绘制内容的帧既不清屏也不空提交。
    // Submit audit: records per frame whether the submission really drew content. The regression test asserts from it
    // that a frame without drawn content neither clears the target nor submits empty.
    struct SubmitAudit {
        unsigned deferredQueueSwitches = 0;
        unsigned busySlots = 0;
        unsigned frames = 0;                   // 走到提交的帧数 / frames reaching submission
        unsigned drawnFrames = 0;              // 真正画上实例的帧数 / frames that drew instances
        unsigned emptyFrames = 0;              // 没有任何实例的帧数 / frames submitted without instances
        unsigned clearedWithoutInstances = 0;  // 清屏却没有实例的帧数 / frames cleared without instances
        unsigned uiQueueWaits = 0;
    };
    SubmitAudit AuditSnapshot() const noexcept { return m_audit; }
#ifdef CMM_UNIT_TESTS
    void ResetAudit() noexcept { m_audit = {}; }
    bool SubmitForTest(const PresentTarget& target, const rendering::GpuDrawBatch& batch) {
        return SubmitD3D12(target, batch);
    }
    void SimulateSubmitFailure() noexcept { m_gpuSubmitFailed.store(true, std::memory_order_release); }
#endif

    bool IsBound() const noexcept { return m_bound; }
    bool MatchesOutput(const PresentTarget& target, DXGI_FORMAT format) const noexcept;
    bool HasFreeUiSlot() noexcept;
    bool RefreshBoundColorSpace(std::uintptr_t chainIdentity, DXGI_COLOR_SPACE_TYPE color, bool supported);
    IDXGISwapChain* GetBoundSwapChain() const noexcept { return m_swapChain; }
    ID3D12CommandList* PendingUiList() const noexcept { return m_inlineList.load(std::memory_order_acquire); }
    bool PrepareUiQueue(ID3D12CommandQueue* queue) noexcept;
    bool FinishUiList(ID3D12CommandList* list, ID3D12CommandQueue* queue) noexcept;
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
    // 获取当前绑定的 DXGI 色彩空间（DXGI_COLOR_SPACE_TYPE）；未绑定返回 -1
    // Get the currently bound DXGI color space (DXGI_COLOR_SPACE_TYPE); -1 when unbound
    int GetBoundColorSpace() const noexcept { return m_boundColorSpace.load(std::memory_order_acquire); }

private:
    // 编译并缓存合成着色器字节码（不再需要 Direct2D/DirectWrite 工厂）
    // Compile and cache the composite shader blobs (no Direct2D/DirectWrite factories any more)
    bool EnsureCompositeShaderBlobs(ID3DBlob** outVs, ID3DBlob** outPs);
    // 编译并缓存游戏帧转换着色器字节码（HDR PQ 下把 PQ 场景转成 BGRA8 sRGB 底图）
    // Compile and cache the game-frame conversion shader blob (turns the PQ scene into a BGRA8 sRGB
    // backdrop under HDR PQ)
    bool EnsureGameFrameConvertPsBlob(ID3DBlob** outPs);
    // 首次录制叠加层时初始化渲染器门面与原生绘制对象；失败不锁定，下一帧重试
    // Initialize the renderer facade and the native draw objects on the first overlay record; a failure is not latched and is retried on the next frame
    bool EnsureOverlayPipeline(HMODULE selfModule);
    rendering::GpuDraw12* EnsureDraw12(bool hdrPq);
    // 按当前帧尺寸与记录器图层目标的格式口径创建宿主自有的游戏画面副本；首次需要时才创建，绝不回读 CPU。
    // HDR PQ 下图层目标是 BGRA8，副本也按 BGRA8 建，采集时用转换 pass 从场景纹理搬像素（后台缓冲若是
    // R10G10B10A2 就不能直接 CopyResource）；其余模式仍与后台缓冲同格式，整帧同格式拷贝。
    // Create the host-owned game-frame copy at the current frame size, following the recorder's layer-target
    // format rule; created lazily on first need and never read back to the CPU. Under HDR PQ the layer target
    // is BGRA8, so the copy is BGRA8 too and the capture fills it through a conversion pass from the scene
    // texture (a R10G10B10A2 back buffer cannot be CopyResource'd into it); other modes keep the back-buffer
    // format and do a plain same-format full-frame copy.
    bool EnsureGameFrameTexture();
    // 释放副本纹理、视图与句柄
    // Release the copy texture, its view and the handles
    void ReleaseGameFrameTexture();
    // 亮度采样的 D3D12 具体实现。
    // D3D12 specific implementation of brightness sampling.
    void PollBrightnessD3D12() noexcept;
    // 释放 GPU 资源（waitForGpu=true 仅用于卸载阶段等待 GPU 空闲）
    // Release GPU resources (waitForGpu=true only during unload, when waiting for the GPU to go idle)
    void ReleaseGpuResourcesInternal(bool waitForGpu);
    // 等待 D3D12 队列空闲
    // Wait for the D3D12 queue to go idle
    void WaitD3D12Idle();
    bool IsD3D12GpuIdle() noexcept;
    // 创建或重建尺寸相关的 D3D12 叠加层与场景纹理及其 RTV/SRV 描述符
    // Create or recreate size-dependent D3D12 overlay and scene textures along with their RTV/SRV descriptors
    bool CreateD3D12OverlayTargets();
    std::size_t AvailableSlot(bool queueChanged) noexcept;
    // 按格式与窗口配置交换链色彩空间（SDR sRGB / scRGB / HDR10 PQ）
    // Configure the swap-chain color space for the format and window (SDR sRGB / scRGB / HDR10 PQ)
    void ConfigureColorSpace(DXGI_FORMAT fmt, HWND wnd,
                             DXGI_COLOR_SPACE_TYPE hintedColorSpace, bool colorSpaceHintValid);
    // 通过 D3D12 命令队列提交当前帧
    // Submit the current frame through a D3D12 command queue
    bool SubmitD3D12(const PresentTarget& present,
                     const rendering::GpuDrawBatch& nativeBatch, bool clearTarget = false);
    // 交换链当前描述是否仍与绑定状态一致
    // Whether the swap chain's current desc still matches the bound state
    bool SwapChainMatchesBinding(IDXGISwapChain* swapChain) const;

    // 绑定状态
    // Bind state
    bool                  m_bound = false;
    std::uintptr_t m_boundChainIdentity = 0;
    std::atomic<int> m_boundColorSpace{-1};
    // 仅作身份比较，不持有引用：持有交换链引用会阻止游戏销毁并重建它（DLSS/显示模式切换）
    // Identity comparison only, no reference held: holding one would stop the game from destroying and recreating it (DLSS / display-mode switch)
    IDXGISwapChain*       m_swapChain = nullptr;
    HWND                  m_hwnd = nullptr;
    UINT                  m_width = 0;
    UINT                  m_height = 0;
    UINT                  m_bufferCount = 0;
    DXGI_FORMAT           m_format = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT           m_displayFormat = DXGI_FORMAT_UNKNOWN;
    // 色彩模式：0=SDR, 1=scRGB, 2=HDR10_PQ
    // Color mode: 0=SDR, 1=scRGB, 2=HDR10_PQ
    std::atomic<float>    m_colorMode{0.0f};
    std::atomic<float>    m_sdrWhiteNits{200.0f};
    float                 m_studioRange = 0.0f;
    // GPU 提交是否失败（失败后暂停读写，直到安全重绑）
    // Whether GPU submission failed (suspends reads and writes until a safe rebind)
    std::atomic<bool>     m_gpuSubmitFailed{false};

    // 共享着色器字节码
    // Shared shader blobs
    std::mutex            m_sharedInitMutex;
    ID3DBlob*             m_cachedVsBlob = nullptr;
    ID3DBlob*             m_cachedPsBlob = nullptr;
    ID3DBlob*             m_cachedGameFramePsBlob = nullptr;

    // 叠加层批次：菜单回调把界面记录成 GPU 实例，再由 D3D12/D3D11 原生绘制路径一次提交。
    // 与 m_nativeHudBatch 一致：批次与绘制目标按值持有，绘制对象与渲染器门面在首次录制时才创建。
    // The overlay batch: the menu callback records the UI into GPU instances and the native D3D12/D3D11 draw
    // path submits them in one call. Same policy as m_nativeHudBatch: the batch and the drawing target are held
    // by value, and the draw objects plus the renderer facade are created on the first record only.
    rendering::GpuDrawBatch m_overlayBatch;
    rendering::GpuDrawBatch m_excludedBatch;
    gfx::Surface m_excludedSurface;
    rendering::GpuDraw12 m_excludedDraw[2];
    gfx::Surface            m_overlaySurface;
    // 首次使用保护：置位后不再重复初始化渲染器门面与原生绘制对象（重绑时复位）
    // First-use guard: once set, the renderer facade and native draw objects are not initialized again (reset on rebind)
    bool                    m_overlayPipelineAttempted = false;

    // D3D12 资源
    // D3D12 resources
    rendering::GpuDraw12        m_nativeDraw12;
    rendering::GpuDraw12        m_hdrDraw12;
    rendering::GpuDrawBatch     m_nativeHudBatch;
    bool                        m_nativeHudAttempted = false;
    ID3D12Device*               m_d3d12Device = nullptr;
    ID3D12CommandQueue*         m_d3d12Queue = nullptr;
    ID3D12DescriptorHeap*       m_rtvHeap = nullptr;
    UINT                        m_rtvStride = 0;
    // 不跨帧持有 backbuffer：每帧 GetBuffer、重写 RTV、提交后立即释放，否则 ResizeBuffers/重建交换链会失败
    // No back buffer is held across frames: each frame GetBuffer, rewrite the RTV and release right after submission; otherwise ResizeBuffers / swap-chain recreation fails
    ID3D12RootSignature*        m_rootSig = nullptr;
    ID3D12PipelineState*        m_psoOverwrite = nullptr;
    // 游戏帧转换 PSO：HDR PQ 下副本是 BGRA8 而后台缓冲不是时，采集用全屏三角形把 PQ 场景转成 sRGB 底图。
    // 后台缓冲本身就是 BGRA8 时永远用不到，绑定时按需创建；创建失败不阻断绑定，底图按既有口径降级。
    // Game-frame conversion PSO: under HDR PQ the copy is BGRA8, so when the back buffer is not, the capture
    // uses a fullscreen triangle to turn the PQ scene into an sRGB backdrop. Never needed when the back buffer
    // is already BGRA8; created on demand at bind time, and a failure does not block the bind — the backdrop
    // takes the existing degrade path.
    ID3D12PipelineState*        m_psoGameFrameConvert = nullptr;
    ID3D12DescriptorHeap*       m_srvHeap = nullptr;
    UINT                        m_srvStride = 0;
    ID3D12Resource*             m_overlayTex = nullptr;
    ID3D12Resource*             m_sceneTex = nullptr;
    // 每帧槽的命令分配器/命令列表（环形复用，避免每帧分配）
    // Per-frame-slot command allocators/lists (ring-reused to avoid per-frame allocation)
    std::array<ID3D12CommandAllocator*, kFrameSlots>    m_allocators{};
    std::array<ID3D12GraphicsCommandList*, kFrameSlots> m_cmdLists{};
    std::array<UINT64, kFrameSlots>                     m_slotFenceValues{};
    std::array<std::shared_ptr<struct StreamPreview>, kFrameSlots> m_previews{};
    ID3D12Fence*                m_fence = nullptr;
    HANDLE                      m_fenceEvent = nullptr;
    ID3D12CommandQueue*         m_lastSubmitQueue = nullptr;
    bool                        m_completionSignalPending = false;
    UINT64                      m_nextFenceValue = 0;
    std::size_t                 m_nextSlot = 0;
    // 游戏拥有列表并决定提交时机。提交或取消之前，保持所有 GPU 资源有效。
    // The game owns and schedules the list. Keep all GPU resources alive until submission or cancellation.
    std::atomic<ID3D12CommandList*> m_inlineList{};
    std::size_t m_inlineSlot = 0;
    bool m_inlineDrawn = false;

    // 游戏画面副本：宿主自有纹理 + 上一帧的需求缓存 + 本帧的拷贝决定。
    // 需求缓存让拷贝决策不扫描层表；纹理与格式随绑定重建，没有需求时不创建也不拷贝。
    // The game-frame copy: the host-owned texture, the previous frame's cached demand and this frame's copy
    // decision. The cache keeps the decision from walking the layer table, the texture and format follow the
    // binding, and nothing is created or copied while nothing asks for it.
    GameFrameTexture          m_gameFrameSource;
    bool                      m_copyGameFrame = false;
    inline static std::atomic<bool> m_autoOpacityDemand{false};
    // 亮度采样：缓存值 + 节流计数器 + D3D12 读回缓冲。
    // Brightness sampling: cached value + throttle counter + D3D12 readback buffer.
    inline static std::atomic<float> m_cachedBrightness{0.5f};
    std::uint32_t             m_brightnessPollCounter = 0;
    ID3D12Resource*           m_brightnessReadback12 = nullptr;
    // 亮度复制独立的命令分配器/命令列表/围栏：不占用帧槽、不推进 m_nextSlot，重置前由独立围栏证明上一次复制已完成。
    // Dedicated command allocator/list/fence for brightness copies: they never occupy a frame slot or advance m_nextSlot, and
    // the dedicated fence proves the previous copy completed before any reset.
    ID3D12CommandAllocator*   m_brightnessAllocator12 = nullptr;
    ID3D12GraphicsCommandList* m_brightnessCmdList12 = nullptr;
    ID3D12Fence*              m_brightnessFence12 = nullptr;
    ID3D12CommandQueue*       m_brightnessSignalQueue12 = nullptr;
    void RetryBrightnessSignal() noexcept;
    bool                      m_brightnessCopyPending12 = false;
    std::uint64_t             m_brightnessFenceValue12 = 0;
    // 上次读回布局：GetCopyableFootprints 得到的对齐行距、总字节数与格式，CPU 据此按格式解析。
    // Last readback layout: aligned row pitch, total bytes and format from GetCopyableFootprints, used by the CPU parser.
    UINT                      m_brightnessRowPitch12 = 0;
    std::uint64_t             m_brightnessReadbackBytes12 = 0;
    DXGI_FORMAT               m_brightnessFormat12 = DXGI_FORMAT_UNKNOWN;
    // 提交审计（回归测试读取）；与仅测试使用的录制失败注入。
    // The submit audit (read by the regression test) and the test-only record-failure injection.
    bool m_discardedRecording = false;
    unsigned m_loggedTargets = 0;
    SubmitAudit               m_audit;
    // 绘制对象初始化失败后只记一次日志，成功时复位。
    // A failed draw-object initialization logs once per failure streak and resets on success.
    bool                      m_overlayPipelineWarned = false;
};

} // namespace cmm::hook
