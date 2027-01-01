#include "mod_discovery/cmm_registry.h"
#include "../cmm_frame_work.h"
#include "../cmm_font_stack.h"
#include "../ui/cmm_ui_hud.h"
#include "api/cmm_draw_scope.h"
// Crimson Mod Menu - GPU 合成后端实现：D3D12 UI Hook 的原生命令列表合成与绘制路径
// Crimson Mod Menu - GPU compositing backend implementation: native D3D12 command-list compositing and drawing path for UI Hook
#include "cmm_gpu_backend.h"
#include "cmm_frame_capture.h"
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
bool GpuBackend::SupportsGameFrameCapture() const noexcept {
    if (!m_bound || m_width == 0 || m_height == 0) return false;
    return m_d3d12Device != nullptr;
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

// 通过 sl.interposer.dll 解包可能被 Streamline 代理包装的设备接口，避免原生队列与代理交换链的设备比较失配
// Unwrap a Streamline-proxied device interface via sl.interposer.dll so device comparisons match between native queues and proxied swap chains
template <typename Interface>
void UnwrapStreamlineInterfaceInPlace(Interface*& iface) {
    if (!iface) return;
    const HMODULE streamline = GetModuleHandleW(L"sl.interposer.dll");
    if (!streamline) return;
    const FARPROC exported = GetProcAddress(streamline, "slGetNativeInterface");
    if (!exported) return;
    using SlGetNativeFn = std::int32_t (*)(void*, void**);
    SlGetNativeFn getNative = nullptr;
    static_assert(sizeof(getNative) == sizeof(exported));
    std::memcpy(&getNative, &exported, sizeof(getNative));
    void* native = nullptr;
    if (getNative(iface, &native) == 0 && native) {
        iface->Release();
        iface = static_cast<Interface*>(native);
    }
}

// 校验 D3D12 命令队列与交换链是否创建自同一个 ID3D12Device（防止跨设备合成）
// Verify that a D3D12 command queue and a swap chain were created from the same ID3D12Device (prevents cross-device compositing)
bool QueueMatchesSwapChainDevice(IDXGISwapChain* swapChain, ID3D12CommandQueue* queue) {
    if (!swapChain || !queue) return false;
    ID3D12Device* scDev = nullptr;
    ID3D12Device* qDev = nullptr;
    const HRESULT hr1 = swapChain->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(&scDev));
    const HRESULT hr2 = queue->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(&qDev));
    UnwrapStreamlineInterfaceInPlace(scDev);
    UnwrapStreamlineInterfaceInPlace(qDev);
    const bool same = SUCCEEDED(hr1) && SUCCEEDED(hr2) && scDev && qDev && SameCanonicalComIdentity(scDev, qDev);
    SafeRelease(&qDev);
    SafeRelease(&scDev);
    return same;
}

