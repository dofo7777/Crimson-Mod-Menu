#include "mod_discovery/cmm_registry.h"
#include "../cmm_frame_work.h"
#include "../cmm_font_stack.h"
#include "../ui/cmm_ui_hud.h"
#include "api/cmm_draw_scope.h"
// Crimson Mod Menu - Present 合成后端实现：D3D12/D3D11 交换链钩子的 overlay GPU 合成路径
// Crimson Mod Menu - present compositing backend implementation: the overlay GPU path for the D3D12/D3D11 swap-chain hook
#include "cmm_present_backend.h"
#include "../cmm_overlay_renderer.h"
#include "../../bridge/cmm_i18n.h"
#include "../../core/cmm_diagnostics.h"
#include "../../core/cmm_log.h"
#include "../../core/cmm_com_release.h"

#include <d3dcompiler.h>
#include <dxgi1_2.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace cmm::hook {
namespace {

// 全屏合成着色器源码（运行时用 D3DCompile 编译；支持 SDR sRGB / scRGB / HDR10 PQ Full & Studio）
// Fullscreen composite shader source (compiled at runtime via D3DCompile; supports SDR sRGB / scRGB / HDR10 PQ Full & Studio)
// 字符串内部为 HLSL 代码，不在此处加行注释，避免改动着色器字面量
// The string body is HLSL source; no line comments are added inside it to keep the shader literal untouched
constexpr char kCompositeShaderSource[] =
    "cbuffer C:register(b0){float mode;float white;float studio;float pad;}"
    "Texture2D<float4> overlayTex:register(t0);"
    "Texture2D<float4> sceneTex:register(t1);"
    "SamplerState samp:register(s0);"
    "struct O{float4 p:SV_POSITION;float2 uv:TEXCOORD0;};"
    "O VS(uint id:SV_VertexID){"
    "  O o;"
    "  if(id==0){o.p=float4(-1.0,-1.0,0.0,1.0);o.uv=float2(0.0,1.0);}"
    "  else if(id==1){o.p=float4(-1.0,3.0,0.0,1.0);o.uv=float2(0.0,-1.0);}"
    "  else{o.p=float4(3.0,-1.0,0.0,1.0);o.uv=float2(2.0,1.0);}"
    "  return o;"
    "}"
    "float3 SrgbToLinear(float3 c){"
    "  float3 s=max(c,0.0);"
    "  return lerp(pow((s+0.055)/1.055,2.4),s/12.92,step(s,float3(0.04045,0.04045,0.04045)));"
    "}"
    "float3 Rec709To2020(float3 c){"
    "  return float3(dot(c,float3(0.627404,0.329282,0.043314)),"
    "                dot(c,float3(0.069097,0.919540,0.011361)),"
    "                dot(c,float3(0.016392,0.088013,0.895595)));"
    "}"
    "float3 EncodePq(float3 nits){"
    "  float3 n=saturate(nits/10000.0);"
    "  float3 p=pow(n,0.1593017578);"
    "  return pow((0.8359375+18.8515625*p)/(1.0+18.6875*p),78.84375);"
    "}"
    "float3 DecodePq(float3 e){"
    "  float3 p=pow(saturate(e),1.0/78.84375);"
    "  float3 n=max(p-0.8359375,0.0)/(18.8515625-18.6875*p);"
    "  return pow(max(n,0.0),1.0/0.1593017578)*10000.0;"
    "}"
    "float4 PS(O i):SV_Target{"
    "  float4 s=overlayTex.Load(int3(int2(i.p.xy),0));"
    "  float a=saturate(s.a);"
    "  if(mode>1.5){"
    "    float4 d=sceneTex.Load(int3(int2(i.p.xy),0));"
    "    if(a<=0.0001)return d;"
    "    float3 enc=d.rgb;"
    "    if(studio>0.5)enc=saturate((enc-(64.0/1023.0))/(876.0/1023.0));"
    "    float3 dstNits=DecodePq(enc);"
    "    float3 srcLin=SrgbToLinear(s.rgb/a);"
    "    float3 srcNits=Rec709To2020(srcLin)*white;"
    "    float3 pq=EncodePq(dstNits*(1.0-a)+srcNits*a);"
    "    if(studio>0.5)pq=pq*(876.0/1023.0)+(64.0/1023.0);"
    "    return float4(pq,d.a);"
    "  }"
    "  if(a<=0.0001)return float4(0,0,0,0);"
    "  if(mode>0.5){"
    "    float3 srcLin=SrgbToLinear(s.rgb/a)*(white/80.0);"
    "    return float4(srcLin*a,a);"
    "  }"
    "  return s;"
    "}";

// 游戏帧转换着色器源码（运行时用 D3DCompile 编译；仅 HDR PQ 采集使用）
// Game-frame conversion shader source (compiled at runtime via D3DCompile; only used by the HDR PQ capture)
// HDR PQ 下图层目标是 BGRA8 而后台缓冲是 R10G10B10A2，CopyResource 要求格式一致，采集改用全屏三角形：
// 采样同格式场景纹理，PQ 解码成 Rec2020 亮度（nits），转回 Rec709 后除以 SDR 白亮度、夹取并做 sRGB 编码，
// 写进 BGRA8 副本。合成着色器把叠加层内容按 SrgbToLinear×white 还原成 nits 再做 PQ 编码，因此这里除以
// white 正好是它的逆运算——底图亮度与周围游戏画面一致。alpha 固定 1：R10G10B10A2 的 2bit alpha 不承载
// 底图覆盖语义，不透明底图与 SDR 下常见的不透明后台缓冲副本同一口径。
// Under HDR PQ the layer target is BGRA8 while the back buffer is R10G10B10A2, and CopyResource demands
// identical formats, so the capture uses a fullscreen triangle instead: it samples the same-format scene
// texture, PQ-decodes to Rec2020 luminance (nits), converts back to Rec709, divides by the SDR white level,
// clamps and sRGB-encodes into the BGRA8 copy. The composite shader turns overlay content back into nits via
// SrgbToLinear×white before PQ-encoding, so dividing by white here is exactly its inverse — the backdrop
// brightness matches the surrounding game image. Alpha is forced to 1: the 2-bit alpha of R10G10B10A2 carries
// no backdrop coverage semantics, and an opaque backdrop matches the usual opaque back-buffer copy under SDR.
// 输入结构与合成着色器的 VS 输出一致（复用其全屏三角形 VS 字节码）；场景纹理声明在 t1，与合成根签名的
// 第二个描述符表（槽 1 = 场景纹理 SRV）对应；D3D11 侧把场景 SRV 绑到槽 1 即可。
// The input struct matches the composite shader's VS output (its fullscreen-triangle VS bytecode is reused);
// the scene texture is declared at t1, matching the composite root signature's second descriptor table
// (slot 1 = scene texture SRV); on D3D11 the scene SRV is simply bound to slot 1.
constexpr char kGameFrameConvertShaderSource[] =
    "cbuffer C:register(b0){float mode;float white;float studio;float pad;}"
    "Texture2D<float4> sceneTex:register(t1);"
    "struct O{float4 p:SV_POSITION;float2 uv:TEXCOORD0;};"
    "float3 DecodePq(float3 e){"
    "  float3 p=pow(saturate(e),1.0/78.84375);"
    "  float3 n=max(p-0.8359375,0.0)/(18.8515625-18.6875*p);"
    "  return pow(max(n,0.0),1.0/0.1593017578)*10000.0;"
    "}"
    "float3 Rec2020To709(float3 c){"
    "  return float3(dot(c,float3(1.660491,-0.587641,-0.072850)),"
    "                dot(c,float3(-0.124550,1.132900,-0.008349)),"
    "                dot(c,float3(-0.018151,-0.100579,1.118730)));"
    "}"
    "float3 LinearToSrgb(float3 c){"
    "  float3 s=max(c,0.0);"
    "  return lerp(1.055*pow(s,1.0/2.4)-0.055,s*12.92,step(s,float3(0.0031308,0.0031308,0.0031308)));"
    "}"
    "float4 PS(O i):SV_Target{"
    "  float4 d=sceneTex.Load(int3(int2(i.p.xy),0));"
    "  float3 enc=d.rgb;"
    "  if(studio>0.5)enc=saturate((enc-(64.0/1023.0))/(876.0/1023.0));"
    "  float3 nits=Rec2020To709(DecodePq(enc));"
    "  float3 sdr=saturate(nits/max(white,1.0));"
    "  return float4(LinearToSrgb(sdr),1.0);"
    "}";

// 匿名命名空间结束
// End of anonymous namespace
}

// 判断颜色空间是否受合成路径支持（SDR sRGB / scRGB / HDR10 PQ Full / Studio）
// Check whether a color space is supported by the compositing path (SDR sRGB / scRGB / HDR10 PQ Full / Studio)
bool IsSupportedPresentColorSpace(DXGI_COLOR_SPACE_TYPE colorSpace) noexcept {
    return colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 ||
           colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 ||
           colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ||
           colorSpace == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020;
}

// 游戏画面副本能力：只有被钩住的呈现路径握着游戏交换链，也才谈得上在绘制前拷一帧下来。
// 独立合成用自己的窗口呈现，隔离态更是完全脱离游戏交换链，两种情形都没有可读副本。
// Game-frame copy capability: only the hooked present path owns the game swap chain, and only there can a frame
// be copied before drawing. Independent composition presents through its own window, and the isolated mode is
// detached from the game swap chain entirely, so neither has a readable copy.
bool SupportsGameFrameCapture(CrimsonOverlayBackend backend) noexcept {
    return backend == CRIMSON_OVERLAY_BACKEND_PRESENT;
}

// 本后端此刻能否提供游戏画面副本：已绑定，且对应设备仍在手上。
// Whether this backend can provide the game-frame copy right now: bound, with its device still in hand.
bool PresentBackend::SupportsGameFrameCapture() const noexcept {
    if (!m_bound || m_width == 0 || m_height == 0) return false;
    return m_isD3D12 ? m_d3d12Device != nullptr : m_d3d11Device != nullptr;
}

// 查询窗口所在显示器的 Windows SDR 白参考亮度（单位 nits），失败返回 false
// Query the Windows SDR white reference level (in nits) of the monitor hosting the window; returns false on failure
bool QueryMonitorSdrWhiteNits(HWND hwnd, float* outNits) {
    if (!hwnd || !outNits) return false;
    const HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (!mon) return false;
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return false;

    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS || pathCount == 0)
        return false;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) != ERROR_SUCCESS)
        return false;

    // 遍历活动显示路径，找到与窗口所在监视器设备名匹配的源设备
    // Walk active display paths to find the source device matching the monitor's device name
    for (const auto& path : paths) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME src{};
        src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        src.header.size = sizeof(src);
        src.header.adapterId = path.sourceInfo.adapterId;
        src.header.id = path.sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS ||
            _wcsicmp(src.viewGdiDeviceName, mi.szDevice) != 0)
            continue;
        DISPLAYCONFIG_SDR_WHITE_LEVEL lvl{};
        lvl.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
        lvl.header.size = sizeof(lvl);
        lvl.header.adapterId = path.targetInfo.adapterId;
        lvl.header.id = path.targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&lvl.header) == ERROR_SUCCESS && lvl.SDRWhiteLevel > 0) {
            // SDRWhiteLevel 以 1000 == 80 nits 的比例上报，换算为实际 nits
            // SDRWhiteLevel is reported on a scale where 1000 == 80 nits; convert to real nits
            const float nits = static_cast<float>(lvl.SDRWhiteLevel) * 80.0f / 1000.0f;
            // 合法性过滤：有限值且落在 20~1000 nits 的合理区间内才采信
            // Sanity check: only trust finite values within the plausible 20-1000 nits range
            if (std::isfinite(nits) && nits >= 20.0f && nits <= 1000.0f) {
                *outNits = nits;
                return true;
            }
        }
    }
    return false;
}

// 从交换链读取其绑定的窗口句柄（优先 IDXGISwapChain1::GetHwnd，回退到交换链描述）
// Read the window handle bound to a swap chain (prefer IDXGISwapChain1::GetHwnd, fall back to the swap-chain desc)
HWND GetSwapChainWindow(IDXGISwapChain* swapChain) {
    if (!swapChain) return nullptr;
    HWND hwnd = nullptr;
    IDXGISwapChain1* sc1 = nullptr;
    if (SUCCEEDED(swapChain->QueryInterface(__uuidof(IDXGISwapChain1), reinterpret_cast<void**>(&sc1))) && sc1) {
        if (FAILED(sc1->GetHwnd(&hwnd))) hwnd = nullptr;
        sc1->Release();
    }
    if (!hwnd) {
        DXGI_SWAP_CHAIN_DESC desc{};
        if (SUCCEEDED(swapChain->GetDesc(&desc))) hwnd = desc.OutputWindow;
    }
    return hwnd;
}

// 取得 COM 对象的规范身份标识：按 COM 规范对 IID_IUnknown 做 QI 返回的指针即对象身份
// Obtain an object's canonical COM identity: QI for IID_IUnknown returns the identity pointer per the COM spec
std::uintptr_t CanonicalComIdentityToken(IUnknown* obj) {
    if (!obj) return 0;
    IUnknown* id = nullptr;
    if (FAILED(obj->QueryInterface(IID_IUnknown, reinterpret_cast<void**>(&id))) || !id) return 0;
    const auto token = reinterpret_cast<std::uintptr_t>(id);
    id->Release();
    return token;
}

// 比较两个 COM 接口是否指向同一底层对象（用于校验命令队列与交换链属于同一设备）
// Compare whether two COM interfaces point to the same underlying object (used to verify the queue and swap chain share one device)
bool SameCanonicalComIdentity(IUnknown* left, IUnknown* right) {
    if (!left || !right) return false;
    const auto l = CanonicalComIdentityToken(left);
    const auto r = CanonicalComIdentityToken(right);
    return l != 0 && l == r;
}

// 校验 D3D12 命令队列与交换链是否创建自同一个 ID3D12Device（防止跨设备合成）
// Verify that a D3D12 command queue and a swap chain were created from the same ID3D12Device (prevents cross-device compositing)
bool QueueMatchesSwapChainDevice(IDXGISwapChain* swapChain, ID3D12CommandQueue* queue) {
    if (!swapChain || !queue) return false;
    ID3D12Device* scDev = nullptr;
    ID3D12Device* qDev = nullptr;
    const HRESULT hr1 = swapChain->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(&scDev));
    const HRESULT hr2 = queue->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(&qDev));
    const bool same = SUCCEEDED(hr1) && SUCCEEDED(hr2) && scDev && qDev && SameCanonicalComIdentity(scDev, qDev);
    SafeRelease(&qDev);
    SafeRelease(&scDev);
    return same;
}

// 查询 D3D12 GPU 是否已执行完所有已提交工作（用于无等待释放判定）
// Check whether the D3D12 GPU has completed all submitted work (used for wait-free release decisions)
bool PresentBackend::IsD3D12GpuIdle() noexcept {
    if (!m_isD3D12) return true;
    // 亮度复制使用独立围栏：它未完成时同样不能释放资源
    // Brightness copies use a dedicated fence: resources cannot be released while it is incomplete
    if (m_brightnessCopyPending12 && m_brightnessFence12 &&
        m_brightnessFence12->GetCompletedValue() < m_brightnessFenceValue12) return false;
    if (!m_fence || m_nextFenceValue == 0) return true;
    const UINT64 completed = m_fence->GetCompletedValue();
    // 设备被移除时 GetCompletedValue 返回 UINT64_MAX，视为可立即释放
    // When the device is removed, GetCompletedValue returns UINT64_MAX, which is treated as immediately idle
    if (completed >= m_nextFenceValue) return true;
    // 仅由执行最后一批命令的队列重试完成标记；其他队列无法证明这批命令已完成。
    // Only the queue that executed the last batch may retry its completion signal.
    if (m_completionSignalPending && SUCCEEDED(m_lastSubmitQueue->Signal(m_fence, m_nextFenceValue)))
        m_completionSignalPending = false;
    return false;
}

