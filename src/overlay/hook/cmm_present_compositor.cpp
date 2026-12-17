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
    if (!m_isD3D12 || !m_fence || m_nextFenceValue == 0) return true;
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
    if (m_swapChain && ModRegistry::Instance().HasPresentLayers())
        ModRegistry::Instance().RenderPresentLayers({sizeof(CrimsonPresentFrame), 1, m_swapChain, nullptr});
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
    m_nativeDraw12 = {};
    m_nativeDraw11 = {};
    m_nativeHudAttempted = false;
    m_boundChainIdentity = 0;
    m_boundColorSpace.store(-1, std::memory_order_release);
    // 叠加层批次随绘制对象一起作废：旧实例不得在重绑后再次提交，渲染器门面在下次录制时重新初始化。
    // The overlay batch retires together with the draw objects: stale instances must never be submitted after a
    // rebind, and the renderer facade is initialized again by the next record.
    m_overlaySurface.Detach();
    m_overlayBatchPending = false;
    m_overlayPipelineAttempted = false;
    m_overlayDrawnChain = 0;
    m_overlayDrawnIndex = 0;
    m_overlayDrawnGeneration = 0;
    m_havePresentCount = false;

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
    SafeRelease(&m_psoBlend);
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
    SafeRelease(&m_d3d11OverlayTex);
    SafeRelease(&m_d3d11Sampler);
    SafeRelease(&m_d3d11Raster);
    SafeRelease(&m_d3d11Overwrite);
    SafeRelease(&m_d3d11Blend);
    SafeRelease(&m_d3d11Cb);
    SafeRelease(&m_d3d11Ps);
    SafeRelease(&m_d3d11Vs);
    SafeRelease(&m_d3d11PrivateState);
    SafeRelease(&m_d3d11StateCtx);
    SafeRelease(&m_d3d11DrawCtx);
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