// 查询 D3D12 GPU 是否已执行完所有已提交工作（用于无等待释放判定）
// Check whether the D3D12 GPU has completed all submitted work (used for wait-free release decisions)
bool GpuBackend::IsD3D12GpuIdle() noexcept {
    if (PendingUiList()) return false;
    RetryBrightnessSignal();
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
void GpuBackend::WaitD3D12Idle() {
    RetryBrightnessSignal();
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

bool GpuBackend::CreateD3D12OverlayTargets() {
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
    // 叠加层纹理每次绑定或尺寸变化都按当前尺寸新建（共享纹理随 Direct2D 叠加层链一起移除）
    // The overlay texture is recreated at the current size on every bind or resize (the shared texture went away with the Direct2D overlay chain)
    SafeRelease(&m_overlayTex);
    SafeRelease(&m_sceneTex);
    if (FAILED(m_d3d12Device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &texDesc,
                                                      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &transparent,
                                                      __uuidof(ID3D12Resource), reinterpret_cast<void**>(&m_overlayTex)))) {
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
    return true;
}

void GpuBackend::BeforeResize(IDXGISwapChain* swapChain) {
    if (!m_bound || !swapChain) return;
    // 这里只通知模组释放后台缓冲。宿主自有纹理在重绑时按围栏回收。
    // Notify mods to release back buffers here. Retire host textures behind their fences on rebind.
    if (ModRegistry::Instance().HasPresentLayers())
        ModRegistry::Instance().RenderPresentLayers({sizeof(CrimsonPresentFrame), 1, swapChain, nullptr});
}

// 尝试在不阻塞的情况下释放 GPU 资源（用于 ResizeBuffers 回调内，绝不等待 GPU）
// Try to release GPU resources without blocking (used inside the ResizeBuffers callback; never waits on the GPU)
bool GpuBackend::TryReleaseGpuResourcesWithoutWait(bool notifyLayers) {
    if (!m_bound) return true;
    if (!IsD3D12GpuIdle()) return false;
    if (notifyLayers && m_swapChain && ModRegistry::Instance().HasPresentLayers()) {
        Microsoft::WRL::ComPtr<IDXGISwapChain> live = HoldCapturedChain(m_swapChain);
        if (live)
            ModRegistry::Instance().RenderPresentLayers({sizeof(CrimsonPresentFrame), 1, m_swapChain, nullptr});
    }
    ReleaseGpuResourcesInternal(false);
    return true;
}

// 释放全部 GPU 资源；waitForGpu=true 时先等待 D3D12 GPU 空闲（仅卸载阶段使用）
// Release all GPU resources; when waitForGpu is true, wait for the D3D12 GPU to go idle first (unload phase only)
void GpuBackend::ReleaseGpuResources(bool waitForGpu) {
    ReleaseGpuResourcesInternal(waitForGpu);
}

void GpuBackend::ReleaseGpuResourcesInternal(bool waitForGpu) {
    if (PendingUiList()) return;
    if (waitForGpu && !IsD3D12GpuIdle()) {
        WaitD3D12Idle();
        if (!IsD3D12GpuIdle()) return;
    }
    m_loggedTargets = 0;
    m_discardedRecording = false;
    m_nativeDraw12 = {};
    m_hdrDraw12 = {};
    for (auto& excluded : m_excludedDraw) excluded = {};
    m_nativeHudAttempted = false;
    m_boundChainIdentity = 0;
    m_boundColorSpace.store(-1, std::memory_order_release);
    // 叠加层批次随绘制对象一起作废：旧实例不得在重绑后再次提交，渲染器门面在下次录制时重新初始化。
    // The overlay batch retires together with the draw objects: stale instances must never be submitted after a
    // rebind, and the renderer facade is initialized again by the next record.
    m_overlaySurface.Detach();
    m_overlayPipelineAttempted = false;
    // 副本纹理随绑定重建：尺寸或格式变了就不再有效。
    // The copy texture follows the binding: a size or format change makes it invalid.
    ReleaseGameFrameTexture();

    for (std::size_t i = 0; i < kFrameSlots; ++i) {
        SafeRelease(&m_cmdLists[i]);
        SafeRelease(&m_allocators[i]);
        m_slotFenceValues[i] = 0;
        m_previews[i].reset();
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

    m_swapChain = nullptr;
    m_displayFormat = DXGI_FORMAT_UNKNOWN;
    m_hwnd = nullptr;
    m_bound = false;
    m_width = 0;
    m_height = 0;
    m_bufferCount = 0;
    m_nextFenceValue = 0;
    m_nextSlot = 0;
    m_gpuSubmitFailed.store(false, std::memory_order_release);
}

// 彻底释放全部资源（GPU 资源 + 缓存的合成着色器字节码），供析构函数调用
// Release everything (GPU resources and the cached composite shader blobs); called from the destructor
void GpuBackend::ReleaseAll() {
    ReleaseGpuResources(true);
    if (m_bound) return;
    std::lock_guard<std::mutex> lock(m_sharedInitMutex);
    SafeRelease(&m_cachedVsBlob);
    SafeRelease(&m_cachedPsBlob);
    SafeRelease(&m_cachedGameFramePsBlob);
}

// 编译并缓存 D3D12 全屏合成着色器字节码，避免每次绑定都在 Present 线程重复编译 HLSL
// Compile and cache D3D12 fullscreen composite shader blobs so HLSL is never recompiled on the Present thread across rebinds
bool GpuBackend::EnsureCompositeShaderBlobs(ID3DBlob** outVs, ID3DBlob** outPs) {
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
bool GpuBackend::EnsureGameFrameConvertPsBlob(ID3DBlob** outPs) {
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

bool GpuBackend::RefreshBoundColorSpace(std::uintptr_t chainIdentity, DXGI_COLOR_SPACE_TYPE color, bool supported) {
    if (m_displayFormat != DXGI_FORMAT_UNKNOWN && m_displayFormat != m_format) return false;
    if (!m_bound || !chainIdentity || chainIdentity != m_boundChainIdentity ||
        static_cast<int>(EffectiveColorSpace(m_format, color, supported)) == m_boundColorSpace.load())
        return false;
    ConfigureColorSpace(m_format, m_hwnd, color, supported);
    return true;
}

// 根据缓冲格式与钩子传入的颜色空间提示，确定合成模式（0=SDR, 1=scRGB, 2=HDR10 PQ）
// Decide the compositing mode (0=SDR, 1=scRGB, 2=HDR10 PQ) from the buffer format and the hook's color-space hint
void GpuBackend::ConfigureColorSpace(DXGI_FORMAT fmt, HWND wnd,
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

// 离屏 UI 的格式由实际附件决定。无类型纹理需要显式的渲染目标视图格式。
// Offscreen UI uses the attachment format. Typeless textures need a typed render target view.
DXGI_FORMAT GpuBackend::UiViewFormat(DXGI_FORMAT format) noexcept {
    switch (format) {
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return format;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

// 绑定 D3D12 交换链：接管已验证的 DIRECT 队列引用，创建 RTV/SRV 堆、PSO、逐帧命令资源与 fence
// Bind a D3D12 swap chain: take over the verified DIRECT queue reference and create the RTV/SRV heaps, PSOs, per-frame command resources and fence
bool GpuBackend::BindD3D12(IDXGISwapChain* swapChain, ID3D12CommandQueue* directQueue,
                               DXGI_COLOR_SPACE_TYPE hintedColorSpace, bool colorSpaceHintValid,
                               ID3D12Resource* uiColor, const DXGI_SWAP_CHAIN_DESC* display) {
    if ((!swapChain && (!uiColor || !display || !display->OutputWindow)) || !directQueue) {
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
    if (display) desc = *display;
    if ((!display && FAILED(swapChain->GetDesc(&desc))) || desc.BufferDesc.Width == 0 || desc.BufferDesc.Height == 0 ||
        desc.BufferCount == 0 || desc.BufferCount > kMaxBackBuffers) {
        dev->Release();
        directQueue->Release();
        return false;
    }

    const auto displayFormat = desc.BufferDesc.Format;
    if (uiColor) {
        desc.BufferDesc.Format = UiViewFormat(uiColor->GetDesc().Format);
        if (desc.BufferDesc.Format == DXGI_FORMAT_UNKNOWN) {
            dev->Release();
            directQueue->Release();
            return false;
        }
        if (displayFormat != desc.BufferDesc.Format) colorSpaceHintValid = false;
    }
    if (m_bound && !IsGpuSubmitFailed() && m_d3d12Device && m_d3d12Queue &&
        SameCanonicalComIdentity(dev, m_d3d12Device) &&
        desc.BufferCount == m_bufferCount &&
        displayFormat == m_displayFormat && desc.BufferDesc.Format == m_format) {
        const HWND hwnd = desc.OutputWindow ? desc.OutputWindow : GetSwapChainWindow(swapChain);
        const bool sameQueue = SameCanonicalComIdentity(directQueue, m_d3d12Queue);
        if (desc.BufferDesc.Width == m_width && desc.BufferDesc.Height == m_height && sameQueue) {
            // 同尺寸最小化恢复或重绑：直接复用全部管线、纹理与字形图集，零重建零掉帧
            // Same-size minimize restore or rebind: reuse all pipelines, textures and glyph atlases directly with zero rebuild and zero dropped frames
            m_swapChain = swapChain;
            m_boundChainIdentity = CanonicalComIdentityToken(m_swapChain);
            m_hwnd = hwnd;
            ConfigureColorSpace(desc.BufferDesc.Format, m_hwnd, hintedColorSpace, colorSpaceHintValid);
            dev->Release();
            directQueue->Release();
            return true;
        }
        // 仅在围栏已完成时更新尺寸或队列。忙时让游戏继续呈现，下一帧再试。
        // Update dimensions or queues only after completion. Let the game present and retry next frame if busy.
        if (IsD3D12GpuIdle()) {
            const bool sizeChanged = (desc.BufferDesc.Width != m_width || desc.BufferDesc.Height != m_height);
            m_swapChain = swapChain;
            m_boundChainIdentity = CanonicalComIdentityToken(m_swapChain);
            m_hwnd = hwnd;
            if (!sameQueue) {
                SafeRelease(&m_d3d12Queue);
                m_d3d12Queue = directQueue;
            } else {
                directQueue->Release();
            }
            m_width = desc.BufferDesc.Width;
            m_height = desc.BufferDesc.Height;
            ConfigureColorSpace(desc.BufferDesc.Format, m_hwnd, hintedColorSpace, colorSpaceHintValid);
            if (sizeChanged) ReleaseGameFrameTexture();
            if (sizeChanged && !CreateD3D12OverlayTargets()) {
                ReleaseGpuResources(false);
                dev->Release();
                return false;
            }
            dev->Release();
            LogInfo("Present backend resized (D3D12): %ux%u buffers=%u format=%u hdr_mode=%.0f white=%.1f; bind_ms=%llu",
                    m_width, m_height, m_bufferCount, static_cast<unsigned>(m_format), m_colorMode.load(), m_sdrWhiteNits.load(),
                    static_cast<unsigned long long>(GetTickCount64() - bindStartTick));
            return true;
        }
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
    m_displayFormat = displayFormat;
    m_d3d12Queue = directQueue;
    m_swapChain = swapChain;
    m_hwnd = desc.OutputWindow ? desc.OutputWindow : GetSwapChainWindow(swapChain);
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
    if (!uiColor && (FAILED(swapChain->GetBuffer(0, __uuidof(ID3D12Resource),
        reinterpret_cast<void**>(&probeBuffer))) || !probeBuffer)) {
        ReleaseGpuResources(false);
        return false;
    }
    SafeRelease(&probeBuffer);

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

    if (!CreateD3D12OverlayTargets()) {
        ReleaseGpuResources(false);
        return false;
    }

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

    m_bound = true;
    m_boundChainIdentity = CanonicalComIdentityToken(m_swapChain);
    LogInfo("Present backend bound (D3D12): %ux%u buffers=%u format=%u hdr_mode=%.0f white=%.1f; bind_ms=%llu",
            m_width, m_height, m_bufferCount, static_cast<unsigned>(m_format), m_colorMode.load(), m_sdrWhiteNits.load(),
            static_cast<unsigned long long>(GetTickCount64() - bindStartTick));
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
bool GpuBackend::EnsureGameFrameTexture() {
    if (m_width == 0 || m_height == 0) return false;
    const bool hdrPq = GetColorMode() == 2;
    const DXGI_FORMAT copyFormat = hdrPq ? DXGI_FORMAT_B8G8R8A8_UNORM : m_format;
    const bool needConvert = copyFormat != m_format;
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

// 释放游戏画面副本的纹理、视图与句柄；本帧也不再拷贝
// Release the game-frame copy texture, its view and the handles; this frame stops copying as well
void GpuBackend::ReleaseGameFrameTexture() {
    SafeRelease(&m_gameFrameSource.d3d12);
    SafeRelease(&m_brightnessReadback12);
    // 亮度复制的独立命令对象与布局状态随副本一起释放；调用路径已保证 GPU 空闲（含独立围栏）
    // The dedicated brightness command objects and layout state are released together with the copy; call paths have already
    // guaranteed the GPU is idle (including the dedicated fence)
    SafeRelease(&m_brightnessCmdList12);
    SafeRelease(&m_brightnessAllocator12);
    SafeRelease(&m_brightnessFence12);
    SafeRelease(&m_brightnessSignalQueue12);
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
void GpuBackend::PollGameFrameBrightness() noexcept {
    if (!m_copyGameFrame || !m_gameFrameSource.Ready()) return;
    if (++m_brightnessPollCounter < 15u) return;
    m_brightnessPollCounter = 0;
    PollBrightnessD3D12();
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

void GpuBackend::RetryBrightnessSignal() noexcept {
    if (!m_brightnessSignalQueue12) return;
    if (m_brightnessFence12->GetCompletedValue() >= m_brightnessFenceValue12 ||
        SUCCEEDED(m_brightnessSignalQueue12->Signal(m_brightnessFence12, m_brightnessFenceValue12)))
        SafeRelease(&m_brightnessSignalQueue12);
}

// 先读回已完成的采样，再提交下一次复制，不阻塞渲染线程。
// Read the last completed sample before submitting another copy without blocking rendering.
void GpuBackend::PollBrightnessD3D12() noexcept {
    RetryBrightnessSignal();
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

    // 行距与总字节数必须取 GetCopyableFootprints 的对齐值：D3D12 要求行距 256 字节对齐。
    // Row pitch and total bytes must come from GetCopyableFootprints: D3D12 requires 256-byte pitch alignment.
    // 手工按 width*4 计算会让复制失败或越界写（FP16 还会低估总字节数）。
    // A hand-computed width*4 pitch makes the copy fail or overrun (FP16 also underestimates the total bytes).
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

    // 亮度复制使用独立的命令分配器/命令列表/围栏。
    // Brightness copies use a dedicated command allocator/list/fence.
    // 不借用帧槽（帧槽受 m_slotFenceValues 保护，借用会重置仍在 GPU 执行的命令列表）。
    // They never borrow a frame slot (guarded by m_slotFenceValues; borrowing could reset a command list still executing on the GPU).
    // 也不推进 m_nextSlot 或共享 m_nextFenceValue。
    // They never advance m_nextSlot or the shared m_nextFenceValue.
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
    if (FAILED(list->Close())) {
        SafeRelease(&m_brightnessCmdList12);
        return;
    }
    ID3D12CommandList* lists[] = { list };
    queue->ExecuteCommandLists(1, lists);

    // 信号失败时只在原队列补发围栏，禁止重复提交复制或提前重置分配器。
    // Retry only the fence on the original queue. Never resubmit the copy or reset the allocator early.
    m_brightnessFenceValue12 += 1;
    if (FAILED(queue->Signal(m_brightnessFence12, m_brightnessFenceValue12))) {
        queue->AddRef();
        m_brightnessSignalQueue12 = queue;
    }
    m_brightnessCopyPending12 = true;
}

// 色彩空间可在不重建交换链时切换。按需保留两种目标格式的管线和图层，直到绑定释放。
// A color-space switch can keep the same swap chain. Keep each format's pipelines and layer targets
// alive until the binding retires, even when an earlier frame is still in flight.
rendering::GpuDraw12* GpuBackend::EnsureDraw12(bool hdrPq) {
    auto& draw = hdrPq ? m_hdrDraw12 : m_nativeDraw12;
    const auto format = hdrPq ? DXGI_FORMAT_B8G8R8A8_UNORM : m_format;
    if (!draw.Ready() && !draw.Initialize(m_d3d12Device, format, kFrameSlots)) return nullptr;
    return &draw;
}

// 每个槽位都必须等自己的围栏完成。只有自行提交时才能在录制前判断队列是否切换。
// Every slot needs its own completed fence. Only host submissions know the execution queue at recording time.
std::size_t GpuBackend::AvailableSlot(bool queueChanged) noexcept {
    if (!m_fence || m_completionSignalPending || PendingUiList()) return kFrameSlots;
    const UINT64 completed = m_fence->GetCompletedValue();
    if (completed == UINT64_MAX) {
        m_gpuSubmitFailed.store(true, std::memory_order_release);
        return kFrameSlots;
    }
    for (std::size_t i = 0; i < kFrameSlots; ++i)
        if (completed >= m_slotFenceValues[i]) m_previews[i].reset();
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

// 只比较实际执行游戏列表的队列。换队列时先排入等待，保证共享图集和围栏值按提交顺序更新。
// Compare actual game execution queues only. Order shared atlas updates and fence values before switching queues.
bool GpuBackend::PrepareUiQueue(ID3D12CommandQueue* queue) noexcept {
    if (!m_lastSubmitQueue || queue == m_lastSubmitQueue ||
        m_fence->GetCompletedValue() >= m_nextFenceValue ||
        SameCanonicalComIdentity(queue, m_lastSubmitQueue)) return true;

    ++m_audit.uiQueueWaits;
    const HRESULT hr = queue->Wait(m_fence, m_nextFenceValue);
    if (SUCCEEDED(hr)) return true;

    // 游戏列表已封口，不能撤回绘制。仅当 GPU 拒绝等待时才同步等候此前已提交的信号。
    // A closed game list cannot be edited. Only block on the prior signal if the GPU rejects the queued wait.
    LogWarn("native_ui_queue_wait_failed=0x%08X", static_cast<unsigned>(hr));
    if (SUCCEEDED(m_d3d12Device->GetDeviceRemovedReason()) &&
        SUCCEEDED(m_fence->SetEventOnCompletion(m_nextFenceValue, nullptr))) return true;
    m_gpuSubmitFailed.store(true, std::memory_order_release);
    return false;
}

// 只有原始 ExecuteCommandLists 返回后才在实际队列上标记完成。重置或关闭失败意味着录制已取消。
// Signal on the actual queue only after the original ExecuteCommandLists. Reset or failed Close cancels recording.
bool GpuBackend::FinishUiList(ID3D12CommandList* list, ID3D12CommandQueue* queue) noexcept {
    if (!list || PendingUiList() != list) return false;
    const auto slot = m_inlineSlot;
    m_inlineList.store(nullptr, std::memory_order_release);
    if (!queue) {
        m_discardedRecording = true;
        return false;
    }
    if (queue != m_lastSubmitQueue) {
        queue->AddRef();
        SafeRelease(&m_lastSubmitQueue);
        m_lastSubmitQueue = queue;
    }
    const auto value = ++m_nextFenceValue;
    m_slotFenceValues[slot] = value;
    m_nextSlot = (slot + 1) % kFrameSlots;
    m_completionSignalPending = FAILED(queue->Signal(m_fence, value));
    if (m_completionSignalPending || FAILED(m_d3d12Device->GetDeviceRemovedReason())) {
        m_gpuSubmitFailed.store(true, std::memory_order_release);
        LogError("native_ui_fence_failed=1");
        return false;
    }
    ++m_audit.frames;
    if (m_inlineDrawn) ++m_audit.drawnFrames; else ++m_audit.emptyFrames;
    FrameCaptureService::Instance().OnListExecuted(list, queue);
    PollGameFrameBrightness();
    return m_inlineDrawn;
}

bool GpuBackend::SubmitD3D12(const PresentTarget& present,
                                 const rendering::GpuDrawBatch& nativeBatch, bool clearTarget) {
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

    // 无绘制实例、无需清屏且未请求游戏帧拷贝时，直接跳过 GPU 提交（避免 HDR PQ 下对代理交换链后台缓冲做无意义的拷贝与回写）
    // Skip GPU submission when there are no draw instances, no clear request, and no game-frame copy demand (avoids pointless HDR PQ back-buffer copy/composite on proxy swap chains)
    const bool wantUiCapture = present.uiList != nullptr &&
                               (FrameCaptureService::Instance().HasPendingDemand(CRIMSON_CAPTURE_SOURCE_GAME_UI) ||
                                FrameCaptureService::Instance().HasPendingDemand(CRIMSON_CAPTURE_SOURCE_ALL_UI));
    const auto page = ModRegistry::Instance().GetActiveCustomPage();
    auto preview = present.uiList && page.active ? page.texture : nullptr;
    const bool late = &nativeBatch == &m_overlayBatch && !m_excludedBatch.Instances().empty();
    if (!preview && !late && !clearTarget && nativeBatch.Instances().empty() && !m_copyGameFrame &&
        !nativeBatch.GameFrameRequested() && !wantUiCapture) {
        ++m_audit.frames;
        ++m_audit.emptyFrames;
        return true;
    }

    // 交换链队列可能仅负责呈现。游戏列表在 ExecuteCommandLists 时才确定执行队列。
    // The swap chain queue may only present. A game list gets its execution queue at ExecuteCommandLists.
    const bool queueChanged = !present.uiList && activeQueue != m_lastSubmitQueue &&
        !SameCanonicalComIdentity(activeQueue, m_lastSubmitQueue);
    const auto slot = AvailableSlot(queueChanged);
    if (slot == kFrameSlots) return false;

    if ((!swapChain && !(present.uiList && present.uiColor)) || !m_rtvHeap || !present.Current("acquire")) return false;
    const UINT bbIndex = present.index;
    // 取消的命令列表可能已更新图集上传状态。仅在之前的工作完成后重建绘制缓存。
    // Recording can update atlas upload state before execution. Retire older GPU work
    // before discarding caches from a cancelled list, without waiting on Present.
    if (m_discardedRecording) {
        if (!IsD3D12GpuIdle()) return false;
        m_nativeDraw12 = {};
        m_hdrDraw12 = {};
        for (auto& excluded : m_excludedDraw) excluded = {};
        const bool copyRequested = m_copyGameFrame;
        ReleaseGameFrameTexture();
        m_copyGameFrame = copyRequested;
        m_discardedRecording = false;
    }
    // RTV 堆按上限预留，索引上限用堆容量而不是本链缓冲数
    // The RTV heap is sized to the cap, so the index bound follows the heap capacity rather than this chain's buffer count
    if (bbIndex >= kMaxBackBuffers) return false;
    // 游戏负责自己列表中附件的 GPU 生命周期。附件可能就是后台缓冲，录制后不能留在帧槽中。
    // The game owns attachment lifetime through execution of its list. Never cache a potential back buffer in a frame slot.
    struct BackBufferRef {
        ID3D12Resource* p = nullptr;
        ~BackBufferRef() { if (p) p->Release(); }
    } bbRef;
    if (!present.uiColor && (FAILED(swapChain->GetBuffer(bbIndex, __uuidof(ID3D12Resource),
        reinterpret_cast<void**>(&bbRef.p))) || !bbRef.p))
        return false;

    if (!present.Current("record")) return false;
    auto* draw = EnsureDraw12(hdrPq);
    if (!draw) return false;
    auto* alloc = m_allocators[slot];
    auto* list = present.uiList ? present.uiList : m_cmdLists[slot];
    if (present.uiList) {
        if (!present.uiColor || clearTarget) return false;
    } else if (FAILED(alloc->Reset()) || FAILED(list->Reset(alloc, nullptr))) return false;

    // 资源状态屏障辅助 lambda：状态相同则跳过，避免冗余屏障
    // Resource-state barrier helper lambda: skips no-op transitions to avoid redundant barriers
    auto barrier = [&](ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        if (before == after) return;
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = { res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after };
        list->ResourceBarrier(1, &b);
    };

    auto* bb = present.uiColor ? present.uiColor : bbRef.p;
    const auto initial = present.uiColor ? present.uiState : D3D12_RESOURCE_STATE_PRESENT;
    // 以命令槽 slot 作为 RTV 描述符下标（而非后台缓冲序号 bbIndex）：两条交换链并行交错提交时，
    // slot 受 m_slotFenceValues[slot] 严格保护，绝不会覆盖在途命令列表引用的 RTV 描述符。
    // Index the RTV heap by command slot instead of back-buffer index: when two swap chains submit
    // interleaved work, slot is strictly guarded by m_slotFenceValues[slot], so an in-flight command
    // list's RTV descriptor can never be overwritten.
    auto rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += static_cast<SIZE_T>(slot) * m_rtvStride;
    D3D12_RENDER_TARGET_VIEW_DESC view{};
    view.Format = m_format;
    view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    m_d3d12Device->CreateRenderTargetView(bb, present.uiColor ? &view : nullptr, rtv);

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
    const bool wantsGameFrameCopy = m_copyGameFrame || nativeBatch.GameFrameRequested();
    const bool capture = wantsGameFrameCopy && EnsureGameFrameTexture() && m_gameFrameSource.d3d12 &&
        m_gameFrameSource.format == wantedCopyFormat;
    // 副本格式与后台缓冲不同（HDR PQ + R10G10B10A2）时不能 CopyResource，采集改用转换 pass。
    // When the copy format differs from the back buffer (HDR PQ + R10G10B10A2) CopyResource cannot be used;
    // the capture goes through the conversion pass instead.
    const bool convertCapture = capture && wantedCopyFormat != m_format;
    if (capture || hdrPq) {
        barrier(bb, initial, D3D12_RESOURCE_STATE_COPY_SOURCE);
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
        barrier(bb, initial, D3D12_RESOURCE_STATE_RENDER_TARGET);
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
    // 若有已请求的 GAME_UI 截图或帧流，在绘制 Crimson Mod Menu 与模组叠加层之前从当前目标拷贝
    // When GAME_UI screenshot or frame stream demand is active, copy before drawing Crimson Mod Menu and mod overlays
    if (present.uiList && FrameCaptureService::Instance().HasPendingDemand(CRIMSON_CAPTURE_SOURCE_GAME_UI)) {
        LARGE_INTEGER qpc{};
        QueryPerformanceCounter(&qpc);
        FrameCaptureService::Instance().RecordCapture(
            m_d3d12Device, list, bb, D3D12_RESOURCE_STATE_RENDER_TARGET, CRIMSON_CAPTURE_SOURCE_GAME_UI,
            static_cast<std::uint32_t>(mode), m_sdrWhiteNits, static_cast<std::uint64_t>(m_audit.frames + 1),
            static_cast<std::uint64_t>(qpc.QuadPart));
    }
    auto copyPage = [&]() {
        auto* image = preview->texture.Get();
        const auto src = image->GetDesc();
        const auto dst = bb->GetDesc();
        Microsoft::WRL::ComPtr<ID3D12Device> owner;
        if (image != bb && src.Width == dst.Width && src.Height == dst.Height && src.Format == dst.Format &&
            dst.MipLevels == 1 && dst.DepthOrArraySize == 1 && dst.SampleDesc.Count == 1 &&
            SUCCEEDED(image->GetDevice(IID_PPV_ARGS(&owner))) && owner.Get() == m_d3d12Device) {
            barrier(bb, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_DEST);
            list->CopyResource(bb, image);
            // HDR 合成从场景副本取底图，普通预览也要同步该副本，避免后绘的控件覆盖预览。
            // HDR composition reads the scene copy. Keep it in sync for an included preview under page controls.
            if (hdrPq && !page.excludeCapture) {
                barrier(m_sceneTex, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
                list->CopyResource(m_sceneTex, image);
                barrier(m_sceneTex, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            }
            barrier(bb, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_RENDER_TARGET);
            m_previews[slot] = std::move(preview);
        }
    };
    if (preview && !page.excludeCapture)
        copyPage();
    const bool recorded = draw->Record(list, static_cast<unsigned>(slot), target, m_width, m_height,
                                       nativeBatch, white, gameFrame);
    if (!recorded) {
        m_discardedRecording = true;
        if (!present.uiList) {
            list->Close();
            return false;
        }
        if (hdrPq) barrier(m_overlayTex, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    auto composite = [&]() {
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
    };
    if (hdrPq && recorded)
        composite();
    // 若有已请求的 ALL_UI 截图或帧流，在恢复资源状态前从当前已合成的目标拷贝
    // When ALL_UI screenshot or frame stream demand is active, copy from the composed target before restoring state
    if (present.uiList && FrameCaptureService::Instance().HasPendingDemand(CRIMSON_CAPTURE_SOURCE_ALL_UI)) {
        LARGE_INTEGER qpc{};
        QueryPerformanceCounter(&qpc);
        FrameCaptureService::Instance().RecordCapture(
            m_d3d12Device, list, bb, D3D12_RESOURCE_STATE_RENDER_TARGET, CRIMSON_CAPTURE_SOURCE_ALL_UI,
            static_cast<std::uint32_t>(mode), m_sdrWhiteNits, static_cast<std::uint64_t>(m_audit.frames + 1),
            static_cast<std::uint64_t>(qpc.QuadPart));
    }
    // 排除层使用独立批次和帧槽缓冲，屏幕可见且不进入任何捕获源。
    // Excluded layers use separate batch buffers and appear on screen after every capture source.
    if (preview && page.excludeCapture)
        copyPage();
    bool lateDrawn = false;
    if (late && m_excludedBatch.AcceptedAll()) {
        auto& excluded = m_excludedDraw[hdrPq ? 1 : 0];
        if (excluded.Ready() ||
            excluded.Initialize(m_d3d12Device, hdrPq ? DXGI_FORMAT_B8G8R8A8_UNORM : m_format, kFrameSlots)) {
            if (hdrPq) {
                barrier(bb, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
                barrier(m_sceneTex, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
                list->CopyResource(m_sceneTex, bb);
                barrier(m_sceneTex, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                barrier(bb, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
                barrier(m_overlayTex, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                        D3D12_RESOURCE_STATE_RENDER_TARGET);
                constexpr float empty[4]{};
                list->ClearRenderTargetView(target, empty, 0, nullptr);
            }
            lateDrawn = excluded.Record(list, static_cast<unsigned>(slot), target, m_width, m_height,
                                        m_excludedBatch, white, gameFrame);
            if (hdrPq)
                composite();
        }
    }
    barrier(bb, D3D12_RESOURCE_STATE_RENDER_TARGET, initial);
    // 此处已经是游戏列表末尾。只恢复资源状态，原始 Close 和提交都归游戏所有。
    // At the end of the game list restore resource states only. The game owns Close and execution.
    if (present.uiList) {
        m_inlineSlot = slot;
        m_inlineDrawn = (recorded && hasInstances) || lateDrawn || m_previews[slot] != nullptr;
        m_inlineList.store(list, std::memory_order_release);
        return recorded || m_inlineDrawn;
    }
    if (FAILED(list->Close())) {
        m_gpuSubmitFailed.store(true, std::memory_order_release);
        return false;
    }

    ID3D12CommandList* lists[] = { list };
    if (!present.Current("execute")) {
        m_discardedRecording = true;
        return false;
    }
    activeQueue->ExecuteCommandLists(1, lists);
    {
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
    const unsigned targetBit = 1u << ((present.native ? 1 : 0) | (present.perBuffer ? 2 : 0));
    if (hasInstances && !(m_loggedTargets & targetBit)) {
        m_loggedTargets |= targetBit;
        LogInfo("present_first_draw=1; chain=%s; source=%s; revision=%llu; index=%u",
                present.native ? "inner" : "app", present.Source(),
                static_cast<unsigned long long>(present.revision), bbIndex);
    }
    PollGameFrameBrightness();
    return true;
}

// 只复用相同输出的资源。原生列表的绘制目标由游戏提供，旧交换链指针永不解引用。
// Reuse resources only for the same output. Game lists supply the target and never dereference a retired chain.
bool GpuBackend::MatchesOutput(const PresentTarget& target, DXGI_FORMAT format) const noexcept {
    const auto& desc = target.display;
    return m_bound && !IsGpuSubmitFailed() && target.chain == m_swapChain &&
        target.queue.Get() == m_d3d12Queue && desc.OutputWindow == m_hwnd &&
        desc.BufferDesc.Width == m_width && desc.BufferDesc.Height == m_height &&
        desc.BufferDesc.Format == m_displayFormat && desc.BufferCount == m_bufferCount && format == m_format;
}

bool GpuBackend::HasFreeUiSlot() noexcept {
    return !PendingUiList() && (!m_discardedRecording || IsD3D12GpuIdle()) &&
        AvailableSlot(false) != kFrameSlots;
}

bool GpuBackend::SwapChainMatchesBinding(IDXGISwapChain* swapChain) const {
    DXGI_SWAP_CHAIN_DESC desc{};
    if (!swapChain || FAILED(swapChain->GetDesc(&desc))) return false;
    return desc.BufferDesc.Width == m_width && desc.BufferDesc.Height == m_height &&
        desc.BufferDesc.Format == m_displayFormat && desc.BufferCount == m_bufferCount;
}

// 该交换链能否直接沿用当前绑定，不触发重绑
// Whether this swap chain can reuse the current binding without a rebind
bool GpuBackend::CanSubmitOn(IDXGISwapChain* swapChain) const {
    if (!m_bound || !swapChain || IsGpuSubmitFailed()) return false;
    if (!SwapChainMatchesBinding(swapChain)) return false;
    // 同一条链直接复用；换成另一条链（帧生成原生链）时按当前后端核对设备身份，避免持有链 A 的设备却为链 B 创建 RTV。
    // Reuse straight away for the same chain; when another chain (the frame-generation native one) is used, verify the device
    // identity for the active backend, so a device bound to chain A never creates RTVs for chain B.
    if (CanonicalComIdentityToken(swapChain) == m_boundChainIdentity) return true;
    ID3D12Device* device = nullptr;
    if (FAILED(swapChain->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(&device))) || !device)
        return false;
    UnwrapStreamlineInterfaceInPlace(device);
    const bool sameDevice = m_d3d12Device && SameCanonicalComIdentity(device, m_d3d12Device);
    device->Release();
    return sameDevice;
}

// 首次录制叠加层时初始化渲染器门面与原生绘制对象；失败不锁定，下一帧重试
// Initialize the renderer facade and the native draw objects on the first overlay record; a failure is not latched and is retried on the next frame
bool GpuBackend::EnsureOverlayPipeline(HMODULE selfModule) {
    if (m_nativeDraw12.Ready() || m_hdrDraw12.Ready()) {
        m_overlayPipelineWarned = false;
        return true;
    }
    bool facadeReady = m_overlayPipelineAttempted;
    if (!facadeReady) {
        facadeReady = OverlayRenderer::Instance().Initialize(selfModule);
        m_overlayPipelineAttempted = facadeReady;
    }
    const bool ready = facadeReady && EnsureDraw12(GetColorMode() == 2) != nullptr;
    if (!ready) {
        if (!m_overlayPipelineWarned) {
            m_overlayPipelineWarned = true;
            LogWarn("Native overlay drawing unavailable (D3D12); retrying next frame");
        }
        return false;
    }
    m_overlayPipelineWarned = false;
    LogInfo("Native overlay drawing ready (D3D12)");
    return true;
}

bool GpuBackend::SubmitNativeHud(const PresentTarget& present, bool clearTarget) {
    auto* swapChain = present.chain;
    if (!m_bound || (!present.uiList && !SwapChainMatchesBinding(swapChain))) return false;
    LARGE_INTEGER start{}, frequency{};
    const bool measure = Diagnostics::Instance().Enabled() && QueryPerformanceFrequency(&frequency) &&
                         frequency.QuadPart > 0 && QueryPerformanceCounter(&start);
    auto* font = ui::GetCompactHudFont();
    if (!font && !clearTarget) return false;
    if (!m_nativeHudAttempted) {
        m_nativeHudAttempted = true;
        if (EnsureDraw12(GetColorMode() == 2) != nullptr) LogInfo("Native D3D12 compact performance overlay ready");
    }
    if (!m_nativeDraw12.Ready() && !m_hdrDraw12.Ready()) return false;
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
    m_copyGameFrame = m_nativeHudBatch.GameFrameRequested() && EnsureGameFrameTexture();
    const bool submitted = SubmitD3D12(present, m_nativeHudBatch, clearTarget);
    if (submitted && measure) {
        LARGE_INTEGER end{};
        if (QueryPerformanceCounter(&end))
            Diagnostics::Instance().RecordOverlayCallback(kHostModId, "host", end.QuadPart - start.QuadPart,
                                                         frequency.QuadPart);
    }
    return submitted;
}

// 渲染一帧并提交：菜单回调录制进 GPU 批次，由 D3D12 原生命令列表一次提交
// Render and submit one frame: the menu callback records into a GPU batch submitted in one D3D12 command list
bool GpuBackend::RenderAndSubmit(
    const PresentTarget& present, HMODULE selfModule, const PresentRenderCallback& renderCb) {
    auto* swapChain = present.chain;
    auto* perFrameQueue = present.presentQueue ? present.presentQueue.Get() : present.queue.Get();
    if (!m_bound || !renderCb || m_width == 0 || m_height == 0 || IsGpuSubmitFailed()) return false;
    // 选择附件和提交之间游戏可能已调整分辨率。只跳过不匹配的帧，下一帧重新取游戏尺寸。
    // Resolution can change between selection and submission. Skip only the mismatched frame and resample next frame.
    if (!present.uiList && !SwapChainMatchesBinding(swapChain)) return false;
    if (present.uiColor) {
        const auto color = present.uiColor->GetDesc();
        if (color.Width != m_width || color.Height != m_height) return false;
    }

    if (present.allowPresentLayers && swapChain && ModRegistry::Instance().HasPresentLayers() &&
        (!present.perBuffer || present.chain3->GetCurrentBackBufferIndex() == present.index)) {
        if (!present.Current("callback")) return false;
        ModRegistry::Instance().RenderPresentLayers({sizeof(CrimsonPresentFrame), 0, swapChain, perFrameQueue});
    }
    if (nativeOnlyFrame) return true;
    if (nativeHudOnlyFrame && m_colorMode < 1.5f) {
        // 只有紧凑性能叠加层需要绘制：真的画上去了才算已提交，字体未就绪时不谎报。
        // Only the compact performance overlay wants to draw: report submitted only when it really drew, and never
        // claim a submission while the font is not ready.
        return SubmitNativeHud(present);
    }

    m_copyGameFrame = false;
    const std::shared_ptr<rendering::FontStack> fonts =
        cmm::FontStackCache::Instance().Get(cmm::I18nManager::Instance().GetActiveLanguage());
    if (!fonts || fonts->Size() == 0) return false;
    if (!EnsureOverlayPipeline(selfModule)) return false;

    m_overlayBatch.Begin(fonts->Font(0));
    m_overlayBatch.SetFonts(fonts.get());
    const float width = static_cast<float>(m_width);
    const float height = static_cast<float>(m_height);
    m_overlaySurface.Attach(&m_overlayBatch, fonts.get(), m_width, m_height);
    m_excludedBatch.Begin(fonts->Font(0));
    m_excludedBatch.SetFonts(fonts.get());
    m_excludedSurface.Attach(&m_excludedBatch, fonts.get(), m_width, m_height);
    m_overlaySurface.excludedTarget = &m_excludedSurface;
    renderCb(&m_overlaySurface, width, height);
    m_overlaySurface.excludedTarget = nullptr;
    m_excludedSurface.Detach();
    m_overlaySurface.Detach();

    if (!m_overlayBatch.AcceptedAll()) {
        LogError("Overlay GPU batch rejected (instances=%zu); overlay frame dropped",
                 m_overlayBatch.Instances().size());
        return false;
    }
    m_copyGameFrame = (m_overlayBatch.GameFrameRequested() || m_excludedBatch.GameFrameRequested() ||
                       m_autoOpacityDemand.load(std::memory_order_acquire)) &&
                      EnsureGameFrameTexture();

    return SubmitD3D12(present, m_overlayBatch);
}

// cmm::hook 命名空间结束
// End of namespace cmm::hook
}