// 阻塞等待 D3D12 GPU 追平最新 fence 值（最长 500ms，避免游戏线程长时间卡死）
// Block until the D3D12 GPU catches up to the latest fence value (capped at 500 ms so the game thread never stalls long)
void PresentBackend::WaitD3D12Idle() {
    // 同时等待亮度复制的独立围栏（与帧槽共用同一个等待事件）
    // Also wait on the dedicated brightness-copy fence (shares the same wait event as the frame slots)
    if (m_brightnessCopyPending12 && m_brightnessFence12 && m_fenceEvent &&
        m_brightnessFence12->GetCompletedValue() < m_brightnessFenceValue12) {
        if (SUCCEEDED(m_brightnessFence12->SetEventOnCompletion(m_brightnessFenceValue12, m_fenceEvent))) {
            WaitForSingleObject(m_fenceEvent, 500);
        }
    }
    if (!m_fence || !m_fenceEvent || m_nextFenceValue == 0) return;
    if (m_fence->GetCompletedValue() < m_nextFenceValue) {
        if (SUCCEEDED(m_fence->SetEventOnCompletion(m_nextFenceValue, m_fenceEvent))) {
            // 超时 500ms 视为放弃等待，由调用方决定是否继续
            // A 500 ms timeout gives up waiting; the caller decides how to proceed
            WaitForSingleObject(m_fenceEvent, 500);
        }
    }
}

// 尝试在不阻塞的情况下释放 GPU 资源（用于 ResizeBuffers 回调内，绝不等待 GPU）
// Try to release GPU resources without blocking (used inside the ResizeBuffers callback; never waits on the GPU)
bool PresentBackend::TryReleaseGpuResourcesWithoutWait() {
    if (!m_bound) return true;
    if (m_isD3D12 && !IsD3D12GpuIdle()) return false;
    if ((m_role == Role::Primary || m_preFgPresentUsed) && m_swapChain && ModRegistry::Instance().HasPresentLayers()) {
        Microsoft::WRL::ComPtr<IDXGISwapChain> live;
        if (m_isD3D12) live = HoldCapturedChain(m_swapChain);
        if (!m_isD3D12 || live)
            ModRegistry::Instance().RenderPresentLayers({sizeof(CrimsonPresentFrame), 1, m_swapChain, nullptr});
    }
    ReleaseGpuResourcesInternal(false);
    return true;
}

// 释放全部 GPU 资源；waitForGpu=true 时先等待 D3D12 GPU 空闲（仅卸载阶段使用）
// Release all GPU resources; when waitForGpu is true, wait for the D3D12 GPU to go idle first (unload phase only)
void PresentBackend::ReleaseGpuResources(bool waitForGpu) {
    ReleaseGpuResourcesInternal(waitForGpu);
}

void PresentBackend::ReleaseGpuResourcesInternal(bool waitForGpu) {
    if (waitForGpu && !IsD3D12GpuIdle()) {
        WaitD3D12Idle();
        if (!IsD3D12GpuIdle()) return;
    }
    m_loggedTargets = 0;
    m_discardedRecording = false;
    m_nativeDraw12 = {};
    m_hdrDraw12 = {};
    m_nativeDraw11 = {};
    m_nativeHudAttempted = false;
    m_boundChainIdentity = 0;
    m_boundColorSpace.store(-1, std::memory_order_release);
    // 叠加层批次随绘制对象一起作废：旧实例不得在重绑后再次提交，渲染器门面在下次录制时重新初始化。
    // The overlay batch retires together with the draw objects: stale instances must never be submitted after a
    // rebind, and the renderer facade is initialized again by the next record.
    m_overlaySurface.Detach();
    m_preFgPresentUsed = false;
    m_overlayBatchPending = false;
    m_overlayPipelineAttempted = false;
    // 副本纹理随绑定重建：尺寸或格式变了就不再有效。
    // The copy texture follows the binding: a size or format change makes it invalid.
    ReleaseGameFrameTexture();
    m_gameFrameDemand = false;

    for (std::size_t i = 0; i < kFrameSlots; ++i) {
        SafeRelease(&m_cmdLists[i]);
        SafeRelease(&m_allocators[i]);
        m_slotFenceValues[i] = 0;
    }
    SafeRelease(&m_sceneTex);
    // 叠加层纹理不再由共享链提供，每次绑定都按当前尺寸重建
    // The overlay texture no longer comes from a shared chain, so it is rebuilt at the current size on every bind
    SafeRelease(&m_overlayTex);
    SafeRelease(&m_srvHeap);
    SafeRelease(&m_psoOverwrite);
    SafeRelease(&m_psoGameFrameConvert);
    SafeRelease(&m_rootSig);
    SafeRelease(&m_rtvHeap);
    SafeRelease(&m_fence);
    if (m_fenceEvent) { CloseHandle(m_fenceEvent); m_fenceEvent = nullptr; }
    SafeRelease(&m_lastSubmitQueue);
    m_completionSignalPending = false;
    SafeRelease(&m_d3d12Queue);
    SafeRelease(&m_d3d12Device);

    SafeRelease(&m_d3d11SceneSrv);
    SafeRelease(&m_d3d11SceneTex);
    SafeRelease(&m_d3d11OverlaySrv);
    SafeRelease(&m_d3d11OverlayRtv);
    SafeRelease(&m_d3d11OverlayTex);
    SafeRelease(&m_d3d11Sampler);
    SafeRelease(&m_d3d11Raster);
    SafeRelease(&m_d3d11Overwrite);
    SafeRelease(&m_d3d11Cb);
    SafeRelease(&m_d3d11Ps);
    SafeRelease(&m_d3d11Vs);
    SafeRelease(&m_d3d11PrivateState);
    SafeRelease(&m_d3d11StateCtx);
    SafeRelease(&m_d3d11DrawCtx);
    SafeRelease(&m_d3d11GameFramePs);
    SafeRelease(&m_d3d11Ctx);
    SafeRelease(&m_d3d11Device);

    m_swapChain = nullptr;
    m_hwnd = nullptr;
    m_bound = false;
    m_isD3D12 = false;
    m_width = 0;
    m_height = 0;
    m_bufferCount = 0;
    m_nextFenceValue = 0;
    m_nextSlot = 0;
    m_gpuSubmitFailed.store(false, std::memory_order_release);
}

// 彻底释放全部资源（GPU 资源 + 缓存的合成着色器字节码），供析构函数调用
// Release everything (GPU resources and the cached composite shader blobs); called from the destructor
void PresentBackend::ReleaseAll() {
    ReleaseGpuResources(true);
    if (m_bound) return;
    std::lock_guard<std::mutex> lock(m_sharedInitMutex);
    SafeRelease(&m_cachedVsBlob);
    SafeRelease(&m_cachedPsBlob);
    SafeRelease(&m_cachedGameFramePsBlob);
}

// 编译并缓存 D3D12 全屏合成着色器字节码，避免每次绑定都在 Present 线程重复编译 HLSL
// Compile and cache D3D12 fullscreen composite shader blobs so HLSL is never recompiled on the Present thread across rebinds
bool PresentBackend::EnsureCompositeShaderBlobs(ID3DBlob** outVs, ID3DBlob** outPs) {
    if (!outVs || !outPs) return false;
    *outVs = nullptr;
    *outPs = nullptr;
    std::lock_guard<std::mutex> lock(m_sharedInitMutex);
    if (!m_cachedVsBlob) {
        ID3DBlob* errBlob = nullptr;
        const HRESULT hr = D3DCompile(kCompositeShaderSource, sizeof(kCompositeShaderSource), "CMMPresent", nullptr, nullptr,
                                      "VS", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &m_cachedVsBlob, &errBlob);
        SafeRelease(&errBlob);
        if (FAILED(hr) || !m_cachedVsBlob) {
            SafeRelease(&m_cachedVsBlob);
            return false;
        }
    }
    if (!m_cachedPsBlob) {
        ID3DBlob* errBlob = nullptr;
        const HRESULT hr = D3DCompile(kCompositeShaderSource, sizeof(kCompositeShaderSource), "CMMPresent", nullptr, nullptr,
                                      "PS", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &m_cachedPsBlob, &errBlob);
        SafeRelease(&errBlob);
        if (FAILED(hr) || !m_cachedPsBlob) {
            SafeRelease(&m_cachedPsBlob);
            return false;
        }
    }
    m_cachedVsBlob->AddRef();
    m_cachedPsBlob->AddRef();
    *outVs = m_cachedVsBlob;
    *outPs = m_cachedPsBlob;
    return true;
}

// 编译并缓存游戏帧转换着色器字节码，与合成着色器一样跨绑定复用，避免在 Present 线程重复编译 HLSL
// Compile and cache the game-frame conversion shader blob, reused across binds like the composite shader so
// HLSL is never recompiled on the Present thread
bool PresentBackend::EnsureGameFrameConvertPsBlob(ID3DBlob** outPs) {
    if (!outPs) return false;
    *outPs = nullptr;
    std::lock_guard<std::mutex> lock(m_sharedInitMutex);
    if (!m_cachedGameFramePsBlob) {
        ID3DBlob* errBlob = nullptr;
        const HRESULT hr = D3DCompile(kGameFrameConvertShaderSource, sizeof(kGameFrameConvertShaderSource),
                                      "CMMGameFrameConvert", nullptr, nullptr,
                                      "PS", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                                      &m_cachedGameFramePsBlob, &errBlob);
        if (FAILED(hr) && errBlob) {
            LogError("Game frame conversion shader failed to compile: %s",
                     static_cast<const char*>(errBlob->GetBufferPointer()));
        }
        SafeRelease(&errBlob);
        if (FAILED(hr) || !m_cachedGameFramePsBlob) {
            SafeRelease(&m_cachedGameFramePsBlob);
            return false;
        }
    }
    m_cachedGameFramePsBlob->AddRef();
    *outPs = m_cachedGameFramePsBlob;
    return true;
}

// 预热合成着色器字节码（Direct2D/DirectWrite 工厂已随叠加层链移除）
// Prewarm the composite shader blobs (the Direct2D/DirectWrite factories went away with the overlay chain)
void PresentBackend::PrewarmSharedResources() {
    ID3DBlob* vs = nullptr;
    ID3DBlob* ps = nullptr;
    (void)EnsureCompositeShaderBlobs(&vs, &ps);
    SafeRelease(&vs);
    SafeRelease(&ps);
    ID3DBlob* convertPs = nullptr;
    (void)EnsureGameFrameConvertPsBlob(&convertPs);
    SafeRelease(&convertPs);
}

static DXGI_COLOR_SPACE_TYPE EffectiveColorSpace(DXGI_FORMAT fmt, DXGI_COLOR_SPACE_TYPE hintedColorSpace,
                                                 bool colorSpaceHintValid) {
    // 默认 SDR sRGB；优先采用钩子探测到的受支持颜色空间，其次按缓冲格式推断
    // Default to SDR sRGB; prefer the hook-detected supported color space, otherwise infer from the buffer format
    DXGI_COLOR_SPACE_TYPE cs = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    if (colorSpaceHintValid && IsSupportedPresentColorSpace(hintedColorSpace)) {
        cs = hintedColorSpace;
    } else if (fmt == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        // FP16 缓冲固定走 scRGB 线性 HDR
        // FP16 buffers always take the scRGB linear HDR path
        cs = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
    } else if (fmt == DXGI_FORMAT_R10G10B10A2_UNORM) {
        // 10bit UNORM 缓冲固定走 HDR10 PQ Full
        // 10-bit UNORM buffers always take the HDR10 PQ Full path
        cs = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    }

    return cs;
}

bool PresentBackend::RefreshBoundColorSpace(std::uintptr_t chainIdentity, DXGI_COLOR_SPACE_TYPE color, bool supported) {
    if (!m_bound || !chainIdentity || chainIdentity != m_boundChainIdentity ||
        static_cast<int>(EffectiveColorSpace(m_format, color, supported)) == m_boundColorSpace.load())
        return false;
    ConfigureColorSpace(m_format, m_hwnd, color, supported);
    return true;
}

// 根据缓冲格式与钩子传入的颜色空间提示，确定合成模式（0=SDR, 1=scRGB, 2=HDR10 PQ）
// Decide the compositing mode (0=SDR, 1=scRGB, 2=HDR10 PQ) from the buffer format and the hook's color-space hint
void PresentBackend::ConfigureColorSpace(DXGI_FORMAT fmt, HWND wnd,
                                         DXGI_COLOR_SPACE_TYPE hintedColorSpace, bool colorSpaceHintValid) {
    m_format = fmt;
    float colorMode = 0.0f;
    m_studioRange = 0.0f;
    float whiteNits = 200.0f;

    const auto cs = EffectiveColorSpace(fmt, hintedColorSpace, colorSpaceHintValid);
    m_boundColorSpace.store(static_cast<int>(cs), std::memory_order_release);
    if (cs == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709) {
        colorMode = 1.0f;
        QueryMonitorSdrWhiteNits(wnd, &whiteNits);
    } else if (cs == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ||
               cs == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020) {
        colorMode = 2.0f;
        // Studio 变体使用 limited range（64/1023~940/1023），Full 为 0~1
        // The Studio variant uses limited range (64/1023-940/1023); Full spans 0-1
        m_studioRange = (cs == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020) ? 1.0f : 0.0f;
        QueryMonitorSdrWhiteNits(wnd, &whiteNits);
    }
    m_colorMode.store(colorMode);
    m_sdrWhiteNits.store(whiteNits);
}