// 预热合成着色器字节码（Direct2D/DirectWrite 工厂已随叠加层链移除）
// Prewarm the composite shader blobs (the Direct2D/DirectWrite factories went away with the overlay chain)
void PresentBackend::PrewarmSharedResources() {
    ID3DBlob* vs = nullptr;
    ID3DBlob* ps = nullptr;
    (void)EnsureCompositeShaderBlobs(&vs, &ps);
    SafeRelease(&vs);
    SafeRelease(&ps);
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
    rtvDesc.NumDescriptors = kMaxBackBuffers;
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

    // 2. 根签名 + 着色器 + 两条 PSO（混合 / 覆盖）
    // 2. Root signature + shaders + two PSOs (alpha-blend / overwrite)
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
    auto& rtBlend = pso.BlendState.RenderTarget[0];
    // 预乘 alpha 混合：src 直接相加，dst 乘 (1 - srcA)，用于 SDR/scRGB 路径
    // Premultiplied-alpha blend: src added directly, dst scaled by (1 - srcA), used for SDR/scRGB paths
    rtBlend.BlendEnable = TRUE;
    rtBlend.SrcBlend = D3D12_BLEND_ONE;
    rtBlend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    rtBlend.BlendOp = D3D12_BLEND_OP_ADD;
    rtBlend.SrcBlendAlpha = D3D12_BLEND_ONE;
    rtBlend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    rtBlend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    rtBlend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso.SampleMask = UINT_MAX;
    pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso.RasterizerState.DepthClipEnable = TRUE;
    pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets = 1;
    pso.RTVFormats[0] = m_format;
    pso.SampleDesc.Count = 1;
    hr = m_d3d12Device->CreateGraphicsPipelineState(&pso, __uuidof(ID3D12PipelineState), reinterpret_cast<void**>(&m_psoBlend));
    if (SUCCEEDED(hr)) {
        // HDR PQ 路径下合成在着色器内完成（先拷贝场景再编码），直接覆盖即可，关闭混合
        // In the HDR PQ path the composite happens in-shader (scene is copied first, then encoded), so plain overwrite suffices and blending is disabled
        rtBlend.BlendEnable = FALSE;
        hr = m_d3d12Device->CreateGraphicsPipelineState(&pso, __uuidof(ID3D12PipelineState), reinterpret_cast<void**>(&m_psoOverwrite));
    }
    SafeRelease(&vs);
    SafeRelease(&ps);
    if (FAILED(hr)) { ReleaseGpuResources(false); return false; }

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
    // 叠加层纹理每次绑定都按当前尺寸新建（共享纹理随 Direct2D 叠加层链一起移除）
    // The overlay texture is recreated at the current size on every bind (the shared texture went away with the Direct2D overlay chain)
    SafeRelease(&m_overlayTex);
    if (FAILED(m_d3d12Device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &texDesc,
                                                      D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                      __uuidof(ID3D12Resource), reinterpret_cast<void**>(&m_overlayTex)))) {
        ReleaseGpuResources(false);
        return false;
    }
    m_overlayTexState = D3D12_RESOURCE_STATE_COPY_DEST;

    // 场景纹理与后台缓冲同格式，用于 HDR PQ 路径下先拷贝原场景再做 PQ 编码合成
    // The scene texture matches the back-buffer format; in the HDR PQ path the original frame is copied here before PQ-encoded compositing
    D3D12_RESOURCE_DESC sceneDesc = texDesc;
    sceneDesc.Format = m_format;
    if (FAILED(m_d3d12Device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &sceneDesc,
                                                      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
                                                      __uuidof(ID3D12Resource), reinterpret_cast<void**>(&m_sceneTex)))) {
        ReleaseGpuResources(false);
        return false;
    }
    m_sceneTexState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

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
    m_bufferCount = 1;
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

    // overlay 纹理：DEFAULT + RENDER_TARGET + SHADER_RESOURCE，纹理合成回退路径取样用
    // Overlay texture: DEFAULT + RENDER_TARGET + SHADER_RESOURCE, sampled by the texture-composite fallback path
    D3D11_TEXTURE2D_DESC td{};
    td.Width = m_width; td.Height = m_height; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateTexture2D(&td, nullptr, &m_d3d11OverlayTex);
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateShaderResourceView(m_d3d11OverlayTex, nullptr, &m_d3d11OverlaySrv);

    // 场景纹理：与后台缓冲同格式，HDR PQ 路径下用于暂存原场景
    // Scene texture: same format as the back buffer, holds the original frame in the HDR PQ path
    D3D11_TEXTURE2D_DESC sd = td;
    sd.Format = m_format; sd.Usage = D3D11_USAGE_DEFAULT; sd.CPUAccessFlags = 0;
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateTexture2D(&sd, nullptr, &m_d3d11SceneTex);
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateShaderResourceView(m_d3d11SceneTex, nullptr, &m_d3d11SceneSrv);

    // 混合态：预乘 alpha 混合（SDR/scRGB 用）；随后关闭混合再建覆盖态（HDR PQ 用）
    // Blend state: premultiplied-alpha blend (SDR/scRGB); then an overwrite state with blending off (HDR PQ)
    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateBlendState(&bd, &m_d3d11Blend);
    bd.RenderTarget[0].BlendEnable = FALSE;
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateBlendState(&bd, &m_d3d11Overwrite);

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateRasterizerState(&rd, &m_d3d11Raster);

    D3D11_SAMPLER_DESC samp{};
    samp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = samp.AddressV = samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateSamplerState(&samp, &m_d3d11Sampler);

    if (FAILED(hr)) { ReleaseGpuResources(false); return false; }
    m_isD3D12 = false;
    m_bound = true;
    m_boundChainIdentity = CanonicalComIdentityToken(m_swapChain);
    LogInfo("Present backend bound (D3D11): %ux%u format=%u", m_width, m_height, static_cast<unsigned>(m_format));
    return true;
}