// 绑定 D3D12 交换链：接管已验证的 DIRECT 队列引用，创建 RTV/SRV 堆、PSO、逐帧命令资源与 fence
// Bind a D3D12 swap chain: take over the verified DIRECT queue reference and create the RTV/SRV heaps, PSOs, per-frame command resources and fence
bool PresentBackend::BindD3D12(IDXGISwapChain* swapChain, ID3D12CommandQueue* directQueue,
                               DXGI_COLOR_SPACE_TYPE hintedColorSpace, bool colorSpaceHintValid) {
    if (!swapChain || !directQueue) {
        // 调用方传入的队列引用在本函数失败时负责释放，避免泄漏
        // On failure this function releases the caller-provided queue reference to avoid a leak
        SafeRelease(&directQueue);
        return false;
    }
    ID3D12Device* dev = nullptr;
    if (FAILED(directQueue->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(&dev))) || !dev) {
        directQueue->Release();
        return false;
    }
    // 绑定耗时落日志：重绑曾因为重建整条叠加层链把 Present 线程拖到数秒，保留这条追踪以便复核
    // Log the bind cost: rebinds used to stall the Present thread for seconds while rebuilding the whole overlay chain, so the trace is kept
    const ULONGLONG bindStartTick = GetTickCount64();
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(swapChain->GetDesc(&desc)) || desc.BufferDesc.Width == 0 || desc.BufferDesc.Height == 0 ||
        desc.BufferCount == 0 || desc.BufferCount > kMaxBackBuffers) {
        dev->Release();
        directQueue->Release();
        return false;
    }

    if (!TryReleaseGpuResourcesWithoutWait()) {
        dev->Release();
        directQueue->Release();
        return false;
    }
    // 接管设备/队列/交换链引用（引用计数由本对象持有，释放时统一 SafeRelease）
    // Take over the device/queue/swap-chain references (refcounts held by this object, released via SafeRelease)
    m_d3d12Device = dev;
    m_d3d12Queue = directQueue;
    m_swapChain = swapChain;
    // 只校验 IDXGISwapChain3 可用（每帧取当前 backbuffer 索引需要它），不保留引用
    // Only verify IDXGISwapChain3 is available (needed for the per-frame back-buffer index); no reference is kept
    IDXGISwapChain3* swapChain3 = nullptr;
    if (FAILED(swapChain->QueryInterface(__uuidof(IDXGISwapChain3), reinterpret_cast<void**>(&swapChain3))) || !swapChain3) {
        ReleaseGpuResources(false);
        return false;
    }
    swapChain3->Release();
    m_hwnd = GetSwapChainWindow(swapChain);
    m_width = desc.BufferDesc.Width;
    m_height = desc.BufferDesc.Height;
    m_bufferCount = desc.BufferCount;
    ConfigureColorSpace(desc.BufferDesc.Format, m_hwnd, hintedColorSpace, colorSpaceHintValid);

    // 1. RTV 描述符堆（RTV 在每帧提交时针对当前后台缓冲重写）
    // 1. RTV descriptor heap (the RTV is rewritten for the current back buffer on every submit)
    D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
    rtvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    // 堆容量按上限预留：绑定可以在缓冲数不同的两条交换链之间复用，纹理索引始终落在堆内
    // Size the heap to the cap: one binding serves both swap chains even when their buffer counts differ, so the texture index always stays inside the heap
    rtvDesc.NumDescriptors = kMaxBackBuffers + 2; // Last two slots hold the HDR10 overlay RTV and the game-frame conversion RTV.
    if (FAILED(m_d3d12Device->CreateDescriptorHeap(&rtvDesc, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&m_rtvHeap)))) {
        ReleaseGpuResources(false);
        return false;
    }
    m_rtvStride = m_d3d12Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    // 确认缓冲可作为 D3D12 资源取得，随即释放，不跨帧持有
    // Confirm the buffer is obtainable as a D3D12 resource, then release it right away; it is not held across frames
    ID3D12Resource* probeBuffer = nullptr;
    if (FAILED(swapChain->GetBuffer(0, __uuidof(ID3D12Resource), reinterpret_cast<void**>(&probeBuffer))) || !probeBuffer) {
        ReleaseGpuResources(false);
        return false;
    }
    probeBuffer->Release();

    // 2. HDR10 合成管线
    // 2. HDR10 composite pipeline
    // 两个 SRV 描述符表（t0 overlay、t1 scene）+ 4 个 32bit 根常量（b0：mode/white/studio/pad）
    // Two SRV descriptor tables (t0 overlay, t1 scene) + 4 32-bit root constants (b0: mode/white/studio/pad)
    D3D12_DESCRIPTOR_RANGE ranges[2]{};
    ranges[0] = { D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND };
    ranges[1] = { D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND };
    D3D12_ROOT_PARAMETER params[3]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[0].DescriptorTable = { 1, &ranges[0] };
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[1].DescriptorTable = { 1, &ranges[1] };
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[2].Constants = { 0, 0, 4 };

    D3D12_STATIC_SAMPLER_DESC samp{};
    samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = samp.AddressV = samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_ROOT_SIGNATURE_DESC rsDesc{};
    rsDesc.NumParameters = 3;
    rsDesc.pParameters = params;
    rsDesc.NumStaticSamplers = 1;
    rsDesc.pStaticSamplers = &samp;
    ID3DBlob* sigBlob = nullptr;
    ID3DBlob* errBlob = nullptr;
    HRESULT hr = D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &sigBlob, &errBlob);
    SafeRelease(&errBlob);
    if (SUCCEEDED(hr)) {
        hr = m_d3d12Device->CreateRootSignature(0, sigBlob->GetBufferPointer(), sigBlob->GetBufferSize(),
                                                __uuidof(ID3D12RootSignature), reinterpret_cast<void**>(&m_rootSig));
    }
    SafeRelease(&sigBlob);
    if (FAILED(hr)) { ReleaseGpuResources(false); return false; }

    ID3DBlob* vs = nullptr;
    ID3DBlob* ps = nullptr;
    if (!EnsureCompositeShaderBlobs(&vs, &ps) || !vs || !ps) { SafeRelease(&vs); SafeRelease(&ps); ReleaseGpuResources(false); return false; }

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = m_rootSig;
    pso.VS = { vs->GetBufferPointer(), vs->GetBufferSize() };
    pso.PS = { ps->GetBufferPointer(), ps->GetBufferSize() };
    // 着色器在线性光下混合并写回最终的 PQ 值。
    // The shader blends in linear light and writes the final PQ value.
    pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso.SampleMask = UINT_MAX;
    pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso.RasterizerState.DepthClipEnable = TRUE;
    pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets = 1;
    pso.RTVFormats[0] = m_format;
    pso.SampleDesc.Count = 1;
    hr = m_d3d12Device->CreateGraphicsPipelineState(&pso, __uuidof(ID3D12PipelineState),
                                                    reinterpret_cast<void**>(&m_psoOverwrite));
    SafeRelease(&vs);
    SafeRelease(&ps);
    if (FAILED(hr)) { ReleaseGpuResources(false); return false; }

    // 游戏帧转换 PSO（可选）：HDR PQ 下副本按 BGRA8 建，后台缓冲格式不同（如 R10G10B10A2）时采集用它把
    // PQ 场景转成 sRGB 底图，根签名与描述符堆复用合成通道的。后台缓冲本身就是 BGRA8 时永远用不到。
    // 创建失败不阻断绑定：没有图层声明底图需求的会话用不到它，有需求时 EnsureGameFrameTexture 按既有
    // 降级口径返回 false。
    // Game-frame conversion PSO (optional): under HDR PQ the copy is BGRA8, so when the back-buffer format
    // differs (e.g. R10G10B10A2) the capture uses it to turn the PQ scene into an sRGB backdrop, reusing the
    // composite root signature and descriptor heap. Never needed when the back buffer is already BGRA8.
    // A creation failure does not block the bind: sessions without a backdrop demand never touch it, and with
    // a demand EnsureGameFrameTexture returns false under the existing degrade rule.
    if (m_format != DXGI_FORMAT_B8G8R8A8_UNORM) {
        ID3DBlob* convertVs = nullptr;
        ID3DBlob* unusedPs = nullptr;
        ID3DBlob* convertPs = nullptr;
        if (EnsureCompositeShaderBlobs(&convertVs, &unusedPs) && EnsureGameFrameConvertPsBlob(&convertPs) &&
            convertVs && convertPs) {
            D3D12_GRAPHICS_PIPELINE_STATE_DESC convertPso{};
            convertPso.pRootSignature = m_rootSig;
            convertPso.VS = { convertVs->GetBufferPointer(), convertVs->GetBufferSize() };
            convertPso.PS = { convertPs->GetBufferPointer(), convertPs->GetBufferSize() };
            convertPso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
            convertPso.SampleMask = UINT_MAX;
            convertPso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
            convertPso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
            convertPso.RasterizerState.DepthClipEnable = TRUE;
            convertPso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            convertPso.NumRenderTargets = 1;
            convertPso.RTVFormats[0] = DXGI_FORMAT_B8G8R8A8_UNORM;
            convertPso.SampleDesc.Count = 1;
            if (FAILED(m_d3d12Device->CreateGraphicsPipelineState(&convertPso, __uuidof(ID3D12PipelineState),
                                                                  reinterpret_cast<void**>(&m_psoGameFrameConvert)))) {
                LogWarn("Game frame HDR PQ conversion PSO unavailable; backdrop will degrade");
            }
        }
        SafeRelease(&convertVs);
        SafeRelease(&unusedPs);
        SafeRelease(&convertPs);
    }

    // 3. SRV 描述符堆 + overlay 纹理与场景纹理
    // 3. SRV descriptor heap + overlay texture and scene texture
    D3D12_DESCRIPTOR_HEAP_DESC srvDesc{};
    srvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvDesc.NumDescriptors = 2;
    srvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(m_d3d12Device->CreateDescriptorHeap(&srvDesc, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&m_srvHeap)))) {
        ReleaseGpuResources(false);
        return false;
    }
    m_srvStride = m_d3d12Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    D3D12_HEAP_PROPERTIES defaultHeap{};
    defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC texDesc{};
    texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texDesc.Width = m_width;
    texDesc.Height = m_height;
    texDesc.DepthOrArraySize = 1;
    texDesc.MipLevels = 1;
    texDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    texDesc.SampleDesc.Count = 1;
    texDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    const D3D12_CLEAR_VALUE transparent{texDesc.Format, {0, 0, 0, 0}};
    // 叠加层纹理每次绑定都按当前尺寸新建（共享纹理随 Direct2D 叠加层链一起移除）
    // The overlay texture is recreated at the current size on every bind (the shared texture went away with the Direct2D overlay chain)
    SafeRelease(&m_overlayTex);
    if (FAILED(m_d3d12Device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &texDesc,
                                                      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &transparent,
                                                      __uuidof(ID3D12Resource), reinterpret_cast<void**>(&m_overlayTex)))) {
        ReleaseGpuResources(false);
        return false;
    }
    auto overlayRtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    overlayRtv.ptr += static_cast<SIZE_T>(kMaxBackBuffers) * m_rtvStride;
    m_d3d12Device->CreateRenderTargetView(m_overlayTex, nullptr, overlayRtv);

    // 场景纹理与后台缓冲同格式，用于 HDR PQ 路径下先拷贝原场景再做 PQ 编码合成
    // The scene texture matches the back-buffer format; in the HDR PQ path the original frame is copied here before PQ-encoded compositing
    D3D12_RESOURCE_DESC sceneDesc = texDesc;
    sceneDesc.Format = m_format;
    sceneDesc.Flags = D3D12_RESOURCE_FLAG_NONE;
    if (FAILED(m_d3d12Device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &sceneDesc,
                                                      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
                                                      __uuidof(ID3D12Resource), reinterpret_cast<void**>(&m_sceneTex)))) {
        ReleaseGpuResources(false);
        return false;
    }

    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;
    srv.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    // SRV 堆布局：槽 0 = overlay 纹理（t0），槽 1 = 场景纹理（t1）
    // SRV heap layout: slot 0 = overlay texture (t0), slot 1 = scene texture (t1)
    m_d3d12Device->CreateShaderResourceView(m_overlayTex, &srv, m_srvHeap->GetCPUDescriptorHandleForHeapStart());
    srv.Format = m_format;
    D3D12_CPU_DESCRIPTOR_HANDLE srv1 = m_srvHeap->GetCPUDescriptorHandleForHeapStart();
    srv1.ptr += m_srvStride;
    m_d3d12Device->CreateShaderResourceView(m_sceneTex, &srv, srv1);

    // 4. 逐帧命令分配器、命令列表与 Fence。
    // 4. Per-frame command allocators, command lists and fence.
    for (std::size_t i = 0; i < kFrameSlots; ++i) {
        if (FAILED(m_d3d12Device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), reinterpret_cast<void**>(&m_allocators[i]))) ||
            FAILED(m_d3d12Device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_allocators[i], nullptr, __uuidof(ID3D12GraphicsCommandList), reinterpret_cast<void**>(&m_cmdLists[i]))) ||
            FAILED(m_cmdLists[i]->Close())) {
            ReleaseGpuResources(false);
            return false;
        }
    }
    if (FAILED(m_d3d12Device->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), reinterpret_cast<void**>(&m_fence)))) {
        ReleaseGpuResources(false);
        return false;
    }
    // 手动重置的自动事件，用于 WaitD3D12Idle 中的 SetEventOnCompletion 等待
    // A manual-reset event used with SetEventOnCompletion in WaitD3D12Idle
    m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    m_isD3D12 = true;
    m_bound = true;
    m_boundChainIdentity = CanonicalComIdentityToken(m_swapChain);
    LogInfo("Present backend bound (D3D12): %ux%u buffers=%u format=%u hdr_mode=%.0f white=%.1f; bind_ms=%llu",
            m_width, m_height, m_bufferCount, static_cast<unsigned>(m_format), m_colorMode.load(), m_sdrWhiteNits.load(),
            static_cast<unsigned long long>(GetTickCount64() - bindStartTick));
    return true;
}

// 绑定 D3D11 交换链：从交换链取设备与立即上下文，创建 RTV、着色器、纹理、混合/采样器等状态
// Bind a D3D11 swap chain: take the device and immediate context from the swap chain, then create the RTV, shaders, textures, blend/sampler states
bool PresentBackend::BindD3D11(IDXGISwapChain* swapChain,
                               DXGI_COLOR_SPACE_TYPE hintedColorSpace, bool colorSpaceHintValid) {
    if (!swapChain) return false;
    ID3D11Device* dev = nullptr;
    if (FAILED(swapChain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&dev))) || !dev) return false;
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(swapChain->GetDesc(&desc)) || desc.BufferDesc.Width == 0 || desc.BufferDesc.Height == 0) {
        dev->Release();
        return false;
    }

    if (!TryReleaseGpuResourcesWithoutWait()) {
        dev->Release();
        return false;
    }
    // 后端只保留一套设备：GPU 资源已在上一步按当前交换链释放，这里直接接管新的 D3D11 设备
    // The backend keeps one device at a time: the previous GPU resources were released above for this swap chain, so the new D3D11 device is taken over directly
    m_d3d11Device = dev;
    m_d3d11Device->GetImmediateContext(&m_d3d11Ctx);
    if (FAILED(m_d3d11Device->CreateDeferredContext(0, &m_d3d11DrawCtx))) {
        ID3D11Device1* device1 = nullptr;
        const auto level = m_d3d11Device->GetFeatureLevel();
        HRESULT stateHr = m_d3d11Device->QueryInterface(IID_PPV_ARGS(&device1));
        if (SUCCEEDED(stateHr)) stateHr = m_d3d11Ctx->QueryInterface(IID_PPV_ARGS(&m_d3d11StateCtx));
        if (SUCCEEDED(stateHr)) {
            const UINT flags = (m_d3d11Device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED)
                ? D3D11_1_CREATE_DEVICE_CONTEXT_STATE_SINGLETHREADED : 0;
            stateHr = device1->CreateDeviceContextState(flags, &level, 1, D3D11_SDK_VERSION,
                __uuidof(ID3D11Device), nullptr, &m_d3d11PrivateState);
        }
        SafeRelease(&device1);
        if (FAILED(stateHr)) { ReleaseGpuResources(false); return false; }
        m_d3d11DrawCtx = m_d3d11Ctx;
        m_d3d11DrawCtx->AddRef();
    }
    m_swapChain = swapChain;
    m_hwnd = GetSwapChainWindow(swapChain);
    m_width = desc.BufferDesc.Width;
    m_height = desc.BufferDesc.Height;
    m_bufferCount = desc.BufferCount;
    ConfigureColorSpace(desc.BufferDesc.Format, m_hwnd, hintedColorSpace, colorSpaceHintValid);

    ID3D11Texture2D* bb = nullptr;
    if (FAILED(swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb))) || !bb) {
        ReleaseGpuResources(false);
        return false;
    }
    // 仅校验能创建 RTV；RTV 与缓冲引用在每帧提交时重新获取并释放
    // Only verify an RTV can be created; the RTV and buffer reference are re-acquired and released on every submit
    ID3D11RenderTargetView* probeRtv = nullptr;
    const HRESULT rtvHr = m_d3d11Device->CreateRenderTargetView(bb, nullptr, &probeRtv);
    SafeRelease(&probeRtv);
    bb->Release();
    if (FAILED(rtvHr)) { ReleaseGpuResources(false); return false; }

    ID3DBlob* vs = nullptr;
    ID3DBlob* ps = nullptr;
    ID3DBlob* err = nullptr;
    HRESULT hr = D3DCompile(kCompositeShaderSource, sizeof(kCompositeShaderSource), "CMMPresent11", nullptr, nullptr,
                            "VS", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vs, &err);
    SafeRelease(&err);
    if (SUCCEEDED(hr)) {
        hr = D3DCompile(kCompositeShaderSource, sizeof(kCompositeShaderSource), "CMMPresent11", nullptr, nullptr,
                        "PS", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ps, &err);
    }
    SafeRelease(&err);
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &m_d3d11Vs);
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &m_d3d11Ps);
    SafeRelease(&vs);
    SafeRelease(&ps);

    // 常量缓冲固定 16 字节，对应着色器 b0 的 4 个 float（mode/white/studio/pad）
    // The constant buffer is a fixed 16 bytes, matching the shader's b0 with 4 floats (mode/white/studio/pad)
    D3D11_BUFFER_DESC cbDesc{ 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateBuffer(&cbDesc, nullptr, &m_d3d11Cb);

    // HDR10 合成前先把原生界面画到预乘的 BGRA 纹理。
    // Draw the native UI into a premultiplied BGRA texture before HDR10 composition.
    D3D11_TEXTURE2D_DESC td{};
    td.Width = m_width; td.Height = m_height; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateTexture2D(&td, nullptr, &m_d3d11OverlayTex);
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateRenderTargetView(m_d3d11OverlayTex, nullptr, &m_d3d11OverlayRtv);
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateShaderResourceView(m_d3d11OverlayTex, nullptr, &m_d3d11OverlaySrv);

    // 场景纹理：与后台缓冲同格式，HDR PQ 路径下用于暂存原场景
    // Scene texture: same format as the back buffer, holds the original frame in the HDR PQ path
    D3D11_TEXTURE2D_DESC sd = td;
    sd.Format = m_format; sd.Usage = D3D11_USAGE_DEFAULT; sd.CPUAccessFlags = 0;
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateTexture2D(&sd, nullptr, &m_d3d11SceneTex);
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateShaderResourceView(m_d3d11SceneTex, nullptr, &m_d3d11SceneSrv);

    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateBlendState(&bd, &m_d3d11Overwrite);

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateRasterizerState(&rd, &m_d3d11Raster);

    D3D11_SAMPLER_DESC samp{};
    samp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = samp.AddressV = samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateSamplerState(&samp, &m_d3d11Sampler);

    if (FAILED(hr)) { ReleaseGpuResources(false); return false; }

    // 游戏帧转换 PS（可选）：与 D3D12 转换 PSO 同一份 HLSL，复用 m_d3d11Vs 的全屏三角形。编译或创建失败
    // 不阻断绑定，有底图需求时 EnsureGameFrameTexture 按既有降级口径返回 false。
    // Game-frame conversion PS (optional): same HLSL as the D3D12 conversion PSO, reusing m_d3d11Vs's
    // fullscreen triangle. A compile/create failure does not block the bind; with a backdrop demand
    // EnsureGameFrameTexture returns false under the existing degrade rule.
    if (m_format != DXGI_FORMAT_B8G8R8A8_UNORM) {
        ID3DBlob* convertPs = nullptr;
        ID3DBlob* convertErr = nullptr;
        const HRESULT convertHr = D3DCompile(kGameFrameConvertShaderSource, sizeof(kGameFrameConvertShaderSource),
                                             "CMMGameFrameConvert11", nullptr, nullptr, "PS", "ps_5_0",
                                             D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &convertPs, &convertErr);
        if (FAILED(convertHr) && convertErr) {
            LogError("Game frame conversion shader failed to compile: %s",
                     static_cast<const char*>(convertErr->GetBufferPointer()));
        }
        SafeRelease(&convertErr);
        if (SUCCEEDED(convertHr) && convertPs &&
            FAILED(m_d3d11Device->CreatePixelShader(convertPs->GetBufferPointer(), convertPs->GetBufferSize(),
                                                    nullptr, &m_d3d11GameFramePs))) {
            LogWarn("Game frame HDR PQ conversion shader unavailable; backdrop will degrade");
        }
        SafeRelease(&convertPs);
    }

    m_isD3D12 = false;
    m_bound = true;
    m_boundChainIdentity = CanonicalComIdentityToken(m_swapChain);
    LogInfo("Present backend bound (D3D11): %ux%u format=%u", m_width, m_height, static_cast<unsigned>(m_format));
    return true;
}


// 按当前帧尺寸与记录器图层目标的格式口径创建宿主自有的游戏画面副本；只有层声明需求后才会走到这里，绝不回读 CPU
// Create the host-owned game-frame copy at the current frame size, following the recorder's layer-target format
// rule; this runs only after a layer declared the demand, and the copy never comes back to the CPU
// 格式口径与 EnsureDraw12/Record 的图层目标一致：HDR PQ 下图层目标是 BGRA8，副本也按 BGRA8 建，后台缓冲
// 格式不同（如 R10G10B10A2）时采集改用转换 pass 填充；其余模式副本仍与后台缓冲同格式，整帧同格式拷贝。
// The format rule matches the layer targets of EnsureDraw12/Record: under HDR PQ the layer target is BGRA8, so
// the copy is BGRA8 too and the capture fills it through a conversion pass when the back-buffer format differs
// (e.g. R10G10B10A2); other modes keep the back-buffer format and do a plain same-format full-frame copy.
bool PresentBackend::EnsureGameFrameTexture() {
    if (m_width == 0 || m_height == 0) return false;
    const bool hdrPq = GetColorMode() == 2;
    const DXGI_FORMAT copyFormat = hdrPq ? DXGI_FORMAT_B8G8R8A8_UNORM : m_format;
    const bool needConvert = copyFormat != m_format;
    if (m_isD3D12) {
        if (!m_d3d12Device) return false;
        if (needConvert && (!m_psoGameFrameConvert || !m_rtvHeap || !m_rootSig || !m_srvHeap)) {
            LogWarn("Game frame copy unavailable: HDR PQ conversion pipeline not ready (%ux%u format=%u)",
                    m_width, m_height, static_cast<unsigned>(m_format));
            return false;
        }
        if (m_gameFrameSource.d3d12 && m_gameFrameSource.width == m_width &&
            m_gameFrameSource.height == m_height && m_gameFrameSource.format == copyFormat)
            return true;
        if (m_gameFrameSource.d3d12 && !IsD3D12GpuIdle()) {
            // 尺寸或格式变了（例如 HDR PQ 开关让副本格式在 BGRA8 与后台缓冲格式之间切换）：旧副本可能仍被
            // 飞行中的命令列表引用，D3D12 不替应用保活资源，等 GPU 空闲再重建，本帧按降级口径跳过。
            // The size or format changed (e.g. an HDR PQ toggle switches the copy format between BGRA8 and the
            // back-buffer format): the old copy may still be referenced by in-flight command lists and D3D12
            // does not keep resources alive for the app, so wait for the GPU to go idle before rebuilding and
            // skip this frame under the degrade rule.
            return false;
        }
        ReleaseGameFrameTexture();
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = m_width;
        desc.Height = m_height;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        // 格式跟图层目标同口径（见函数头注释）：与后台缓冲同格式时整帧拷贝是同格式复制，不需要任何转换；
        // HDR PQ 下是 BGRA8，采集改用转换 pass，因此纹理要带 ALLOW_RENDER_TARGET 并预留 RTV 描述符。
        // The format follows the layer-target rule (see the header comment): when it matches the back buffer the
        // full-frame copy is a same-format copy with no conversion; under HDR PQ it is BGRA8 and the capture uses
        // a conversion pass, so the texture needs ALLOW_RENDER_TARGET and a reserved RTV descriptor.
        desc.Format = copyFormat;
        desc.SampleDesc.Count = 1;
        desc.Flags = needConvert ? D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET : D3D12_RESOURCE_FLAG_NONE;
        ID3D12Resource* texture = nullptr;
        // 初始状态取 GENERIC_READ：副本拷入后就常驻在这里（含 COPY_SOURCE 与 PIXEL_SHADER_RESOURCE），
        // 层目标铺底直接当拷贝源、之后需要采样也不用再迁移状态。
        // Initial state is GENERIC_READ: after the copy-in the copy rests there (both COPY_SOURCE and
        // PIXEL_SHADER_RESOURCE), so layer-target seeding uses it directly as a copy source and later
        // sampling needs no further transition.
        if (FAILED(m_d3d12Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                          __uuidof(ID3D12Resource),
                                                          reinterpret_cast<void**>(&texture))) || !texture) {
            LogWarn("Game frame copy unavailable: CreateCommittedResource failed (%ux%u format=%u)",
                    m_width, m_height, static_cast<unsigned>(copyFormat));
            return false;
        }
        if (needConvert) {
            // 转换 pass 的渲染目标视图固定放在 RTV 堆的最后一个槽位（kMaxBackBuffers+1）。
            // The conversion pass's RTV lives in the last RTV heap slot (kMaxBackBuffers+1).
            auto frameRtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
            frameRtv.ptr += static_cast<SIZE_T>(kMaxBackBuffers + 1) * m_rtvStride;
            m_d3d12Device->CreateRenderTargetView(texture, nullptr, frameRtv);
        }
        m_gameFrameSource.d3d12 = texture;
        m_gameFrameSource.d3d12State = D3D12_RESOURCE_STATE_GENERIC_READ;
        m_gameFrameSource.width = m_width;
        m_gameFrameSource.height = m_height;
        m_gameFrameSource.format = copyFormat;
        return true;
    }

    if (!m_d3d11Device) return false;
    if (needConvert && !m_d3d11GameFramePs) {
        LogWarn("Game frame copy unavailable: HDR PQ conversion shader not ready (%ux%u format=%u)",
                m_width, m_height, static_cast<unsigned>(m_format));
        return false;
    }
    if (m_gameFrameTexture11 && m_gameFrameSource.width == m_width && m_gameFrameSource.height == m_height &&
        m_gameFrameSource.format == copyFormat)
        return true;
    ReleaseGameFrameTexture();
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = m_width;
    desc.Height = m_height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    // 格式口径同 D3D12 一侧（见函数头注释）；需要转换采集时额外带渲染目标绑定并创建 RTV。
    // Same format rule as on D3D12 (see the header comment); a conversion capture additionally needs the
    // render-target bind flag and an RTV.
    desc.Format = copyFormat;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (needConvert ? D3D11_BIND_RENDER_TARGET : 0);
    if (FAILED(m_d3d11Device->CreateTexture2D(&desc, nullptr, &m_gameFrameTexture11)) || !m_gameFrameTexture11) {
        LogWarn("Game frame copy unavailable: CreateTexture2D failed (%ux%u format=%u)",
                m_width, m_height, static_cast<unsigned>(copyFormat));
        return false;
    }
    if (FAILED(m_d3d11Device->CreateShaderResourceView(m_gameFrameTexture11, nullptr, &m_gameFrameSource.d3d11)) ||
        !m_gameFrameSource.d3d11) {
        LogWarn("Game frame copy unavailable: CreateShaderResourceView failed (%ux%u)", m_width, m_height);
        SafeRelease(&m_gameFrameTexture11);
        m_gameFrameSource.d3d11 = nullptr;
        return false;
    }
    if (needConvert) {
        if (FAILED(m_d3d11Device->CreateRenderTargetView(m_gameFrameTexture11, nullptr, &m_gameFrameRtv11)) ||
            !m_gameFrameRtv11) {
            LogWarn("Game frame copy unavailable: CreateRenderTargetView failed (%ux%u)", m_width, m_height);
            SafeRelease(&m_gameFrameRtv11);
            SafeRelease(&m_gameFrameSource.d3d11);
            SafeRelease(&m_gameFrameTexture11);
            return false;
        }
    }
    m_gameFrameSource.width = m_width;
    m_gameFrameSource.height = m_height;
    m_gameFrameSource.format = copyFormat;
    return true;
}

// 释放游戏画面副本的纹理、视图与句柄；本帧也不再拷贝
// Release the game-frame copy texture, its view and the handles; this frame stops copying as well
void PresentBackend::ReleaseGameFrameTexture() {
    SafeRelease(&m_gameFrameSource.d3d11);
    SafeRelease(&m_gameFrameRtv11);
    SafeRelease(&m_gameFrameTexture11);
    SafeRelease(&m_gameFrameSource.d3d12);
    SafeRelease(&m_brightnessStaging11);
    SafeRelease(&m_brightnessReadback12);
    // 亮度复制的独立命令对象与布局状态随副本一起释放；调用路径已保证 GPU 空闲（含独立围栏）
    // The dedicated brightness command objects and layout state are released together with the copy; call paths have already
    // guaranteed the GPU is idle (including the dedicated fence)
    SafeRelease(&m_brightnessCmdList12);
    SafeRelease(&m_brightnessAllocator12);
    SafeRelease(&m_brightnessFence12);
    m_brightnessCopyPending12 = false;
    m_brightnessFenceValue12 = 0;
    m_brightnessRowPitch12 = 0;
    m_brightnessReadbackBytes12 = 0;
    m_brightnessFormat12 = DXGI_FORMAT_UNKNOWN;
    m_gameFrameSource.d3d12State = D3D12_RESOURCE_STATE_GENERIC_READ;
    m_gameFrameSource.width = 0;
    m_gameFrameSource.height = 0;
    m_gameFrameSource.format = DXGI_FORMAT_UNKNOWN;
    m_copyGameFrame = false;
}

// 亮度采样节流：约每 15 帧且在游戏帧副本可用时才执行一次 GPU 读回。
// Brightness sampling throttle: performs a GPU readback roughly every 15 frames, only when the game-frame
// copy is available.
void PresentBackend::PollGameFrameBrightness() noexcept {
    if (!m_copyGameFrame || !m_gameFrameSource.Ready()) return;
    if (++m_brightnessPollCounter < 15u) return;
    m_brightnessPollCounter = 0;
    if (m_isD3D12) PollBrightnessD3D12();
    else           PollBrightnessD3D11();
}

// 亮度采样支持的像素格式→每像素字节数；不支持的格式返回 0（本次采样跳过，保留上一有效亮度）。
// Bytes per pixel for formats supported by brightness sampling; unsupported formats return 0 (the sample is skipped, keeping the
// last valid brightness).
static UINT BrightnessBytesPerPixel(DXGI_FORMAT format) noexcept {
    switch (format) {
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
            return 4;
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
            return 8;
        default:
            return 0;
    }
}

// half 浮点转 float（解析 FP16/scRGB 缓冲用）；无穷与 NaN 返回 0，避免污染亮度累加。
// Convert a half-precision float to float (used to parse FP16/scRGB buffers); infinity and NaN return 0 so they cannot pollute
// the luminance accumulation.
static float HalfToFloat(std::uint16_t half) noexcept {
    const std::uint32_t sign = (static_cast<std::uint32_t>(half) & 0x8000u) << 16;
    const std::int32_t exponent = (half >> 10) & 0x1f;
    const std::uint32_t mantissa = half & 0x3ffu;
    float value = 0.0f;
    if (exponent == 0) {
        value = std::ldexp(static_cast<float>(mantissa), -24);
    } else if (exponent == 31) {
        return 0.0f;
    } else {
        value = std::ldexp(static_cast<float>(mantissa | 0x400u), exponent - 25);
    }
    return sign ? -value : value;
}

// D3D11 亮度采样：整帧拷入暂存纹理，Map 后稀疏采样计算 Rec.709 平均亮度。
// Uses DO_NOT_WAIT so a busy GPU never stalls the render thread; the sample is skipped on contention.
void PresentBackend::PollBrightnessD3D11() noexcept {
    if (!m_gameFrameTexture11 || !m_d3d11Ctx || !m_d3d11Device) return;

    D3D11_TEXTURE2D_DESC desc{};
    m_gameFrameTexture11->GetDesc(&desc);
    if (desc.Width == 0 || desc.Height == 0) return;
    // 按格式取每像素字节数：FP16/scRGB 是 8 字节每像素，按 4 字节解析会读错亮度
    // Bytes per pixel follow the format: FP16/scRGB is 8 bytes per pixel, and parsing it as 4 would read wrong luminance
    const UINT bytesPerPixel = BrightnessBytesPerPixel(desc.Format);
    if (bytesPerPixel == 0) return;

    if (!m_brightnessStaging11) {
        D3D11_TEXTURE2D_DESC stagingDesc = desc;
        stagingDesc.BindFlags = 0;
        stagingDesc.MiscFlags = 0;
        stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        stagingDesc.Usage = D3D11_USAGE_STAGING;
        if (FAILED(m_d3d11Device->CreateTexture2D(&stagingDesc, nullptr, &m_brightnessStaging11)) ||
            !m_brightnessStaging11) {
            return;
        }
    }

    m_d3d11Ctx->CopyResource(m_brightnessStaging11, m_gameFrameTexture11);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(m_d3d11Ctx->Map(m_brightnessStaging11, 0, D3D11_MAP_READ,
                               D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped)) || !mapped.pData) {
        return; // GPU 还在忙，本次跳过，下个采样周期重试。
    }

    // 稀疏采样：目标约 32x32 个采样点，按步长跳过其余像素。
    const std::uint32_t stepX = std::max(1u, desc.Width / 32u);
    const std::uint32_t stepY = std::max(1u, desc.Height / 32u);
    const bool bgra = (desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                       desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
    const bool fp16 = (desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT);
    double totalLum = 0.0;
    std::uint32_t samples = 0;
    for (std::uint32_t y = 0; y < desc.Height; y += stepY) {
        const auto* row = static_cast<const std::uint8_t*>(mapped.pData) + y * mapped.RowPitch;
        for (std::uint32_t x = 0; x < desc.Width; x += stepX) {
            const std::uint8_t* px = row + x * bytesPerPixel;
            float r, g, b;
            if (fp16) {
                r = HalfToFloat(static_cast<std::uint16_t>(px[0] | (px[1] << 8)));
                g = HalfToFloat(static_cast<std::uint16_t>(px[2] | (px[3] << 8)));
                b = HalfToFloat(static_cast<std::uint16_t>(px[4] | (px[5] << 8)));
            } else if (bgra) { b = px[0] / 255.0f; g = px[1] / 255.0f; r = px[2] / 255.0f; }
            else       { r = px[0] / 255.0f; g = px[1] / 255.0f; b = px[2] / 255.0f; }
            totalLum += 0.2126 * r + 0.7152 * g + 0.0722 * b;
            ++samples;
        }
    }
    m_d3d11Ctx->Unmap(m_brightnessStaging11, 0);

    if (samples > 0) {
        m_cachedBrightness.store(static_cast<float>(totalLum / samples), std::memory_order_release);
    }
}