// 提交一帧 D3D12 合成命令：选槽、拷贝 overlay、HDR 时先拷贝场景、绘制全屏三角形、记录 fence
// Submit one D3D12 composite frame: pick a slot, copy the overlay, copy the scene first in HDR, draw the fullscreen triangle, record the fence
bool PresentBackend::SubmitD3D12(IDXGISwapChain* swapChain, ID3D12CommandQueue* queueOverride,
                                 const rendering::GpuDrawBatch* nativeBatch, bool clearTarget) {
    ID3D12CommandQueue* activeQueue = queueOverride ? queueOverride : m_d3d12Queue;
    if (!m_d3d12Device || !activeQueue || !m_fence) return false;
    if (!nativeBatch && (!m_overlayTex || !m_srvHeap)) {
        m_gpuSubmitFailed.store(true, std::memory_order_release);
        LogError("D3D12 overlay texture or descriptor heap unavailable; requesting rebind");
        return false;
    }
    if (m_gpuSubmitFailed.load(std::memory_order_acquire)) return false;
    // 设备被移除则永久失败关闭（fail-closed），避免继续向坏设备提交命令
    // If the device was removed, fail closed permanently instead of submitting to a dead device
    if (FAILED(m_d3d12Device->GetDeviceRemovedReason())) {
        m_gpuSubmitFailed.store(true, std::memory_order_release);
        LogError("D3D12 device removed; overlay GPU submit fail-closed");
        return false;
    }

    const UINT64 completed = m_fence->GetCompletedValue();
    // 轮询帧槽：找到尚未使用或 GPU 已执行完的槽（环形顺序，尽量复用最早的槽）
    // Scan frame slots: pick an unused one or one whose GPU work has completed (round-robin, preferring the oldest slot)
    std::size_t slot = kFrameSlots;
    for (std::size_t off = 0; off < kFrameSlots; ++off) {
        const std::size_t cand = (m_nextSlot + off) % kFrameSlots;
        if (m_slotFenceValues[cand] == 0 || completed >= m_slotFenceValues[cand]) {
            slot = cand;
            break;
        }
    }
    // 全部帧槽仍被 GPU 占用时，短暂等待最早提交的槽完成，避免整帧叠加层被丢弃而闪烁
    // When every frame slot is still in use, briefly wait for the oldest submitted slot instead of dropping the whole frame's overlay and flickering
    if (slot >= kFrameSlots) {
        std::size_t oldest = m_nextSlot % kFrameSlots;
        for (std::size_t off = 1; off < kFrameSlots; ++off) {
            const std::size_t cand = (m_nextSlot + off) % kFrameSlots;
            if (m_slotFenceValues[cand] == 0) continue;
            if (m_slotFenceValues[oldest] == 0 || m_slotFenceValues[cand] < m_slotFenceValues[oldest])
                oldest = cand;
        }
        // 等待上限按毫秒计，游戏线程最多被占用这个上限，超时后仍然放弃本帧以保证不卡顿
        // The wait is capped in milliseconds so the game thread is bounded; after the timeout this frame is still abandoned to avoid stalling
        if (m_slotFenceValues[oldest] != 0 && m_fenceEvent) {
            if (SUCCEEDED(m_fence->SetEventOnCompletion(m_slotFenceValues[oldest], m_fenceEvent)))
                WaitForSingleObject(m_fenceEvent, kSlotBusyWaitMilliseconds);
            if (m_fence->GetCompletedValue() >= m_slotFenceValues[oldest]) slot = oldest;
        }
    }
    if (slot >= kFrameSlots) return false;

    if (!swapChain || !m_rtvHeap) return false;
    IDXGISwapChain3* swapChain3 = nullptr;
    if (FAILED(swapChain->QueryInterface(__uuidof(IDXGISwapChain3), reinterpret_cast<void**>(&swapChain3))) || !swapChain3)
        return false;
    const UINT bbIndex = swapChain3->GetCurrentBackBufferIndex();
    swapChain3->Release();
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

    if (nativeBatch) {
        auto* backBuffer = bbRef.p;
        auto rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
        rtv.ptr += static_cast<SIZE_T>(bbIndex) * m_rtvStride;
        m_d3d12Device->CreateRenderTargetView(backBuffer, nullptr, rtv);
        barrier(backBuffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
        if (clearTarget) {
            constexpr float transparent[4]{};
            list->ClearRenderTargetView(rtv, transparent, 0, nullptr);
        }
        const float white = m_colorMode > .5f ? m_sdrWhiteNits.load() : 0.f;
        if (!m_nativeDraw12.Record(list, static_cast<unsigned>(slot), rtv, m_width, m_height, *nativeBatch, white)) {
            list->Close();
            return false;
        }
        barrier(backBuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    } else {
        // 纹理合成回退路径：叠加层纹理随 Direct2D 链与 CPU 回读一起失去了写入方，
        // 保留该分支只为让合成着色器与 PSO 仍然完整可用；原生批次是所有调用方的实际路径。
        // Texture-composite fallback: the overlay texture lost its writer together with the Direct2D chain and
        // the CPU readback, so this branch is kept only to keep the composite shaders and PSOs complete;
        // the native batch is the path every caller actually takes.
        barrier(m_overlayTex, m_overlayTexState, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        m_overlayTexState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

        ID3D12Resource* bb = bbRef.p;
        // m_colorMode > 1.5 即 HDR10 PQ：需要先把原场景拷贝到 sceneTex，供着色器做 PQ 解码/重编码合成
        // m_colorMode > 1.5 means HDR10 PQ: copy the original frame into sceneTex first so the shader can PQ-decode and re-encode the composite
        const bool hdrPq = (m_colorMode > 1.5f);
        if (hdrPq) {
            barrier(bb, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
            barrier(m_sceneTex, m_sceneTexState, D3D12_RESOURCE_STATE_COPY_DEST);
            list->CopyResource(m_sceneTex, bb);
            barrier(m_sceneTex, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_sceneTexState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            barrier(bb, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        } else {
            // SDR/scRGB 路径直接在后台缓冲上渲染，混合由 PSO 完成
            // SDR/scRGB path renders straight into the back buffer; blending is handled by the PSO
            barrier(bb, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
        }

        D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
        rtv.ptr += static_cast<SIZE_T>(bbIndex) * m_rtvStride;
        // RTV 描述符在记录 OMSetRenderTargets 时即被读取，因此每帧重写是安全的
        // RTV descriptors are read when OMSetRenderTargets is recorded, so rewriting it every frame is safe
        m_d3d12Device->CreateRenderTargetView(bb, nullptr, rtv);
        const D3D12_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f };
        const D3D12_RECT scissor{ 0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height) };
        // 根常量 b0：mode（颜色模式）、white（SDR 白亮度 nits）、studio（是否 limited range）、pad
        // Root constants b0: mode (color mode), white (SDR white level in nits), studio (limited-range flag), pad
        const float consts[4]{ m_colorMode, m_sdrWhiteNits, m_studioRange, 0.0f };

        ID3D12DescriptorHeap* heaps[] = { m_srvHeap };
        list->SetDescriptorHeaps(1, heaps);
        list->SetGraphicsRootSignature(m_rootSig);
        // HDR PQ 用覆盖 PSO，其余用预乘 alpha 混合 PSO
        // HDR PQ uses the overwrite PSO; other modes use the premultiplied-alpha blend PSO
        list->SetPipelineState(hdrPq ? m_psoOverwrite : m_psoBlend);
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

        barrier(bb, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    }
    const bool queueChanged = activeQueue != m_lastSubmitQueue &&
        (!m_lastSubmitQueue || !SameCanonicalComIdentity(activeQueue, m_lastSubmitQueue));
    // 上一队列的完成标记同时保护场景纹理和所有命令槽。
    // The previous queue's completion signal protects the scene texture and all command slots.
    if (FAILED(list->Close()) ||
        (queueChanged && completed < m_nextFenceValue && FAILED(activeQueue->Wait(m_fence, m_nextFenceValue)))) {
        m_gpuSubmitFailed.store(true, std::memory_order_release);
        return false;
    }

    ID3D12CommandList* lists[] = { list };
    activeQueue->ExecuteCommandLists(1, lists);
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
        LogError("D3D12 overlay signal failed: completion=0x%08X slot=%zu",
                 static_cast<unsigned>(completionSignal), slot);
        return false;
    }

    if (FAILED(m_d3d12Device->GetDeviceRemovedReason())) {
        m_gpuSubmitFailed.store(true, std::memory_order_release);
        LogError("D3D12 device removed after submit; overlay GPU submit fail-closed");
        return false;
    }
    return true;
}

// 提交 D3D11 原生绘制或 GPU 纹理合成，兼容 HDR
// Submit D3D11 native drawing or GPU texture compositing with HDR support
bool PresentBackend::SubmitD3D11(IDXGISwapChain* swapChain, const rendering::GpuDrawBatch* nativeBatch) {
    if (!swapChain || !m_d3d11Device || !m_d3d11Ctx || !m_d3d11DrawCtx || !m_d3d11OverlayTex) return false;
    if (m_gpuSubmitFailed.load(std::memory_order_acquire)) return false;

    // 每帧获取后台缓冲与 RTV，绘制后解绑并释放，不跨帧持有交换链缓冲引用
    // Acquire the back buffer and RTV per frame, unbind and release them after drawing; no swap-chain buffer reference is held across frames
    ID3D11Texture2D* bb = nullptr;
    if (FAILED(swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb))) || !bb) return false;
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

    if (nativeBatch) {
        const float white = m_colorMode > .5f ? m_sdrWhiteNits.load() : 0.f;
        if (!m_nativeDraw11.Record(m_d3d11DrawCtx, rtv, m_width, m_height, *nativeBatch, white)) {
            rtv->Release();
            bb->Release();
            return false;
        }
    } else {
        const bool hdrPq = (m_colorMode > 1.5f);
        // HDR PQ：先把后台缓冲拷进场景纹理，着色器内完成 PQ 合成后覆盖写回
        // HDR PQ: copy the back buffer into the scene texture first; the shader composites in PQ and overwrites the result
        if (hdrPq && m_d3d11SceneTex) {
            m_d3d11DrawCtx->CopyResource(m_d3d11SceneTex, bb);
        }

        const float consts[4]{ m_colorMode, m_sdrWhiteNits, m_studioRange, 0.0f };
        m_d3d11DrawCtx->UpdateSubresource(m_d3d11Cb, 0, nullptr, consts, 0, 0);
        const D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f };
        const float bf[4]{ 0, 0, 0, 0 };
        m_d3d11DrawCtx->OMSetRenderTargets(1, &rtv, nullptr);
        // 混合因子全 0，采样掩码 0xffffffff：HDR 用覆盖态，其余用预乘 alpha 混合态
        // Blend factors all zero, sample mask 0xffffffff: overwrite state for HDR, premultiplied blend otherwise
        m_d3d11DrawCtx->OMSetBlendState(hdrPq ? m_d3d11Overwrite : m_d3d11Blend, bf, 0xffffffffu);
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
    if (!m_isD3D12) return true;
    // 同一条链直接复用；换成另一条链（帧生成原生链）时再核对 D3D12 设备身份
    // Reuse straight away for the same chain; when another chain (the frame-generation native one) is used, verify the D3D12 device identity first
    if (CanonicalComIdentityToken(swapChain) == m_boundChainIdentity) return true;
    ID3D12Device* device = nullptr;
    if (FAILED(swapChain->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(&device))) || !device)
        return false;
    const bool sameDevice = m_d3d12Device && SameCanonicalComIdentity(device, m_d3d12Device);
    device->Release();
    return sameDevice;
}

// 首次录制叠加层时初始化渲染器门面与原生绘制对象；绘制对象随重绑重建，因此只做一次尝试
// Initialize the renderer facade and the native draw objects on the first overlay record; a rebind rebuilds
// the draw objects, so exactly one attempt is made per binding
bool PresentBackend::EnsureOverlayPipeline(HMODULE selfModule) {
    const bool drawReady = [this] {
        return m_isD3D12 ? m_nativeDraw12.Ready() : m_nativeDraw11.Ready();
    }();
    if (m_overlayPipelineAttempted) return drawReady;
    m_overlayPipelineAttempted = true;
    // 渲染器门面每次绑定只初始化一次；绘制目标改为逐帧传入，不再持有 Direct2D 目标与 DirectWrite 工厂。
    // The renderer facade is initialized once per binding; the drawing target now arrives per frame instead of
    // being a Direct2D target plus DirectWrite factory owned by the backend.
    (void)OverlayRenderer::Instance().Initialize(selfModule);
    // 紧凑性能叠加层可能已经先建好绘制对象，此时直接复用
    // The compact performance overlay may have created the draw objects first, in which case they are reused
    if (drawReady) return true;
    const bool ready = m_isD3D12 ? m_nativeDraw12.Initialize(m_d3d12Device, m_format, kFrameSlots)
                                 : m_nativeDraw11.Initialize(m_d3d11Device);
    if (!ready) {
        LogWarn("Native overlay drawing unavailable (D3D%d); overlay frame dropped", m_isD3D12 ? 12 : 11);
        return false;
    }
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

    // 先作废上一帧的批次：本帧录制失败或菜单关闭时，呈现线程不会重画上一帧的实例
    // Retire the previous frame's batch first: when this frame records nothing or the menu closes, the present
    // thread never redraws the previous frame's instances
    m_overlayBatchPending = false;

    // 字体按游戏字体策略取当前语言的回退栈，第一个字面用于度量
    // Fonts follow the game font policy: the fallback stack of the active language, whose first face measures text
    auto fonts =
        cmm::FontStackCache::Instance().Get(cmm::I18nManager::Instance().GetActiveLanguage());
    if (!fonts || fonts->Size() == 0) return res;
    if (!EnsureOverlayPipeline(selfModule)) return res;

    // Begin 清空上一帧的实例并复位图集游标（字形与界面图集常驻），所以每帧都是全新录制，不会有残留实例
    // Begin clears the previous frame's instances and rewinds the atlas cursors (glyph and UI atlases stay
    // resident), so every frame records from scratch and no stale instance survives
    m_overlayBatch.Begin(fonts->Font(0));
    const float width = static_cast<float>(m_width);
    const float height = static_cast<float>(m_height);
    m_overlaySurface.Attach(&m_overlayBatch, fonts.get(), m_width, m_height);
    res.keepOpen = renderCb(&m_overlaySurface, width, height);
    m_overlaySurface.Detach();

    // 批次溢出即失败：宁可放弃整帧叠加层，也不画出缺口的界面；错误进日志，不做静默丢弃
    // A rejected batch is a failure: the whole overlay frame is dropped rather than drawing a truncated UI, and the
    // failure is logged instead of being silently dropped
    if (!m_overlayBatch.AcceptedAll()) {
        LogError("Overlay GPU batch rejected (instances=%zu); overlay frame dropped",
                 m_overlayBatch.Instances().size());
        return res;
    }
    if (!res.keepOpen) return res;

    // 批次交给呈现线程提交；代次递增让"同一帧重复提交到同一后缓冲"可被识别
    // The batch is handed to the present thread; the bumped generation lets a repeated submit of one frame onto
    // one back buffer be recognized
    m_overlayBatchPending = true;
    ++m_overlayBatchGeneration;
    res.submitted = true;
    return res;
}

// 把当前待提交的叠加层批次合成到指定交换链后缓冲（仅执行轻量 D3D12 或 D3D11 原生提交）
// Composite the pending overlay batch onto the target swap chain's back buffer (lightweight native D3D12 or D3D11 submit only)
PresentBackend::FrameResult PresentBackend::SubmitPreparedOverlay(
    IDXGISwapChain* swapChain, ID3D12CommandQueue* perFrameQueue) {
    FrameResult res{};
    if (!m_bound) return res;
    // 不再持有缓冲引用后，未被钩住的 resize 或同地址重建不会失败；描述不一致时请求重绑并跳过本帧
    // Without held buffer references an untracked resize or a recreate at the same address no longer fails; on a desc mismatch request a rebind and skip this frame
    if (!SwapChainMatchesBinding(swapChain)) {
        res.swapChainChanged = true;
        return res;
    }
    if (ModRegistry::Instance().HasPresentLayers())
        ModRegistry::Instance().RenderPresentLayers({sizeof(CrimsonPresentFrame), 0, swapChain,
            perFrameQueue ? perFrameQueue : m_d3d12Queue});
    // 没有待提交的批次（本帧未录制，或录制失败、菜单已关闭）就什么都不画：叠加层不再有可复用的纹理来源。
    // Nothing is drawn while no batch is pending (this frame recorded nothing, the record failed, or the menu is
    // closed): the overlay has no reusable texture source any more.
    if (!m_overlayBatchPending) return res;

    // 同一帧重复提交保护：同一个后缓冲上只画一次同一代次的批次，否则预乘 alpha 会被叠加两次；
    // 新的一帧带来新代次，因此真实帧与插帧仍各自画上同一份内容。
    // Repeated-submit guard: one generation of the batch is drawn once per back buffer, otherwise premultiplied alpha
    // is applied twice; a new frame carries a new generation, so real and generated frames each still get the content.
    IDXGISwapChain3* swapChain3 = nullptr;
    const bool haveIndex =
        SUCCEEDED(swapChain->QueryInterface(__uuidof(IDXGISwapChain3), reinterpret_cast<void**>(&swapChain3))) &&
        swapChain3 != nullptr;
    UINT bbIndex = 0;
    if (haveIndex) {
        bbIndex = swapChain3->GetCurrentBackBufferIndex();
        swapChain3->Release();
    }
    const std::uintptr_t chainToken = CanonicalComIdentityToken(swapChain);
    // A resize can return the index to zero while the last batch is still pending.
    UINT presentCount = 0;
    const bool haveCount = SUCCEEDED(swapChain->GetLastPresentCount(&presentCount));
    if (haveIndex && haveCount && m_havePresentCount && presentCount == m_overlayPresentCount &&
        chainToken == m_overlayDrawnChain && bbIndex == m_overlayDrawnIndex &&
        m_overlayDrawnGeneration == m_overlayBatchGeneration) {
        // 该后缓冲上已经有本帧的叠加层，无需重复绘制
        // That back buffer already carries this frame's overlay, so nothing is drawn again
        res.submitted = true;
        return res;
    }

    res.submitted = m_isD3D12 ? SubmitD3D12(swapChain, perFrameQueue, &m_overlayBatch)
                             : SubmitD3D11(swapChain, &m_overlayBatch);
    if (res.submitted) {
        m_overlayDrawnChain = chainToken;
        m_overlayDrawnIndex = bbIndex;
        m_overlayPresentCount = presentCount;
        m_havePresentCount = haveCount;
        m_overlayDrawnGeneration = m_overlayBatchGeneration;
    }
    return res;
}

bool PresentBackend::SubmitNativeHud(IDXGISwapChain* swapChain, ID3D12CommandQueue* queue, bool clearTarget) {
    if (!m_bound || !SwapChainMatchesBinding(swapChain)) return false;
    LARGE_INTEGER start{}, frequency{};
    const bool measure = Diagnostics::Instance().Enabled() && QueryPerformanceFrequency(&frequency) &&
                         frequency.QuadPart > 0 && QueryPerformanceCounter(&start);
    auto* font = ui::GetCompactHudFont();
    if (!font && !clearTarget) return true;
    if (!m_nativeHudAttempted) {
        m_nativeHudAttempted = true;
        const bool ready = m_isD3D12 ? m_nativeDraw12.Initialize(m_d3d12Device, m_format, kFrameSlots)
                                    : m_nativeDraw11.Initialize(m_d3d11Device);
        if (ready) LogInfo("Native D3D%d compact performance overlay ready", m_isD3D12 ? 12 : 11);
    }
    if (!(m_isD3D12 ? m_nativeDraw12.Ready() : m_nativeDraw11.Ready())) return false;
    CrimsonModMenuApiV1 api{};
    if (!CrimsonModMenu_GetApi(1, &api, sizeof(api))) return false;
    m_nativeHudBatch.Begin(font);
    if (font) {
        cmm::api::GpuDrawScope scope({&m_nativeHudBatch,
            [](void* target, const CrimsonDrawCommand* commands, uint32_t count) {
                return static_cast<rendering::GpuDrawBatch*>(target)->Append(commands, count);
            }});
        ui::RenderCompactPerformanceOverlay(api, static_cast<float>(m_width), static_cast<float>(m_height), font);
    }
    if (!m_nativeHudBatch.AcceptedAll()) return false;
    if (m_nativeHudBatch.Instances().empty() && !clearTarget) return true;
    const bool submitted = m_isD3D12 ? SubmitD3D12(swapChain, queue, &m_nativeHudBatch, clearTarget)
                                     : SubmitD3D11(swapChain, &m_nativeHudBatch);
    if (submitted && measure) {
        LARGE_INTEGER end{};
        if (QueryPerformanceCounter(&end))
            Diagnostics::Instance().RecordOverlayCallback(kHostModId, "host", end.QuadPart - start.QuadPart,
                                                         frequency.QuadPart);
    }
    return submitted;
}

// 渲染一帧并提交：使用 D3D12 或 D3D11 原生绘制与 GPU 合成
// Render and submit one frame: submit native drawing or GPU compositing via D3D12 or D3D11
PresentBackend::FrameResult PresentBackend::RenderAndSubmit(
    IDXGISwapChain* swapChain, ID3D12CommandQueue* perFrameQueue,
    HMODULE selfModule, const PresentRenderCallback& renderCb) {
    FrameResult res{};
    if (!m_bound || !renderCb) return res;
    if (!SwapChainMatchesBinding(swapChain)) {
        res.swapChainChanged = true;
        return res;
    }

    if (ModRegistry::Instance().HasPresentLayers())
        ModRegistry::Instance().RenderPresentLayers({sizeof(CrimsonPresentFrame), 0, swapChain,
            perFrameQueue ? perFrameQueue : m_d3d12Queue});
    if (nativeOnlyFrame) {
        res.keepOpen = true;
        res.submitted = true;
        return res;
    }
    if (nativeHudOnlyFrame && m_colorMode < 1.5f && SubmitNativeHud(swapChain, perFrameQueue)) {
        res.keepOpen = true;
        res.submitted = true;
        return res;
    }
    res = RenderOverlayOnly(selfModule, renderCb);
    if (!res.keepOpen || res.recreateTarget || !res.submitted) {
        res.submitted = false;
        return res;
    }

    // 叠加层内容就在刚录制好的批次里，原生绘制路径直接提交它（不再有可合成的叠加层纹理）
    // The overlay content lives in the batch that was just recorded, so the native draw path submits it
    // (there is no longer an overlay texture to composite)
    res.submitted = m_isD3D12 ? SubmitD3D12(swapChain, perFrameQueue, &m_overlayBatch)
                             : SubmitD3D11(swapChain, &m_overlayBatch);
    if (res.submitted) {
        // 记录本次提交的后缓冲，避免同一帧被重复画到同一图像上
        // Record the back buffer of this submit so one frame is never drawn onto one image twice
        IDXGISwapChain3* swapChain3 = nullptr;
        m_overlayDrawnChain = CanonicalComIdentityToken(swapChain);
        m_havePresentCount = SUCCEEDED(swapChain->GetLastPresentCount(&m_overlayPresentCount));
        m_overlayDrawnIndex = 0;
        if (SUCCEEDED(swapChain->QueryInterface(__uuidof(IDXGISwapChain3), reinterpret_cast<void**>(&swapChain3))) &&
            swapChain3) {
            m_overlayDrawnIndex = swapChain3->GetCurrentBackBufferIndex();
            swapChain3->Release();
        }
        m_overlayDrawnGeneration = m_overlayBatchGeneration;
    }
    return res;
}

// cmm::hook 命名空间结束
// End of namespace cmm::hook
}