// D3D12 亮度采样：分两阶段避免阻塞渲染线程。
// 阶段 A（上一个采样周期发出的拷贝已完成）：检查围栏，完成则 Map 读回并计算亮度。
// 阶段 B：把当前游戏帧副本拷入读回缓冲并_signal_围栏，供下一个采样周期读取。
void PresentBackend::PollBrightnessD3D12() noexcept {
    if (!m_d3d12Device) return;

    // 阶段 A：上一次拷贝是否已完成（独立围栏，不占用帧槽的共享围栏）。
    // Stage A: whether the previous copy completed (dedicated fence, not the frame-slot shared fence).
    if (m_brightnessCopyPending12) {
        if (m_brightnessFence12 && m_brightnessFence12->GetCompletedValue() >= m_brightnessFenceValue12 &&
            m_brightnessReadback12) {
            void* data = nullptr;
            // 读回范围使用 GetCopyableFootprints 得到的总字节数，不再按 width*height*4 手工计算
            // The read range uses the total bytes from GetCopyableFootprints instead of a hand-computed width*height*4
            D3D12_RANGE readRange{ 0, SIZE_T(m_brightnessReadbackBytes12) };
            if (SUCCEEDED(m_brightnessReadback12->Map(0, &readRange, &data)) && data) {
                const std::uint32_t w = m_gameFrameSource.width;
                const std::uint32_t h = m_gameFrameSource.height;
                const std::uint32_t stepX = std::max(1u, w / 32u);
                const std::uint32_t stepY = std::max(1u, h / 32u);
                const auto* bytes = static_cast<const std::uint8_t*>(data);
                // 行距用对齐后的值，每像素字节数按格式取：FP16 是 8 字节，按 4 字节解析会越界读错
                // The row pitch is the aligned value and the bytes per pixel follow the format: FP16 is 8 bytes, and parsing it
                // as 4 would read out of bounds
                const UINT bytesPerPixel = BrightnessBytesPerPixel(m_brightnessFormat12);
                const bool bgra = (m_brightnessFormat12 == DXGI_FORMAT_B8G8R8A8_UNORM ||
                                   m_brightnessFormat12 == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
                const bool fp16 = (m_brightnessFormat12 == DXGI_FORMAT_R16G16B16A16_FLOAT);
                double totalLum = 0.0;
                std::uint32_t samples = 0;
                if (bytesPerPixel != 0) {
                    for (std::uint32_t y = 0; y < h; y += stepY) {
                        const auto* row = bytes + static_cast<std::uint64_t>(y) * m_brightnessRowPitch12;
                        for (std::uint32_t x = 0; x < w; x += stepX) {
                            const std::uint8_t* px = row + static_cast<std::uint64_t>(x) * bytesPerPixel;
                            float r, g, b;
                            if (fp16) {
                                r = HalfToFloat(static_cast<std::uint16_t>(px[0] | (px[1] << 8)));
                                g = HalfToFloat(static_cast<std::uint16_t>(px[2] | (px[3] << 8)));
                                b = HalfToFloat(static_cast<std::uint16_t>(px[4] | (px[5] << 8)));
                            } else if (bgra) { b = px[0] / 255.0f; g = px[1] / 255.0f; r = px[2] / 255.0f; }
                            else       { r = px[0] / 255.0f; g = px[1] / 255.0f; b = px[2] / 255.0f; }
                            totalLum += 0.2126 * r + 0.7152 * g + 0.0722 * b;
                            ++samples;
                        }
                    }
                }
                D3D12_RANGE writeRange{ 0, 0 };
                m_brightnessReadback12->Unmap(0, &writeRange);
                if (samples > 0) {
                    m_cachedBrightness.store(static_cast<float>(totalLum / samples), std::memory_order_release);
                }
            }
            m_brightnessCopyPending12 = false;
        } else {
            return; // 上一次拷贝还未完成，本周期不发起新拷贝。
        }
    }

    // 阶段 B：发起新的拷贝（游戏帧副本 -> 读回缓冲）。
    if (!m_gameFrameSource.d3d12 || m_gameFrameSource.width == 0 || m_gameFrameSource.height == 0) return;
    if (BrightnessBytesPerPixel(m_gameFrameSource.format) == 0) return;

    // 行距与总字节数必须取 GetCopyableFootprints 的对齐值：D3D12 要求行距 256 字节对齐，
    // 手工按 width*4 计算会让复制失败或越界写（FP16 还会低估总字节数）。
    // Row pitch and total bytes must come from GetCopyableFootprints: D3D12 requires 256-byte pitch alignment, and a
    // hand-computed width*4 pitch makes the copy fail or overrun (FP16 also underestimates the total bytes).
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT rowCount = 0;
    UINT64 rowSize = 0;
    UINT64 totalBytes = 0;
    const D3D12_RESOURCE_DESC sourceDesc = m_gameFrameSource.d3d12->GetDesc();
    m_d3d12Device->GetCopyableFootprints(&sourceDesc, 0, 1, 0, &footprint, &rowCount, &rowSize, &totalBytes);
    if (totalBytes == 0) return;
    if (!m_brightnessReadback12 || m_brightnessReadbackBytes12 != totalBytes ||
        m_brightnessFormat12 != m_gameFrameSource.format) {
        // 布局变化时重建读回缓冲；走到这里的前提是上一次复制已完成（阶段 A 门控），释放旧缓冲是安全的。
        // Rebuild the readback buffer when the layout changed; reaching here implies the previous copy completed (stage A
        // gate), so releasing the old buffer is safe.
        SafeRelease(&m_brightnessReadback12);
        m_brightnessReadbackBytes12 = 0;
        D3D12_RESOURCE_DESC bufDesc{};
        bufDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bufDesc.Width = totalBytes;
        bufDesc.Height = 1;
        bufDesc.DepthOrArraySize = 1;
        bufDesc.MipLevels = 1;
        bufDesc.Format = DXGI_FORMAT_UNKNOWN;
        bufDesc.SampleDesc.Count = 1;
        bufDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        bufDesc.Flags = D3D12_RESOURCE_FLAG_NONE;
        D3D12_HEAP_PROPERTIES heapProps{};
        heapProps.Type = D3D12_HEAP_TYPE_READBACK;
        if (FAILED(m_d3d12Device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &bufDesc,
                    D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_brightnessReadback12))) ||
            !m_brightnessReadback12) {
            return;
        }
        m_brightnessReadbackBytes12 = totalBytes;
        m_brightnessRowPitch12 = footprint.Footprint.RowPitch;
        m_brightnessFormat12 = m_gameFrameSource.format;
    }

    // 亮度复制使用独立的命令分配器/命令列表/围栏：不借用帧槽（帧槽受 m_slotFenceValues 保护，借用会重置仍在 GPU 执行的命令列表），
    // 也不推进 m_nextSlot 或共享 m_nextFenceValue。
    // Brightness copies use a dedicated command allocator/list/fence: they never borrow a frame slot (frame slots are guarded by
    // m_slotFenceValues, and borrowing one could reset a command list still executing on the GPU), and they never advance
    // m_nextSlot or the shared m_nextFenceValue.
    if (!m_brightnessAllocator12 || !m_brightnessCmdList12 || !m_brightnessFence12) {
        SafeRelease(&m_brightnessCmdList12);
        SafeRelease(&m_brightnessAllocator12);
        SafeRelease(&m_brightnessFence12);
        if (FAILED(m_d3d12Device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                    __uuidof(ID3D12CommandAllocator), reinterpret_cast<void**>(&m_brightnessAllocator12))) ||
            FAILED(m_d3d12Device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_brightnessAllocator12, nullptr,
                    __uuidof(ID3D12GraphicsCommandList), reinterpret_cast<void**>(&m_brightnessCmdList12))) ||
            FAILED(m_brightnessCmdList12->Close()) ||
            FAILED(m_d3d12Device->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence),
                    reinterpret_cast<void**>(&m_brightnessFence12)))) {
            SafeRelease(&m_brightnessCmdList12);
            SafeRelease(&m_brightnessAllocator12);
            SafeRelease(&m_brightnessFence12);
            return;
        }
    }
    ID3D12CommandQueue* queue = m_lastSubmitQueue ? m_lastSubmitQueue : m_d3d12Queue;
    if (!queue) return;
    ID3D12CommandAllocator* allocator = m_brightnessAllocator12;
    ID3D12GraphicsCommandList* list = m_brightnessCmdList12;
    // 走到这里的前提是上一次复制已由独立围栏证明完成（阶段 A 门控），此时重置是安全的。
    // Reaching here implies the previous copy was proven complete by the dedicated fence (stage A gate), so resetting is safe.
    if (FAILED(allocator->Reset()) || FAILED(list->Reset(allocator, nullptr))) return;

    D3D12_TEXTURE_COPY_LOCATION srcLoc{};
    srcLoc.pResource = m_gameFrameSource.d3d12;
    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    srcLoc.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION dstLoc{};
    dstLoc.pResource = m_brightnessReadback12;
    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    // 直接使用 GetCopyableFootprints 返回的对齐布局（含 Format 与 256 对齐的 RowPitch）
    // Use the aligned layout returned by GetCopyableFootprints directly (includes Format and the 256-aligned RowPitch)
    dstLoc.PlacedFootprint = footprint;

    // 副本常驻 GENERIC_READ，拷贝前转为 COPY_SOURCE，拷贝后恢复。
    D3D12_RESOURCE_BARRIER toCopy{};
    toCopy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    toCopy.Transition.pResource = m_gameFrameSource.d3d12;
    toCopy.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    toCopy.Transition.StateBefore = m_gameFrameSource.d3d12State;
    toCopy.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    list->ResourceBarrier(1, &toCopy);
    list->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
    D3D12_RESOURCE_BARRIER toRead{};
    toRead.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    toRead.Transition.pResource = m_gameFrameSource.d3d12;
    toRead.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    toRead.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    toRead.Transition.StateAfter = m_gameFrameSource.d3d12State;
    list->ResourceBarrier(1, &toRead);
    list->Close();
    ID3D12CommandList* lists[] = { list };
    queue->ExecuteCommandLists(1, lists);

    // 信号独立围栏；即使 Signal 失败也标记为在途——围栏值永远不会到达，后续采样自动停止，
    // 而不是冒险重置仍在执行的分配器。
    // Signal the dedicated fence; even when Signal fails the copy is marked in flight — the fence value never arrives, so later
    // sampling stops by itself instead of risking a reset of a still-executing allocator.
    m_brightnessFenceValue12 += 1;
    (void)queue->Signal(m_brightnessFence12, m_brightnessFenceValue12);
    m_brightnessCopyPending12 = true;
}

// 色彩空间可在不重建交换链时切换。按需保留两种目标格式的管线和图层，直到绑定释放。
// A color-space switch can keep the same swap chain. Keep each format's pipelines and layer targets
// alive until the binding retires, even when an earlier frame is still in flight.
rendering::GpuDraw12* PresentBackend::EnsureDraw12(bool hdrPq) {
    auto& draw = hdrPq ? m_hdrDraw12 : m_nativeDraw12;
    const auto format = hdrPq ? DXGI_FORMAT_B8G8R8A8_UNORM : m_format;
    if (!draw.Ready() && !draw.Initialize(m_d3d12Device, format, kFrameSlots)) return nullptr;
    return &draw;
}

// 共享资源只在前一队列完成后换手，绝不向游戏队列插入跨队列等待。
// Transfer shared resources only after the previous queue completes. Never enqueue a cross-queue wait.
std::size_t PresentBackend::AvailableSlot(ID3D12CommandQueue* queue, bool& queueChanged) noexcept {
    if (!queue || !m_fence || m_completionSignalPending) return kFrameSlots;
    const UINT64 completed = m_fence->GetCompletedValue();
    if (completed == UINT64_MAX) {
        m_gpuSubmitFailed.store(true, std::memory_order_release);
        return kFrameSlots;
    }
    queueChanged = queue != m_lastSubmitQueue &&
        (!m_lastSubmitQueue || !SameCanonicalComIdentity(queue, m_lastSubmitQueue));
    if (queueChanged && completed < m_nextFenceValue) {
        ++m_audit.deferredQueueSwitches;
        return kFrameSlots;
    }
    for (std::size_t off = 0; off < kFrameSlots; ++off) {
        const auto slot = (m_nextSlot + off) % kFrameSlots;
        if (completed >= m_slotFenceValues[slot]) return slot;
    }
    ++m_audit.busySlots;
    return kFrameSlots;
}

bool PresentBackend::SubmitD3D12(const PresentTarget& present,
                                 const rendering::GpuDrawBatch& nativeBatch, bool clearTarget,
                                 PresentBackend* preFgRecording) {
    const bool isPreFg = preFgRecording != nullptr;
    auto* swapChain = present.chain;
    auto* activeQueue = present.queue.Get();
    if (!m_d3d12Device || !activeQueue || !m_fence) return false;
    const int mode = GetColorMode();
    const bool hdrPq = mode == 2;
    if (hdrPq && (!m_overlayTex || !m_sceneTex || !m_srvHeap)) {
        m_gpuSubmitFailed.store(true, std::memory_order_release);
        LogError("D3D12 overlay texture or descriptor heap unavailable; requesting rebind");
        return false;
    }
    if (m_gpuSubmitFailed.load(std::memory_order_acquire)) return false;
    // 设备被移除则永久失败关闭（fail-closed），避免继续向坏设备提交命令
    // If the device was removed, fail closed permanently instead of submitting to a dead device
    if (const HRESULT reason = m_d3d12Device->GetDeviceRemovedReason(); FAILED(reason)) {
        m_gpuSubmitFailed.store(true, std::memory_order_release);
        LogError("D3D12 device removed before submit; reason=0x%08X", static_cast<unsigned>(reason));
        return false;
    }

    bool queueChanged = false;
    const auto slot = AvailableSlot(activeQueue, queueChanged);
    if (slot == kFrameSlots) return false;

    if (!swapChain || !m_rtvHeap || !present.Current("acquire")) return false;
    const UINT bbIndex = present.index;
    // 取消的命令列表可能已更新图集上传状态。仅在之前的工作完成后重建绘制缓存。
    // Recording can update atlas upload state before execution. Retire older GPU work
    // before discarding caches from a cancelled list, without waiting on Present.
    if (m_discardedRecording) {
        if (!IsD3D12GpuIdle()) return false;
        m_nativeDraw12 = {};
        m_hdrDraw12 = {};
        const bool copyRequested = m_copyGameFrame;
        ReleaseGameFrameTexture();
        m_copyGameFrame = copyRequested;
        m_discardedRecording = false;
    }
    // RTV 堆按上限预留，索引上限用堆容量而不是本链缓冲数
    // The RTV heap is sized to the cap, so the index bound follows the heap capacity rather than this chain's buffer count
    if (bbIndex >= kMaxBackBuffers) return false;
    // 本帧取当前后台缓冲，离开函数即释放：GPU 使用期间由交换链自身保活，我们的引用不得跨帧
    // Fetch the current back buffer for this frame and release it on return: the swap chain keeps it alive while the GPU uses it; our reference must not outlive the frame
    struct BackBufferRef {
        ID3D12Resource* p = nullptr;
        ~BackBufferRef() { if (p) p->Release(); }
    } bbRef;
    if (FAILED(swapChain->GetBuffer(bbIndex, __uuidof(ID3D12Resource), reinterpret_cast<void**>(&bbRef.p))) || !bbRef.p)
        return false;

    if (!present.Current("record")) return false;
    auto* draw = EnsureDraw12(hdrPq);
    if (!draw) return false;
    auto* alloc = m_allocators[slot];
    auto* list = m_cmdLists[slot];
    if (FAILED(alloc->Reset()) || FAILED(list->Reset(alloc, nullptr))) return false;

    // 资源状态屏障辅助 lambda：状态相同则跳过，避免冗余屏障
    // Resource-state barrier helper lambda: skips no-op transitions to avoid redundant barriers
    auto barrier = [&](ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        if (before == after) return;
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = { res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after };
        list->ResourceBarrier(1, &b);
    };

    auto* bb = bbRef.p;
    // 以命令槽 slot 作为 RTV 描述符下标（而非后台缓冲序号 bbIndex）：两条交换链并行交错提交时，
    // slot 受 m_slotFenceValues[slot] 严格保护，绝不会覆盖在途命令列表引用的 RTV 描述符。
    // Index the RTV heap by command slot instead of back-buffer index: when two swap chains submit
    // interleaved work, slot is strictly guarded by m_slotFenceValues[slot], so an in-flight command
    // list's RTV descriptor can never be overwritten.
    auto rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += static_cast<SIZE_T>(slot) * m_rtvStride;
    m_d3d12Device->CreateRenderTargetView(bb, nullptr, rtv);

    // 游戏画面副本和 PQ 合成都要在界面绘制之前读取原始后台缓冲。
    // Capture the original back buffer before drawing any UI, including on prepared frames.
    // 本帧副本应有的格式与记录器的图层目标同口径（HDR PQ 下 BGRA8，否则后台缓冲格式）；格式不一致说明
    // 录制与提交之间色彩模式切换了，本帧不拷贝也不交视图，图层按既有降级口径处理，下一帧记录时重建。
    // The format this frame's copy should have follows the recorder's layer-target rule (BGRA8 under HDR PQ,
    // back-buffer format otherwise); a mismatch means the color mode switched between record and submit, so no
    // copy is taken and no view is handed over this frame — the layer takes the existing degrade path and the
    // next record rebuilds the copy.
    const DXGI_FORMAT wantedCopyFormat = hdrPq ? DXGI_FORMAT_B8G8R8A8_UNORM : m_format;
    // 拷贝决策在提交时刻按“正要提交的批次”作出：批次自己声明了 include_game_frame（或采样 @background）
    // 就当场确保副本并拷贝，不再只依赖录制线程提前一帧声明的需求缓存（m_gameFrameDemand）。
    // 帧生成（post-FG）下录制在应用链呈现线程、提交流在原生链呈现线程，两条呈现流之间的“提前一帧”
    // 握手会因录制被跳过（try_to_lock失败、重绑清空需求、保留批次补提交）而失效，导致底图时有时无、
    // 剧烈闪烁；改为提交时刻决策后，拷贝与消费者（同一个批次里的图层）严格同帧配对。
    // 与 SubmitNativeHud（第 ~1704 行）已有的即时决策模式一致。
    // The copy decision is made at submit time from the batch being submitted: when the batch itself
    // declares include_game_frame (or samples @background) the copy is ensured and taken on the spot,
    // instead of relying solely on the demand cache declared one frame ahead on the recording thread
    // (m_gameFrameDemand). Under frame generation (post-FG) recording runs on the app-chain present
    // thread while submission runs on the native-chain present thread, and the one-frame-ahead handshake
    // between the two present streams breaks whenever a record is skipped (try_to_lock failure, rebind
    // wiping the demand, retained-batch submits), so the backdrop flickers in and out; deciding at submit
    // time pairs the copy strictly with its consumer (the layers in the same batch), same frame.
    // Matches the on-the-spot decision SubmitNativeHud already makes (~line 1704).
    // 拷贝恢复为最直接的口径：批次声明需求（或上一帧需求缓存）就每次提交都拷，模糊也逐帧直接执行。
    // 唯一保留的保护是下面的“失手保底”——拷贝取不到时用上一份有效副本，见视图交接处。
    // The copy is back to the most direct rule: whenever the batch declares the demand (or the previous
    // frame's demand cache is set), every submit copies, and the blur runs directly every frame. The only
    // retained protection is the fail-safe below — reuse the last valid copy when acquisition fails; see the
    // view handover.
    const bool wantsGameFrameCopy = isPreFg
        ? nativeBatch.GameFrameRequested()
        : (m_copyGameFrame || nativeBatch.GameFrameRequested());
    const bool capture = wantsGameFrameCopy && EnsureGameFrameTexture() && m_gameFrameSource.d3d12 &&
        m_gameFrameSource.format == wantedCopyFormat;
    // 副本格式与后台缓冲不同（HDR PQ + R10G10B10A2）时不能 CopyResource，采集改用转换 pass。
    // When the copy format differs from the back buffer (HDR PQ + R10G10B10A2) CopyResource cannot be used;
    // the capture goes through the conversion pass instead.
    const bool convertCapture = capture && wantedCopyFormat != m_format;
    if (capture || hdrPq) {
        barrier(bb, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
        if (hdrPq) {
            // 场景拷贝提前到游戏帧处理之前：转换 pass 与最终合成都从场景纹理采样。
            // The scene copy moves ahead of the game-frame handling: both the conversion pass and the final
            // composite sample the scene texture.
            barrier(m_sceneTex, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
            list->CopyResource(m_sceneTex, bb);
            barrier(m_sceneTex, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
        if (capture) {
            auto* frame = m_gameFrameSource.d3d12;
            if (!convertCapture) {
                barrier(frame, m_gameFrameSource.d3d12State, D3D12_RESOURCE_STATE_COPY_DEST);
                list->CopyResource(frame, bb);
                // 拷完回到 GENERIC_READ 常驻状态：层目标铺底直接拿它当拷贝源，无需再迁移。
                // Back to the GENERIC_READ resting state after the copy: layer-target seeding takes it directly
                // as a copy source with no further transition.
                barrier(frame, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_GENERIC_READ);
                m_gameFrameSource.d3d12State = D3D12_RESOURCE_STATE_GENERIC_READ;
            } else {
                // 转换 pass：全屏三角形把场景纹理（PQ）转成 sRGB 写进 BGRA8 副本，根签名、描述符堆与根常量
                // 复用合成通道的；副本随后回到 GENERIC_READ 常驻状态，层目标铺底照旧拿它当拷贝源。
                // Conversion pass: a fullscreen triangle turns the scene texture (PQ) into sRGB in the BGRA8
                // copy, reusing the composite root signature, descriptor heap and root constants; the copy then
                // returns to the GENERIC_READ resting state and layer-target seeding still takes it as a copy
                // source.
                barrier(frame, m_gameFrameSource.d3d12State, D3D12_RESOURCE_STATE_RENDER_TARGET);
                auto frameRtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
                frameRtv.ptr += static_cast<SIZE_T>(kMaxBackBuffers + 1) * m_rtvStride;
                const D3D12_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f };
                const D3D12_RECT scissor{ 0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height) };
                // 根常量 b0：mode（颜色模式）、white（SDR 白亮度 nits，转换 pass 据此做亮度逆映射）、
                // studio（是否 limited range）、pad
                // Root constants b0: mode (color mode), white (SDR white level in nits, used by the conversion
                // pass for the inverse brightness mapping), studio (limited-range flag), pad
                const float consts[4]{ static_cast<float>(mode), m_sdrWhiteNits, m_studioRange, 0.0f };
                ID3D12DescriptorHeap* heaps[] = { m_srvHeap };
                list->SetDescriptorHeaps(1, heaps);
                list->SetGraphicsRootSignature(m_rootSig);
                list->SetPipelineState(m_psoGameFrameConvert);
                D3D12_GPU_DESCRIPTOR_HANDLE gpu0 = m_srvHeap->GetGPUDescriptorHandleForHeapStart();
                D3D12_GPU_DESCRIPTOR_HANDLE gpu1 = gpu0;
                gpu1.ptr += m_srvStride;
                list->SetGraphicsRootDescriptorTable(0, gpu0);
                list->SetGraphicsRootDescriptorTable(1, gpu1);
                list->SetGraphicsRoot32BitConstants(2, 4, consts, 0);
                list->RSSetViewports(1, &vp);
                list->RSSetScissorRects(1, &scissor);
                list->OMSetRenderTargets(1, &frameRtv, FALSE, nullptr);
                list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                // 无顶点缓冲的全屏三角形（3 个顶点由 VS 的 SV_VertexID 生成）
                // Fullscreen triangle without a vertex buffer (the 3 vertices are generated from SV_VertexID in the VS)
                list->DrawInstanced(3, 1, 0, 0);
                barrier(frame, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_GENERIC_READ);
                m_gameFrameSource.d3d12State = D3D12_RESOURCE_STATE_GENERIC_READ;
            }
        }
        barrier(bb, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    } else {
        barrier(bb, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    }

    auto target = rtv;
    if (hdrPq) {
        target = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
        target.ptr += static_cast<SIZE_T>(kMaxBackBuffers) * m_rtvStride;
        barrier(m_overlayTex, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
    const bool hasInstances = !nativeBatch.Instances().empty();
    if (hdrPq || clearTarget) {
        constexpr float transparent[4]{};
        list->ClearRenderTargetView(target, transparent, 0, nullptr);
    }
    const float white = mode == 1 ? m_sdrWhiteNits.load() : 0.f;
    // 游戏帧底图视图（唯一保留的新行为——获取失败的保底）：本次拷下副本照常交给记录器；本次没拷下时，
    // 只要宿主纹理里还留着尺寸、格式都匹配的上一份有效副本，也照常交给记录器——图层继续铺上一份底图，
    // 而不是按既有口径降级成无底图，获取失败因此不再闪烁。副本常驻 GENERIC_READ，记录器直接当拷贝源，
    // 状态跟踪不需要跨对象同步。
    // Game-frame backdrop view (the only retained new behavior — fail-safe on acquisition failure): a copy
    // taken this submit is handed over as usual; when this submit captured nothing, a previous copy still
    // held in the host texture with matching size and format is handed over instead — the layer keeps seeding
    // the last valid backdrop rather than degrading to no backdrop, so an acquisition failure no longer
    // flickers. The copy rests in GENERIC_READ and the recorder uses it directly as a copy source, with no
    // cross-object state sync.
    const bool lastCopyUsable = m_gameFrameSource.Ready() && m_gameFrameSource.width == m_width &&
        m_gameFrameSource.height == m_height && m_gameFrameSource.format == wantedCopyFormat;
    rendering::GameFrameView gameFrame;
    if (wantsGameFrameCopy && (capture || lastCopyUsable)) {
        gameFrame.d3d12 = m_gameFrameSource.d3d12;
        gameFrame.format = m_gameFrameSource.format;
        gameFrame.width = m_gameFrameSource.width;
        gameFrame.height = m_gameFrameSource.height;
    }
    if (!draw->Record(list, static_cast<unsigned>(slot), target, m_width, m_height, nativeBatch, white,
                      gameFrame)) {
        list->Close();
        m_discardedRecording = true;
        return false;
    }
    if (hdrPq) {
        barrier(m_overlayTex, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        const D3D12_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f };
        const D3D12_RECT scissor{ 0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height) };
        // 根常量 b0：mode（颜色模式）、white（SDR 白亮度 nits）、studio（是否 limited range）、pad
        // Root constants b0: mode (color mode), white (SDR white level in nits), studio (limited-range flag), pad
        const float consts[4]{ static_cast<float>(mode), m_sdrWhiteNits, m_studioRange, 0.0f };

        ID3D12DescriptorHeap* heaps[] = { m_srvHeap };
        list->SetDescriptorHeaps(1, heaps);
        list->SetGraphicsRootSignature(m_rootSig);
        list->SetPipelineState(m_psoOverwrite);
        D3D12_GPU_DESCRIPTOR_HANDLE gpu0 = m_srvHeap->GetGPUDescriptorHandleForHeapStart();
        D3D12_GPU_DESCRIPTOR_HANDLE gpu1 = gpu0;
        gpu1.ptr += m_srvStride;
        list->SetGraphicsRootDescriptorTable(0, gpu0);
        list->SetGraphicsRootDescriptorTable(1, gpu1);
        list->SetGraphicsRoot32BitConstants(2, 4, consts, 0);
        list->RSSetViewports(1, &vp);
        list->RSSetScissorRects(1, &scissor);
        list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        // 无顶点缓冲的全屏三角形（3 个实例化顶点由 VS 的 SV_VertexID 生成）
        // Fullscreen triangle without a vertex buffer (the 3 vertices are generated from SV_VertexID in the VS)
        list->DrawInstanced(3, 1, 0, 0);
    }
    barrier(bb, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    if (FAILED(list->Close())) {
        m_gpuSubmitFailed.store(true, std::memory_order_release);
        return false;
    }

    // 回调可引起新的呈现。执行过回调的批次不能在另一条链上重放。
    // A callback can advance presentation. Never replay it on the other chain.
    if (isPreFg) {
        if (!present.Current("pre_callback")) {
            m_discardedRecording = true;
            return false;
        }
        if (ModRegistry::Instance().HasPresentLayers()) {
            preFgRecording->m_overlayBatchPending = false;
            DispatchPreFgPresent(swapChain, activeQueue);
        }
    }
    ID3D12CommandList* lists[] = { list };
    if (!present.Current("execute")) {
        m_discardedRecording = true;
        return false;
    }
    activeQueue->ExecuteCommandLists(1, lists);
    if (!isPreFg) {
        ++m_audit.frames;
        if (hasInstances) ++m_audit.drawnFrames; else ++m_audit.emptyFrames;
        if (clearTarget && !hasInstances) ++m_audit.clearedWithoutInstances;
    }
    if (queueChanged) {
        activeQueue->AddRef();
        SafeRelease(&m_lastSubmitQueue);
        m_lastSubmitQueue = activeQueue;
    }

    // 已提交的命令必须记录可验证的回收时机。
    // Submitted commands must record a verifiable retirement point.
    const UINT64 val = ++m_nextFenceValue;
    const HRESULT completionSignal = activeQueue->Signal(m_fence, val);
    m_completionSignalPending = FAILED(completionSignal);
    m_slotFenceValues[slot] = val;
    m_nextSlot = (slot + 1) % kFrameSlots;
    if (m_completionSignalPending) {
        m_gpuSubmitFailed.store(true, std::memory_order_release);
        LogError("D3D12 overlay signal failed: completion=0x%08X slot=%zu reason=0x%08X",
                 static_cast<unsigned>(completionSignal), slot,
                 static_cast<unsigned>(m_d3d12Device->GetDeviceRemovedReason()));
        return false;
    }

    const HRESULT reason = m_d3d12Device->GetDeviceRemovedReason();
    if (FAILED(reason)) {
        m_gpuSubmitFailed.store(true, std::memory_order_release);
        LogError("D3D12 device removed after submit; reason=0x%08X; source=%s; index=%u; revision=%llu",
                 static_cast<unsigned>(reason), present.Source(), bbIndex,
                 static_cast<unsigned long long>(present.revision));
        return false;
    }
    const unsigned targetBit = 1u << ((present.native ? 1 : 0) | (present.perBuffer ? 2 : 0) | (isPreFg ? 4 : 0));
    if (hasInstances && !(m_loggedTargets & targetBit)) {
        m_loggedTargets |= targetBit;
        LogInfo("present_first_draw=1; chain=%s; source=%s; revision=%llu; index=%u; pre_fg=%d",
                present.native ? "inner" : "app", present.Source(),
                static_cast<unsigned long long>(present.revision), bbIndex, isPreFg ? 1 : 0);
    }
    PollGameFrameBrightness();
    return true;
}

// 提交 D3D11 原生绘制或 GPU 纹理合成，兼容 HDR
// Submit D3D11 native drawing or GPU texture compositing with HDR support
bool PresentBackend::SubmitD3D11(IDXGISwapChain* swapChain, const rendering::GpuDrawBatch& nativeBatch) {
    if (!swapChain || !m_d3d11Device || !m_d3d11Ctx || !m_d3d11DrawCtx || !m_d3d11OverlayTex) return false;
    if (m_gpuSubmitFailed.load(std::memory_order_acquire)) return false;

    // 每帧获取当前后台缓冲与 RTV，绘制后解绑并释放，不跨帧持有交换链缓冲引用。
    // 多缓冲翻转链必须绘制当前索引的缓冲，不能无条件取 0 号缓冲（取不到 IDXGISwapChain3 时回退 0 号，保持旧行为）。
    // Acquire the current back buffer and RTV per frame, unbind and release them after drawing; no swap-chain buffer reference
    // is held across frames. A multi-buffer flip chain must draw the buffer at the current index, not unconditionally buffer 0
    // (falls back to buffer 0 when IDXGISwapChain3 is unavailable, keeping the old behavior).
    UINT bufferIndex = 0;
    {
        IDXGISwapChain3* chain3 = nullptr;
        if (SUCCEEDED(swapChain->QueryInterface(__uuidof(IDXGISwapChain3), reinterpret_cast<void**>(&chain3))) && chain3) {
            bufferIndex = chain3->GetCurrentBackBufferIndex();
            chain3->Release();
        }
    }
    ID3D11Texture2D* bb = nullptr;
    if (FAILED(swapChain->GetBuffer(bufferIndex, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb))) || !bb) return false;
    ID3D11RenderTargetView* rtv = nullptr;
    if (FAILED(m_d3d11Device->CreateRenderTargetView(bb, nullptr, &rtv)) || !rtv) {
        bb->Release();
        return false;
    }

    // 每个退出路径均恢复单线程设备的游戏状态；正常设备由命令列表恢复。
    // Restore single-threaded game state on every exit path; ordinary devices restore it through command-list execution.
    struct RestoreContext {
        ID3D11DeviceContext1* context;
        ID3DDeviceContextState* previous = nullptr;
        ~RestoreContext() {
            if (context) context->SwapDeviceContextState(previous, nullptr);
            SafeRelease(&previous);
        }
    } restore{m_d3d11StateCtx};
    if (m_d3d11StateCtx) m_d3d11StateCtx->SwapDeviceContextState(m_d3d11PrivateState, &restore.previous);

    const int mode = GetColorMode();
    const bool hdrPq = mode == 2;
    // 副本格式口径与 D3D12 同（见 SubmitD3D12 注释）：HDR PQ 下 BGRA8，否则后台缓冲格式；录制与提交之间
    // 色彩模式切换导致格式不一致时本帧不拷贝也不交视图，图层按既有降级口径处理。
    // The copy format rule matches D3D12 (see the SubmitD3D12 comment): BGRA8 under HDR PQ, back-buffer format
    // otherwise; a format mismatch from a color-mode switch between record and submit skips the copy and the
    // view handover this frame, and the layer takes the existing degrade path.
    const DXGI_FORMAT wantedCopyFormat = hdrPq ? DXGI_FORMAT_B8G8R8A8_UNORM : m_format;
    // 与 D3D12 同口径：提交时刻按正要提交的批次自身的需求即时决策（见 SubmitD3D12 注释），
    // 不再只依赖录制线程提前一帧声明的需求缓存，帧生成下录制与提交分属两条呈现流时也不会丢拷贝。
    // Same rule as D3D12: the decision is made at submit time from the batch being submitted (see the
    // SubmitD3D12 comment), not solely from the demand cache declared one frame ahead on the recording
    // thread, so no copy is lost when recording and submission belong to two present streams under
    // frame generation.
    // 与 D3D12 同口径：需求声明就每次提交都拷（见 SubmitD3D12 注释），模糊逐帧直接执行；唯一的保护是
    // 下面视图交接处的“失手保底”。
    // Same rule as D3D12: whenever the demand is declared, every submit copies (see the SubmitD3D12 comment)
    // and the blur runs directly every frame; the only protection is the fail-safe at the view handover below.
    const bool wantsGameFrameCopy = m_copyGameFrame || nativeBatch.GameFrameRequested();
    const bool capture = wantsGameFrameCopy && EnsureGameFrameTexture() && m_gameFrameTexture11 &&
        m_gameFrameSource.format == wantedCopyFormat;
    const bool convertCapture = capture && wantedCopyFormat != m_format;
    if (hdrPq) {
        // 场景拷贝提前到 Record 之前：转换 pass 与最终合成都从场景纹理采样（原位置在 Record 之后）。
        // The scene copy moves ahead of Record: both the conversion pass and the final composite sample the
        // scene texture (it used to sit after Record).
        m_d3d11DrawCtx->CopyResource(m_d3d11SceneTex, bb);
    }
    if (capture) {
        if (!convertCapture) {
            m_d3d11DrawCtx->CopyResource(m_gameFrameTexture11, bb);
        } else {
            // 转换 pass：全屏三角形把场景纹理（PQ）转成 sRGB 写进 BGRA8 副本，复用合成通道的全屏三角形 VS、
            // 常量缓冲、混合/光栅/采样器状态；场景 SRV 绑在槽 1，与着色器的 t1 声明对应。
            // Conversion pass: a fullscreen triangle turns the scene texture (PQ) into sRGB in the BGRA8 copy,
            // reusing the composite pass's fullscreen-triangle VS, constant buffer and blend/raster/sampler
            // states; the scene SRV is bound to slot 1, matching the shader's t1 declaration.
            const float consts[4]{ static_cast<float>(mode), m_sdrWhiteNits, m_studioRange, 0.0f };
            m_d3d11DrawCtx->UpdateSubresource(m_d3d11Cb, 0, nullptr, consts, 0, 0);
            const D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f };
            const float bf[4]{ 0, 0, 0, 0 };
            ID3D11ShaderResourceView* srvs[2]{ nullptr, m_d3d11SceneSrv };
            m_d3d11DrawCtx->OMSetRenderTargets(1, &m_gameFrameRtv11, nullptr);
            m_d3d11DrawCtx->OMSetBlendState(m_d3d11Overwrite, bf, 0xffffffffu);
            m_d3d11DrawCtx->RSSetState(m_d3d11Raster);
            m_d3d11DrawCtx->RSSetViewports(1, &vp);
            m_d3d11DrawCtx->IASetInputLayout(nullptr);
            m_d3d11DrawCtx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            m_d3d11DrawCtx->VSSetShader(m_d3d11Vs, nullptr, 0);
            m_d3d11DrawCtx->PSSetShader(m_d3d11GameFramePs, nullptr, 0);
            m_d3d11DrawCtx->PSSetConstantBuffers(0, 1, &m_d3d11Cb);
            m_d3d11DrawCtx->PSSetShaderResources(0, 2, srvs);
            m_d3d11DrawCtx->Draw(3, 0);
            // 绘制后解绑 SRV 与 RTV，避免后续 Record 的拷贝与绘制带着这些绑定冲突。
            // Unbind the SRVs and the RTV after drawing so Record's copies and draws do not inherit conflicting bindings.
            ID3D11ShaderResourceView* nullSrvs[2]{ nullptr, nullptr };
            m_d3d11DrawCtx->PSSetShaderResources(0, 2, nullSrvs);
            m_d3d11DrawCtx->OMSetRenderTargets(0, nullptr, nullptr);
        }
    }
    ++m_audit.frames;
    if (!nativeBatch.Instances().empty()) ++m_audit.drawnFrames; else ++m_audit.emptyFrames;
    auto* target = hdrPq ? m_d3d11OverlayRtv : rtv;
    if (hdrPq) {
        constexpr float transparent[4]{};
        m_d3d11DrawCtx->ClearRenderTargetView(target, transparent);
    }
    const float white = mode == 1 ? m_sdrWhiteNits.load() : 0.f;
    // 游戏帧底图视图：与 D3D12 同款“失手保底”（见 SubmitD3D12 处注释）——本次没拷下副本时，只要还留着
    // 尺寸格式匹配的上一份有效副本就照常交给记录器，获取失败不降级、不闪烁。
    // Game-frame backdrop view: same fail-safe as D3D12 (see the SubmitD3D12 comment) — when this submit
    // captured nothing, a previous copy with matching size and format is still handed over, so an acquisition
    // failure neither degrades nor flickers.
    const bool lastCopyUsable = m_gameFrameSource.Ready() && m_gameFrameSource.width == m_width &&
        m_gameFrameSource.height == m_height && m_gameFrameSource.format == wantedCopyFormat;
    rendering::GameFrameView gameFrame;
    if (wantsGameFrameCopy && (capture || lastCopyUsable) && m_gameFrameTexture11) {
        gameFrame.d3d11 = m_gameFrameTexture11;
        gameFrame.format = m_gameFrameSource.format;
        gameFrame.width = m_gameFrameSource.width;
        gameFrame.height = m_gameFrameSource.height;
    }
    if (!m_nativeDraw11.Record(m_d3d11DrawCtx, target, m_width, m_height, nativeBatch, white, gameFrame)) {
        rtv->Release();
        bb->Release();
        return false;
    }
    if (hdrPq) {
        m_d3d11DrawCtx->OMSetRenderTargets(0, nullptr, nullptr);
        // 场景拷贝已提前到 Record 之前（转换 pass 与本通道都从场景纹理采样），这里不再重复拷贝。
        // The scene copy already moved ahead of Record (both the conversion pass and this pass sample the scene
        // texture), so it is not repeated here.
        const float consts[4]{ static_cast<float>(mode), m_sdrWhiteNits, m_studioRange, 0.0f };
        m_d3d11DrawCtx->UpdateSubresource(m_d3d11Cb, 0, nullptr, consts, 0, 0);
        const D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f };
        const float bf[4]{ 0, 0, 0, 0 };
        m_d3d11DrawCtx->OMSetRenderTargets(1, &rtv, nullptr);
        m_d3d11DrawCtx->OMSetBlendState(m_d3d11Overwrite, bf, 0xffffffffu);
        m_d3d11DrawCtx->RSSetState(m_d3d11Raster);
        m_d3d11DrawCtx->RSSetViewports(1, &vp);
        m_d3d11DrawCtx->IASetInputLayout(nullptr);
        m_d3d11DrawCtx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        m_d3d11DrawCtx->VSSetShader(m_d3d11Vs, nullptr, 0);
        m_d3d11DrawCtx->PSSetShader(m_d3d11Ps, nullptr, 0);
        m_d3d11DrawCtx->PSSetConstantBuffers(0, 1, &m_d3d11Cb);
        ID3D11ShaderResourceView* srvs[2]{ m_d3d11OverlaySrv, m_d3d11SceneSrv };
        m_d3d11DrawCtx->PSSetShaderResources(0, 2, srvs);
        m_d3d11DrawCtx->PSSetSamplers(0, 1, &m_d3d11Sampler);
        // 全屏三角形（3 顶点，无输入布局，顶点位置由 VS 的 SV_VertexID 生成）
        // Fullscreen triangle (3 vertices, no input layout; positions generated from SV_VertexID in the VS)
        m_d3d11DrawCtx->Draw(3, 0);
        // 绘制完成后解绑 SRV，避免后续渲染阶段仍引用这些纹理造成状态冲突
        // Unbind the SRVs after drawing so later stages don't keep referencing these textures
        ID3D11ShaderResourceView* nullSrvs[2]{ nullptr, nullptr };
        m_d3d11DrawCtx->PSSetShaderResources(0, 2, nullSrvs);
    }
    // 解绑 RTV，避免立即上下文继续间接引用后台缓冲
    // Unbind the RTV so the immediate context no longer references the back buffer indirectly
    m_d3d11DrawCtx->OMSetRenderTargets(0, nullptr, nullptr);
    HRESULT recorded = S_OK;
    if (!m_d3d11StateCtx) {
        ID3D11CommandList* commands = nullptr;
        recorded = m_d3d11DrawCtx->FinishCommandList(FALSE, &commands);
        if (SUCCEEDED(recorded) && commands) m_d3d11Ctx->ExecuteCommandList(commands, TRUE);
        SafeRelease(&commands);
    }
    rtv->Release();
    bb->Release();
    PollGameFrameBrightness();
    return SUCCEEDED(recorded);
}

// 交换链当前描述是否仍与绑定时一致（尺寸与格式；缓冲数不参与，因为帧生成的原生链与应用链缓冲数本就不同）
// Whether the swap chain's current desc still matches the bound state (size and format; buffer count is excluded because the frame-generation native chain and the app chain differ there by design)
bool PresentBackend::SwapChainMatchesBinding(IDXGISwapChain* swapChain) const {
    DXGI_SWAP_CHAIN_DESC desc{};
    if (!swapChain || FAILED(swapChain->GetDesc(&desc))) return false;
    return desc.BufferDesc.Width == m_width && desc.BufferDesc.Height == m_height &&
        desc.BufferDesc.Format == m_format;
}

// 该交换链能否直接沿用当前绑定，不触发重绑
// Whether this swap chain can reuse the current binding without a rebind
bool PresentBackend::CanSubmitOn(IDXGISwapChain* swapChain) const {
    if (!m_bound || !swapChain) return false;
    if (!SwapChainMatchesBinding(swapChain)) return false;
    // 同一条链直接复用；换成另一条链（帧生成原生链）时按当前后端核对设备身份，避免持有链 A 的设备却为链 B 创建 RTV。
    // Reuse straight away for the same chain; when another chain (the frame-generation native one) is used, verify the device
    // identity for the active backend, so a device bound to chain A never creates RTVs for chain B.
    if (CanonicalComIdentityToken(swapChain) == m_boundChainIdentity) return true;
    if (m_isD3D12) {
        ID3D12Device* device = nullptr;
        if (FAILED(swapChain->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(&device))) || !device)
            return false;
        const bool sameDevice = m_d3d12Device && SameCanonicalComIdentity(device, m_d3d12Device);
        device->Release();
        return sameDevice;
    }
    ID3D11Device* device = nullptr;
    if (FAILED(swapChain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&device))) || !device)
        return false;
    const bool sameDevice = m_d3d11Device && SameCanonicalComIdentity(device, m_d3d11Device);
    device->Release();
    return sameDevice;
}

// 帧生成前直绘仅在 D3D12 绑定有效、未发生 GPU 提交故障且设备、尺寸与格式全部匹配时启用。
// Pre-FG direct submission is allowed only while D3D12 is bound and healthy with matching device, size and format.
bool PresentBackend::CanSubmitPreFgOn(IDXGISwapChain* swapChain) const {
    if (!m_bound || !m_isD3D12 || !m_d3d12Device || !swapChain) return false;
    if (m_gpuSubmitFailed.load(std::memory_order_acquire)) return false;
    return CanSubmitOn(swapChain);
}

// 首次录制叠加层时初始化渲染器门面与原生绘制对象；绘制对象随重绑重建，因此只做一次尝试
// Initialize the renderer facade and the native draw objects on the first overlay record; a rebind rebuilds
// the draw objects, so exactly one attempt is made per binding
bool PresentBackend::EnsureOverlayPipeline(HMODULE selfModule) {
    const bool drawReady = [this] {
        return m_isD3D12 ? (m_nativeDraw12.Ready() || m_hdrDraw12.Ready()) : m_nativeDraw11.Ready();
    }();
    if (drawReady) {
        m_overlayPipelineWarned = false;
        return true;
    }
    // 渲染器门面每次绑定只初始化一次；绘制目标改为逐帧传入，不再持有 Direct2D 目标与 DirectWrite 工厂。
    // The renderer facade is initialized once per binding; the drawing target now arrives per frame instead of
    // being a Direct2D target plus DirectWrite factory owned by the backend.
    // 初始化返回值纳入就绪判定：失败不置尝试标志，下一帧重试，避免一次瞬时失败让叠加层在本次绑定内永久消失。
    // The init result feeds the ready check: a failure leaves the attempted flag clear so the next frame retries, instead of
    // one transient failure keeping the overlay off for the whole binding.
    bool facadeReady = m_overlayPipelineAttempted;
    if (!facadeReady) {
        facadeReady = OverlayRenderer::Instance().Initialize(selfModule);
        m_overlayPipelineAttempted = facadeReady;
    }
    // 初始化失败不锁定：下一帧继续重试。
    // 否则一次瞬时失败（刚重定、刚恢复窗口那一帧最容易发生）会让叠加层一直消失到下一次重绑。
    // A failed initialization is not latched: the next frame retries. Otherwise one transient failure (most likely
    // on the frame right after a rebind or a window restore) would keep the overlay off screen until the next rebind.
    const bool ready = facadeReady &&
        (m_isD3D12 ? EnsureDraw12(GetColorMode() == 2) != nullptr
                   : m_nativeDraw11.Initialize(m_d3d11Device));
    if (!ready) {
        if (!m_overlayPipelineWarned) {
            m_overlayPipelineWarned = true;
            LogWarn("Native overlay drawing unavailable (D3D%d); retrying next frame", m_isD3D12 ? 12 : 11);
        }
        return false;
    }
    m_overlayPipelineWarned = false;
    LogInfo("Native overlay drawing ready (D3D%d)", m_isD3D12 ? 12 : 11);
    return true;
}

// 仅把叠加层录制进 GPU 批次，不提交到交换链后缓冲（用于帧生成后置合成：游戏线程画 UI，呈现线程合成真实帧与插帧）
// Record only the overlay into a GPU batch without submitting to a swap-chain back buffer (for post-FG compositing:
// the game thread draws the UI and the present thread composites it onto real and generated frames)
PresentBackend::FrameResult PresentBackend::RenderOverlayOnly(
    HMODULE selfModule, const PresentRenderCallback& renderCb) {
    FrameResult res{};
    if (!m_bound || !renderCb || m_width == 0 || m_height == 0 || IsGpuSubmitFailed()) return res;

    m_copyGameFrame = false;

    // 字体按游戏字体策略取当前语言的回退栈，第一个字面用于度量；
    // 缓存按共享所有权返回，本帧持有它，语言切换也不会在录制中途释放。
    // Fonts follow the game font policy: the fallback stack of the active language, whose first face measures text.
    // The cache hands the stack out with shared ownership; this frame holds it, so a language switch cannot release it
    // halfway through recording.
    const std::shared_ptr<rendering::FontStack> fonts =
        cmm::FontStackCache::Instance().Get(cmm::I18nManager::Instance().GetActiveLanguage());
    if (!fonts || fonts->Size() == 0) return res;
    if (!EnsureOverlayPipeline(selfModule)) return res;
#ifdef CMM_UNIT_TESTS
    // 仅测试：注入一次“回调之前的录制失败”，用来验证上一帧内容保底。
    // Test only: inject one pre-callback record failure to verify the retained-content fallback.
    if (m_testRecordFailure) {
        m_testRecordFailure = false;
        return res;
    }
#endif

    // 只有到这里本帧才一定会重新录制，因此到这一刻才作废上一帧的批次：
    // 字体栈尚未就绪或绘制对象初始化失败时保留上一帧内容，呈现线程照旧提交它，
    // 屏幕保住叠加层而不是整帧丢失（菜单关闭时回调仍会执行，批次按本帧内容重新录制）。
    // Only from here is this frame certain to record, so only now is the previous frame's batch retired: while the
    // font stack is not ready or the draw objects fail to initialize, the previous content is kept and the present
    // thread still submits it, so the overlay stays on screen instead of vanishing for the frame (when the menu
    // closes the callback still runs and re-records the batch for this frame).
    m_overlayBatchPending = false;

    // 游戏画面副本：上一帧解析器声明的需求决定本帧是否拷贝，决策不扫描层表、也不给本帧增加延迟；
    // 副本在提交时先于菜单绘制录制，因此它就是本帧内容（拷完再画，没有延迟，也绝不回读 CPU）。
    // 声明读过即清空，解析器在本帧重新声明，因此没有需求时下一帧自然不再拷贝、也不再创建纹理。
    // The game-frame copy: the previous frame's declared demand decides this frame's copy, so the decision never
    // walks the layer table and adds no latency. It is recorded at submit time ahead of the menu draw, so it is
    // this frame's content (copied first, then drawn, with no latency and never a CPU readback). The declaration is
    // cleared when read and re-armed by the resolver during this frame, so the copy and the texture creation stop
    // by themselves once nothing asks for them.
    m_copyGameFrame = m_gameFrameDemand && EnsureGameFrameTexture();
    m_gameFrameDemand = false;

    // Begin 清空上一帧的实例并复位图集游标（字形与界面图集常驻），所以每帧都是全新录制，不会有残留实例
    // Begin clears the previous frame's instances and rewinds the atlas cursors (glyph and UI atlases stay
    // resident), so every frame records from scratch and no stale instance survives
    m_overlayBatch.Begin(fonts->Font(0));
    m_overlayBatch.SetFonts(fonts.get());
    const float width = static_cast<float>(m_width);
    const float height = static_cast<float>(m_height);
    m_overlaySurface.Attach(&m_overlayBatch, fonts.get(), m_width, m_height);
    res.keepOpen = renderCb(&m_overlaySurface, width, height);
    m_overlaySurface.Detach();

    // 批次溢出即失败：宁可放弃整帧叠加层，也不画出缺口的界面；错误进日志，不做静默丢弃
    // A rejected batch is a failure: the whole overlay frame is dropped rather than drawing a truncated UI, and the
    // failure is logged instead of being silently dropped
    // 录制目标无法像 Direct2D 目标那样"丢失"，因此 recreateTarget 不再由本函数置位。
    // The recording target cannot be "lost" the way a Direct2D target could, so recreateTarget is never set here.
    if (!m_overlayBatch.AcceptedAll()) {
        LogError("Overlay GPU batch rejected (instances=%zu); overlay frame dropped",
                 m_overlayBatch.Instances().size());
        return res;
    }
    if (!res.keepOpen) return res;

    // 图层需求声明：本帧录进批次的图层只要还有声明 include_game_frame 的，就为下一帧声明游戏帧副本需求。
    // 需求缓存在本帧开头的决策处读过即清空，因此没有需求的帧自然不再拷贝、也不再创建纹理；声明在这次
    // 决策之后到达，只影响下一帧，决策本身不扫描层表。
    // Layer-demand declaration: if any layer recorded into this frame's batch still declares
    // include_game_frame, declare the game-frame copy demand for the next frame. The demand cache is cleared
    // when read at this frame's opening decision, so frames without demand stop copying and stop creating the
    // texture by themselves; the declaration arrives after the decision and only affects the next frame, and
    // the decision itself never walks the layer table.
    DeclareGameFrameDemand(m_overlayBatch.GameFrameRequested() ||
                           m_autoOpacityDemand.load(std::memory_order_acquire));

    // 批次交给呈现线程提交；置位后同一帧的每次底层呈现都会复用它，下一帧的录制一开头就把它作废
    // The batch is handed to the present thread; once set, every underlying present of this frame reuses it, and the
    // next frame's record retires it right at the start
    m_overlayBatchPending = true;
    res.submitted = true;
    return res;
}

// 独立队列使用独立的帧槽、纹理和完成标记。重建前必须确认旧提交已结束。
// A separate queue owns its slots, textures and fence. Retire its previous work before rebinding.
bool PresentBackend::PreparePreFg(IDXGISwapChain* chain, ID3D12CommandQueue* queue, DXGI_COLOR_SPACE_TYPE color) {
    if (m_role != Role::PreFg || !chain || !queue || !IsSupportedPresentColorSpace(color)) return false;
    if (m_swapChain == chain && CanSubmitPreFgOn(chain) && GetBoundColorSpace() == static_cast<int>(color))
        return true;
    if (!TryReleaseGpuResourcesWithoutWait() || !QueueMatchesSwapChainDevice(chain, queue)) return false;
    queue->AddRef();
    return BindD3D12(chain, queue, color, true);
}

void PresentBackend::DispatchPreFgPresent(IDXGISwapChain* chain, ID3D12CommandQueue* queue) {
    auto& registry = ModRegistry::Instance();
    if (!registry.HasPresentLayers()) return;
    m_preFgPresentUsed = true;
    registry.RenderPresentLayers({sizeof(CrimsonPresentFrame), 0, chain, queue});
}

bool PresentBackend::SubmitPreparedPreFg(const PresentTarget& present, PresentBackend& recording) {
    auto* swapChain = present.chain;
    auto* directQueue = present.queue.Get();
    if (!recording.m_overlayBatchPending || !directQueue || m_swapChain != swapChain ||
        !CanSubmitPreFgOn(swapChain) || !QueueMatchesSwapChainDevice(swapChain, directQueue)) return false;
    if (&recording != this && (!recording.CanSubmitPreFgOn(swapChain) ||
                               recording.GetBoundColorSpace() != GetBoundColorSpace())) return false;

    const auto& batch = recording.m_overlayBatch;
    if (batch.Instances().empty()) {
        if (!present.Current("pre_empty")) return false;
        DispatchPreFgPresent(swapChain, directQueue);
    } else {
        // 已执行命令后，即使围栏通知失败也不能在另一条队列重复绘制。
        // Once commands execute, even a failed fence signal must not cause a second draw.
        const auto previous = m_nextFenceValue;
        if (!SubmitD3D12(present, batch, false, &recording) && m_nextFenceValue == previous)
            return !recording.m_overlayBatchPending;
    }
    recording.m_overlayBatchPending = false;
    return true;
}

PresentBackend::FrameResult PresentBackend::SubmitPreparedOverlay(
    const PresentTarget& present) {
    auto* swapChain = present.chain;
    auto* perFrameQueue = present.queue.Get();
    FrameResult res{};
    if (!m_bound || !m_overlayBatchPending) return res;
    // 不再持有缓冲引用后，未被钩住的 resize 或同地址重建不会失败；描述不一致时请求重绑并跳过本帧
    // Without held buffer references an untracked resize or a recreate at the same address no longer fails; on a desc mismatch request a rebind and skip this frame
    if (!SwapChainMatchesBinding(swapChain)) {
        res.swapChainChanged = true;
        return res;
    }
    if (ModRegistry::Instance().HasPresentLayers()) {
        if (m_isD3D12 && !present.Current("callback")) return res;
        ModRegistry::Instance().RenderPresentLayers({sizeof(CrimsonPresentFrame), 0, swapChain, perFrameQueue});
    }
    // 没有待提交的批次（本帧未录制，或录制失败、菜单已关闭）就什么都不画：叠加层不再有可复用的纹理来源。
    // Nothing is drawn while no batch is pending (this frame recorded nothing, the record failed, or the menu is
    // closed): the overlay has no reusable texture source any more.
    // 空批次没有可见内容，直接跳过命令列表提交。
    // An empty batch has nothing visible, so the command-list submission is skipped.
    if (m_overlayBatch.Instances().empty()) return res;

    // 帧生成的呈现线程行为：为每一张底层图像重新提交同一份批次，真实帧与插帧共用这一次界面绘制。
    // 批次只含本帧 Begin() 之后录制的实例，且未录制/录制失败时 m_overlayBatchPending 为假，
    // 所以第二次提交不可能画到上一帧的残留实例；同一次提交内批次也只录制一遍，不存在重复绘制。
    // Frame-generation present thread behaviour: every underlying image re-submits the same batch, so the real frame
    // and its generated frames share one UI draw. The batch only holds instances recorded after this frame's Begin(),
    // and m_overlayBatchPending stays false when nothing was recorded, so a second submit can never draw a previous
    // frame's instances; one submit records the batch exactly once, so nothing is drawn twice.
    res.submitted = m_isD3D12 ? SubmitD3D12(present, m_overlayBatch)
                             : SubmitD3D11(swapChain, m_overlayBatch);
    return res;
}

bool PresentBackend::SubmitNativeHud(const PresentTarget& present, bool clearTarget) {
    auto* swapChain = present.chain;
    if (!m_bound || !SwapChainMatchesBinding(swapChain)) return false;
    LARGE_INTEGER start{}, frequency{};
    const bool measure = Diagnostics::Instance().Enabled() && QueryPerformanceFrequency(&frequency) &&
                         frequency.QuadPart > 0 && QueryPerformanceCounter(&start);
    auto* font = ui::GetCompactHudFont();
    // 字体尚未就绪时本帧没有可画的内容：如实报告“没有提交”，而不是声称已提交却什么都没画。
    // With no font there is nothing to draw this frame: report "nothing submitted" honestly instead of claiming a
    // submission that drew nothing.
    if (!font && !clearTarget) return false;
    if (!m_nativeHudAttempted) {
        m_nativeHudAttempted = true;
        const bool ready = m_isD3D12 ? EnsureDraw12(GetColorMode() == 2) != nullptr
                                    : m_nativeDraw11.Initialize(m_d3d11Device);
        if (ready) LogInfo("Native D3D%d compact performance overlay ready", m_isD3D12 ? 12 : 11);
    }
    if (!(m_isD3D12 ? (m_nativeDraw12.Ready() || m_hdrDraw12.Ready()) : m_nativeDraw11.Ready())) return false;
    CrimsonModMenuApiV1 api{};
    if (!CrimsonModMenu_GetApi(1, &api, sizeof(api))) return false;
    m_nativeHudBatch.Begin(font);
    if (font) {
        cmm::api::GpuDrawScope scope({&m_nativeHudBatch,
            [](void* target, const CrimsonDrawCommand* commands, uint32_t count) {
                return static_cast<rendering::GpuDrawBatch*>(target)->AppendSubmission(commands, count);
            },
            &m_nativeHudBatch});
        ui::RenderCompactPerformanceOverlay(api, static_cast<float>(m_width), static_cast<float>(m_height), font);
    }
    if (!m_nativeHudBatch.AcceptedAll()) return false;
    if (m_nativeHudBatch.Instances().empty() && !clearTarget) return false;
    // 紧凑 HUD 单独录制提交，不经过 RenderOverlayOnly 的需求缓存：副本决策按本批的图层需求即时作出，
    // 避免上一帧的拷贝决定泄漏进没有消费者的 HUD 帧，也让 HUD 自己声明的底图本帧生效。
    // The compact HUD records and submits on its own, bypassing RenderOverlayOnly's demand cache: the copy
    // decision is made on the spot from this batch's layer demand, so a previous frame's copy decision cannot
    // leak into HUD frames that have no consumer, and a backdrop the HUD itself declares takes effect this
    // very frame.
    m_copyGameFrame = m_nativeHudBatch.GameFrameRequested() && EnsureGameFrameTexture();
    const bool submitted = m_isD3D12 ? SubmitD3D12(present, m_nativeHudBatch, clearTarget)
                                     : SubmitD3D11(swapChain, m_nativeHudBatch);
    if (submitted && measure) {
        LARGE_INTEGER end{};
        if (QueryPerformanceCounter(&end))
            Diagnostics::Instance().RecordOverlayCallback(kHostModId, "host", end.QuadPart - start.QuadPart,
                                                         frequency.QuadPart);
    }
    return submitted;
}

// 渲染一帧并提交：菜单回调录制进 GPU 批次，由 D3D12 或 D3D11 原生绘制一次提交
// Render and submit one frame: the menu callback records into a GPU batch that D3D12 or D3D11 draws natively in one submission
PresentBackend::FrameResult PresentBackend::RenderAndSubmit(
    const PresentTarget& present, HMODULE selfModule, const PresentRenderCallback& renderCb) {
    auto* swapChain = present.chain;
    auto* perFrameQueue = present.queue.Get();
    FrameResult res{};
    if (!m_bound || !renderCb) return res;
    if (!SwapChainMatchesBinding(swapChain)) {
        res.swapChainChanged = true;
        return res;
    }

    if (ModRegistry::Instance().HasPresentLayers()) {
        if (m_isD3D12 && !present.Current("callback")) return res;
        ModRegistry::Instance().RenderPresentLayers({sizeof(CrimsonPresentFrame), 0, swapChain, perFrameQueue});
    }
    if (nativeOnlyFrame) {
        res.keepOpen = true;
        res.submitted = true;
        return res;
    }
    if (nativeHudOnlyFrame && m_colorMode < 1.5f) {
        // 只有紧凑性能叠加层需要绘制：真的画上去了才算已提交，字体未就绪时不谎报。
        // Only the compact performance overlay wants to draw: report submitted only when it really drew, and never
        // claim a submission while the font is not ready.
        res.keepOpen = true;
        res.submitted = SubmitNativeHud(present);
        return res;
    }
    res = RenderOverlayOnly(selfModule, renderCb);
    if (!res.keepOpen || res.recreateTarget) {
        res.submitted = false;
        return res;
    }
    if (!res.submitted) {
        // 本帧没有录制成功，但上一帧的内容还在：照样把它画上去，屏幕保住叠加层而不是整帧消失。
        // 代价：这几帧的界面是冻结的，动画不前进；没有任何可复用内容时才真的丢帧。
        // This frame recorded nothing, but the previous content is still retained: draw it anyway so the screen keeps
        // the overlay instead of losing it. The price is that the UI is frozen on those frames and animations do not
        // advance; only when nothing is retained at all does the frame really go out without the overlay.
        if (!m_overlayBatchPending || m_overlayBatch.Instances().empty()) {
            res.submitted = false;
            return res;
        }
        ++m_audit.retainedFrames;
    }

    res.submitted = m_isD3D12 ? SubmitD3D12(present, m_overlayBatch)
                             : SubmitD3D11(swapChain, m_overlayBatch);
    return res;
}

// cmm::hook 命名空间结束
// End of namespace cmm::hook
}
