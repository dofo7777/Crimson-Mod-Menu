#include "cmm_present_backend.h"
#include "../cmm_overlay_renderer.h"
#include "../../core/cmm_log.h"

#include <d3dcompiler.h>
#include <dxgi1_2.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace cmm::hook {
namespace {

template <typename T>
void SafeRelease(T** pp) {
    if (pp && *pp) {
        (*pp)->Release();
        *pp = nullptr;
    }
}

// 全屏合成着色器（支持 SDR sRGB / scRGB / HDR10 PQ Full & Studio）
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

} // namespace

bool IsSupportedPresentColorSpace(DXGI_COLOR_SPACE_TYPE colorSpace) noexcept {
    return colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 ||
           colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 ||
           colorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ||
           colorSpace == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020;
}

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
            const float nits = static_cast<float>(lvl.SDRWhiteLevel) * 80.0f / 1000.0f;
            if (std::isfinite(nits) && nits >= 20.0f && nits <= 1000.0f) {
                *outNits = nits;
                return true;
            }
        }
    }
    return false;
}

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

std::uintptr_t CanonicalComIdentityToken(IUnknown* obj) {
    if (!obj) return 0;
    IUnknown* id = nullptr;
    if (FAILED(obj->QueryInterface(IID_IUnknown, reinterpret_cast<void**>(&id))) || !id) return 0;
    const auto token = reinterpret_cast<std::uintptr_t>(id);
    id->Release();
    return token;
}

bool SameCanonicalComIdentity(IUnknown* left, IUnknown* right) {
    if (!left || !right) return false;
    const auto l = CanonicalComIdentityToken(left);
    const auto r = CanonicalComIdentityToken(right);
    return l != 0 && l == r;
}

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

void PresentBackend::ReleaseSoftwareDib() {
    OverlayRenderer::Instance().Release();
    SafeRelease(&m_d2dTarget);
    if (m_dibDc && m_dibPrevObj) SelectObject(m_dibDc, m_dibPrevObj);
    if (m_dibBitmap) DeleteObject(m_dibBitmap);
    if (m_dibDc) DeleteDC(m_dibDc);
    m_dibDc = nullptr;
    m_dibBitmap = nullptr;
    m_dibPrevObj = nullptr;
    m_dibPixels = nullptr;
    m_dibStride = 0;
}

bool PresentBackend::IsD3D12GpuIdle() const noexcept {
    if (!m_isD3D12 || !m_fence || m_nextFenceValue == 0) return true;
    const UINT64 completed = m_fence->GetCompletedValue();
    // 设备被移除时 GetCompletedValue 返回 UINT64_MAX，视为可立即释放
    return completed >= m_nextFenceValue;
}

void PresentBackend::WaitD3D12Idle() {
    if (!m_fence || !m_fenceEvent || m_nextFenceValue == 0) return;
    if (m_fence->GetCompletedValue() < m_nextFenceValue) {
        if (SUCCEEDED(m_fence->SetEventOnCompletion(m_nextFenceValue, m_fenceEvent))) {
            WaitForSingleObject(m_fenceEvent, 500);
        }
    }
}

bool PresentBackend::TryReleaseGpuResourcesWithoutWait() {
    if (!m_bound) return true;
    if (m_isD3D12 && !IsD3D12GpuIdle()) return false;
    ReleaseGpuResources(false);
    return true;
}

void PresentBackend::ReleaseGpuResources(bool waitForGpu) {
    if (m_isD3D12 && waitForGpu) {
        WaitD3D12Idle();
    }
    ReleaseGpuD2dTarget();
    ReleaseSoftwareDib();

    for (auto& bb : m_backBuffers) SafeRelease(&bb);
    for (std::size_t i = 0; i < kFrameSlots; ++i) {
        if (m_uploadBuffers[i] && m_uploadMapped[i]) m_uploadBuffers[i]->Unmap(0, nullptr);
        m_uploadMapped[i] = nullptr;
        SafeRelease(&m_uploadBuffers[i]);
        SafeRelease(&m_cmdLists[i]);
        SafeRelease(&m_allocators[i]);
        m_slotFenceValues[i] = 0;
    }
    SafeRelease(&m_sceneTex);
    SafeRelease(&m_overlayTex);
    SafeRelease(&m_srvHeap);
    SafeRelease(&m_psoOverwrite);
    SafeRelease(&m_psoBlend);
    SafeRelease(&m_rootSig);
    SafeRelease(&m_rtvHeap);
    SafeRelease(&m_fence);
    if (m_fenceEvent) { CloseHandle(m_fenceEvent); m_fenceEvent = nullptr; }
    SafeRelease(&m_d3d12Queue);
    SafeRelease(&m_d3d12Device);

    for (auto& rtv : m_d3d11Rtvs) SafeRelease(&rtv);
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
    SafeRelease(&m_d3d11Ctx);
    SafeRelease(&m_d3d11Device);

    SafeRelease(&m_swapChain3);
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

void PresentBackend::ReleaseAll() {
    ReleaseGpuResources(true);
    SafeRelease(&m_dwriteFactory);
    SafeRelease(&m_d2dFactory);
}

void PresentBackend::ConfigureColorSpace(DXGI_FORMAT fmt, HWND wnd,
                                         DXGI_COLOR_SPACE_TYPE hintedColorSpace, bool colorSpaceHintValid) {
    m_format = fmt;
    m_colorMode = 0.0f;
    m_studioRange = 0.0f;
    m_sdrWhiteNits = 200.0f;

    DXGI_COLOR_SPACE_TYPE cs = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    if (colorSpaceHintValid && IsSupportedPresentColorSpace(hintedColorSpace)) {
        cs = hintedColorSpace;
    } else if (fmt == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        cs = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
    } else if (fmt == DXGI_FORMAT_R10G10B10A2_UNORM) {
        cs = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    }

    if (cs == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709) {
        m_colorMode = 1.0f;
        QueryMonitorSdrWhiteNits(wnd, &m_sdrWhiteNits);
    } else if (cs == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ||
               cs == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020) {
        m_colorMode = 2.0f;
        m_studioRange = (cs == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020) ? 1.0f : 0.0f;
        QueryMonitorSdrWhiteNits(wnd, &m_sdrWhiteNits);
    }
}

void PresentBackend::ReleaseGpuD2dTarget() {
    if (m_gpuD2dTarget) {
        OverlayRenderer::Instance().Release();
        SafeRelease(&m_gpuD2dTarget);
    }
    SafeRelease(&m_gpuD3d11Query);
    SafeRelease(&m_gpuD3d11Tex);
    SafeRelease(&m_gpuD3d11Ctx);
    SafeRelease(&m_gpuD3d11Device);
    m_gpuOverlayActive = false;
    m_gpuOverlayAttempted = false;
}

bool PresentBackend::EnsureGpuD2dTarget(HMODULE selfModule) {
    if (m_gpuOverlayActive && m_gpuD2dTarget) return true;
    if (!m_isD3D12 || !m_d3d12Device || !m_srvHeap || m_width == 0 || m_height == 0) return false;
    if (m_gpuOverlayAttempted) return false;
    m_gpuOverlayAttempted = true;

    if (!m_d2dFactory) {
        D2D1_FACTORY_OPTIONS opts{};
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, __uuidof(ID2D1Factory),
                                     &opts, reinterpret_cast<void**>(&m_d2dFactory)))) {
            return false;
        }
    }
    if (!m_dwriteFactory) {
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(&m_dwriteFactory)))) {
            return false;
        }
    }

    const LUID targetLuid = m_d3d12Device->GetAdapterLuid();
    IDXGIFactory1* factory = nullptr;
    IDXGIAdapter1* matchedAdapter = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) && factory) {
        for (UINT i = 0;; ++i) {
            IDXGIAdapter1* cand = nullptr;
            if (factory->EnumAdapters1(i, &cand) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_ADAPTER_DESC1 ad{};
            if (SUCCEEDED(cand->GetDesc1(&ad)) &&
                ad.AdapterLuid.LowPart == targetLuid.LowPart &&
                ad.AdapterLuid.HighPart == targetLuid.HighPart) {
                matchedAdapter = cand;
                break;
            }
            cand->Release();
        }
        factory->Release();
    }
    if (!matchedAdapter) {
        LogWarn("GPU D2D init skipped: matching DXGI adapter not found; falling back to software DIB");
        return false;
    }

    static constexpr D3D_FEATURE_LEVEL kLevels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL gotLevel = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(
        matchedAdapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        kLevels, 2, D3D11_SDK_VERSION,
        &m_gpuD3d11Device, &gotLevel, &m_gpuD3d11Ctx);
    matchedAdapter->Release();
    if (FAILED(hr) || !m_gpuD3d11Device || !m_gpuD3d11Ctx) {
        LogWarn("GPU D2D init skipped: D3D11CreateDevice failed (hr=0x%08X); falling back to software DIB",
                static_cast<unsigned>(hr));
        ReleaseGpuD2dTarget();
        m_gpuOverlayAttempted = true;
        return false;
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = m_width;
    td.Height = m_height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    td.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
    hr = m_gpuD3d11Device->CreateTexture2D(&td, nullptr, &m_gpuD3d11Tex);
    if (FAILED(hr) || !m_gpuD3d11Tex) {
        LogWarn("GPU D2D init skipped: CreateTexture2D shared failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuD2dTarget();
        m_gpuOverlayAttempted = true;
        return false;
    }

    IDXGIResource1* dxgiRes = nullptr;
    HANDLE sharedHandle = nullptr;
    if (SUCCEEDED(m_gpuD3d11Tex->QueryInterface(__uuidof(IDXGIResource1), reinterpret_cast<void**>(&dxgiRes))) && dxgiRes) {
        hr = dxgiRes->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &sharedHandle);
        dxgiRes->Release();
    } else {
        hr = E_NOINTERFACE;
    }
    if (FAILED(hr) || !sharedHandle) {
        LogWarn("GPU D2D init skipped: CreateSharedHandle failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuD2dTarget();
        m_gpuOverlayAttempted = true;
        return false;
    }

    ID3D12Resource* sharedD3d12Tex = nullptr;
    hr = m_d3d12Device->OpenSharedHandle(sharedHandle, __uuidof(ID3D12Resource), reinterpret_cast<void**>(&sharedD3d12Tex));
    CloseHandle(sharedHandle);
    if (FAILED(hr) || !sharedD3d12Tex) {
        LogWarn("GPU D2D init skipped: D3D12 OpenSharedHandle failed (hr=0x%08X)", static_cast<unsigned>(hr));
        ReleaseGpuD2dTarget();
        m_gpuOverlayAttempted = true;
        return false;
    }

    IDXGISurface* dxgiSurface = nullptr;
    hr = m_gpuD3d11Tex->QueryInterface(__uuidof(IDXGISurface), reinterpret_cast<void**>(&dxgiSurface));
    if (FAILED(hr) || !dxgiSurface) {
        sharedD3d12Tex->Release();
        ReleaseGpuD2dTarget();
        m_gpuOverlayAttempted = true;
        return false;
    }

    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_HARDWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    hr = m_d2dFactory->CreateDxgiSurfaceRenderTarget(dxgiSurface, &props, &m_gpuD2dTarget);
    dxgiSurface->Release();
    if (FAILED(hr) || !m_gpuD2dTarget) {
        LogWarn("GPU D2D init skipped: CreateDxgiSurfaceRenderTarget failed (hr=0x%08X)", static_cast<unsigned>(hr));
        sharedD3d12Tex->Release();
        ReleaseGpuD2dTarget();
        m_gpuOverlayAttempted = true;
        return false;
    }

    D3D11_QUERY_DESC qd{ D3D11_QUERY_EVENT, 0 };
    m_gpuD3d11Device->CreateQuery(&qd, &m_gpuD3d11Query);

    SafeRelease(&m_overlayTex);
    m_overlayTex = sharedD3d12Tex;
    m_overlayTexState = D3D12_RESOURCE_STATE_COMMON;
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;
    srv.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    m_d3d12Device->CreateShaderResourceView(m_overlayTex, &srv, m_srvHeap->GetCPUDescriptorHandleForHeapStart());

    m_gpuD2dTarget->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    m_gpuD2dTarget->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    OverlayRenderer::Instance().Initialize(m_gpuD2dTarget, m_dwriteFactory, selfModule);
    m_gpuOverlayActive = true;
    LogInfo("GPU D2D overlay target initialized (hardware D3D11 shared texture -> D3D12 %ux%u)", m_width, m_height);
    return true;
}

bool PresentBackend::EnsureSoftwareDib(HMODULE selfModule) {
    if (m_d2dTarget && m_dibPixels && m_width > 0 && m_height > 0) return true;
    if (!m_d2dFactory) {
        D2D1_FACTORY_OPTIONS opts{};
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, __uuidof(ID2D1Factory),
                                     &opts, reinterpret_cast<void**>(&m_d2dFactory))))
            return false;
    }
    if (!m_dwriteFactory) {
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(&m_dwriteFactory))))
            return false;
    }

    m_dibDc = CreateCompatibleDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = static_cast<LONG>(m_width);
    bi.bmiHeader.biHeight = -static_cast<LONG>(m_height); // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    m_dibBitmap = CreateDIBSection(m_dibDc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!m_dibDc || !m_dibBitmap || !bits) {
        ReleaseSoftwareDib();
        return false;
    }
    m_dibPixels = static_cast<std::uint8_t*>(bits);
    m_dibStride = m_width * 4u;
    m_dibPrevObj = SelectObject(m_dibDc, m_dibBitmap);

    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f
    );
    if (FAILED(m_d2dFactory->CreateDCRenderTarget(&props, &m_d2dTarget)) || !m_d2dTarget) {
        ReleaseSoftwareDib();
        return false;
    }
    const RECT rc{ 0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height) };
    if (FAILED(m_d2dTarget->BindDC(m_dibDc, &rc))) {
        ReleaseSoftwareDib();
        return false;
    }
    m_d2dTarget->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    m_d2dTarget->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    OverlayRenderer::Instance().Initialize(m_d2dTarget, m_dwriteFactory, selfModule);
    return true;
}

bool PresentBackend::BindD3D12(IDXGISwapChain* swapChain, ID3D12CommandQueue* directQueue,
                               DXGI_COLOR_SPACE_TYPE hintedColorSpace, bool colorSpaceHintValid) {
    if (!swapChain || !directQueue) {
        SafeRelease(&directQueue);
        return false;
    }
    ID3D12Device* dev = nullptr;
    if (FAILED(directQueue->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void**>(&dev))) || !dev) {
        directQueue->Release();
        return false;
    }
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
    m_d3d12Device = dev;
    m_d3d12Queue = directQueue;
    m_swapChain = swapChain;
    swapChain->QueryInterface(__uuidof(IDXGISwapChain3), reinterpret_cast<void**>(&m_swapChain3));
    m_hwnd = GetSwapChainWindow(swapChain);
    m_width = desc.BufferDesc.Width;
    m_height = desc.BufferDesc.Height;
    m_bufferCount = desc.BufferCount;
    ConfigureColorSpace(desc.BufferDesc.Format, m_hwnd, hintedColorSpace, colorSpaceHintValid);

    // 1. RTV Heap + BackBuffers
    D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
    rtvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvDesc.NumDescriptors = m_bufferCount;
    if (FAILED(m_d3d12Device->CreateDescriptorHeap(&rtvDesc, __uuidof(ID3D12DescriptorHeap), reinterpret_cast<void**>(&m_rtvHeap)))) {
        ReleaseGpuResources(false);
        return false;
    }
    m_rtvStride = m_d3d12Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    for (UINT i = 0; i < m_bufferCount; ++i) {
        if (FAILED(swapChain->GetBuffer(i, __uuidof(ID3D12Resource), reinterpret_cast<void**>(&m_backBuffers[i])))) {
            ReleaseGpuResources(false);
            return false;
        }
        D3D12_CPU_DESCRIPTOR_HANDLE h = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += static_cast<SIZE_T>(i) * m_rtvStride;
        m_d3d12Device->CreateRenderTargetView(m_backBuffers[i], nullptr, h);
    }

    // 2. Root Signature + Shaders + PSOs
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
    hr = D3DCompile(kCompositeShaderSource, sizeof(kCompositeShaderSource), "CMMPresent", nullptr, nullptr,
                    "VS", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vs, &errBlob);
    SafeRelease(&errBlob);
    if (SUCCEEDED(hr)) {
        hr = D3DCompile(kCompositeShaderSource, sizeof(kCompositeShaderSource), "CMMPresent", nullptr, nullptr,
                        "PS", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ps, &errBlob);
    }
    SafeRelease(&errBlob);
    if (FAILED(hr) || !vs || !ps) { SafeRelease(&vs); SafeRelease(&ps); ReleaseGpuResources(false); return false; }

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = m_rootSig;
    pso.VS = { vs->GetBufferPointer(), vs->GetBufferSize() };
    pso.PS = { ps->GetBufferPointer(), ps->GetBufferSize() };
    auto& rtBlend = pso.BlendState.RenderTarget[0];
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
        rtBlend.BlendEnable = FALSE;
        hr = m_d3d12Device->CreateGraphicsPipelineState(&pso, __uuidof(ID3D12PipelineState), reinterpret_cast<void**>(&m_psoOverwrite));
    }
    SafeRelease(&vs);
    SafeRelease(&ps);
    if (FAILED(hr)) { ReleaseGpuResources(false); return false; }

    // 3. SRV Heap + Overlay & Scene 纹理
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
    if (FAILED(m_d3d12Device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &texDesc,
                                                      D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                      __uuidof(ID3D12Resource), reinterpret_cast<void**>(&m_overlayTex)))) {
        ReleaseGpuResources(false);
        return false;
    }
    m_overlayTexState = D3D12_RESOURCE_STATE_COPY_DEST;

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
    m_d3d12Device->CreateShaderResourceView(m_overlayTex, &srv, m_srvHeap->GetCPUDescriptorHandleForHeapStart());
    srv.Format = m_format;
    D3D12_CPU_DESCRIPTOR_HANDLE srv1 = m_srvHeap->GetCPUDescriptorHandleForHeapStart();
    srv1.ptr += m_srvStride;
    m_d3d12Device->CreateShaderResourceView(m_sceneTex, &srv, srv1);

    // 4. 逐帧命令分配器、命令列表、上传缓冲区与 Fence
    m_uploadRowPitch = (m_width * 4u + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u);
    const UINT64 uploadBytes = static_cast<UINT64>(m_uploadRowPitch) * m_height;
    D3D12_HEAP_PROPERTIES upHeap{};
    upHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC upDesc{};
    upDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    upDesc.Width = uploadBytes;
    upDesc.Height = 1;
    upDesc.DepthOrArraySize = 1;
    upDesc.MipLevels = 1;
    upDesc.SampleDesc.Count = 1;
    upDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    for (std::size_t i = 0; i < kFrameSlots; ++i) {
        if (FAILED(m_d3d12Device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), reinterpret_cast<void**>(&m_allocators[i]))) ||
            FAILED(m_d3d12Device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_allocators[i], nullptr, __uuidof(ID3D12GraphicsCommandList), reinterpret_cast<void**>(&m_cmdLists[i]))) ||
            FAILED(m_cmdLists[i]->Close()) ||
            FAILED(m_d3d12Device->CreateCommittedResource(&upHeap, D3D12_HEAP_FLAG_NONE, &upDesc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, __uuidof(ID3D12Resource), reinterpret_cast<void**>(&m_uploadBuffers[i]))) ||
            FAILED(m_uploadBuffers[i]->Map(0, nullptr, reinterpret_cast<void**>(&m_uploadMapped[i])))) {
            ReleaseGpuResources(false);
            return false;
        }
    }
    if (FAILED(m_d3d12Device->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), reinterpret_cast<void**>(&m_fence)))) {
        ReleaseGpuResources(false);
        return false;
    }
    m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    m_isD3D12 = true;
    m_bound = true;
    LogInfo("Present backend bound (D3D12): %ux%u buffers=%u format=%u hdr_mode=%.0f white=%.1f",
            m_width, m_height, m_bufferCount, static_cast<unsigned>(m_format), m_colorMode, m_sdrWhiteNits);
    return true;
}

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
    m_d3d11Device = dev;
    m_d3d11Device->GetImmediateContext(&m_d3d11Ctx);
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
    const HRESULT rtvHr = m_d3d11Device->CreateRenderTargetView(bb, nullptr, &m_d3d11Rtvs[0]);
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

    D3D11_BUFFER_DESC cbDesc{ 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateBuffer(&cbDesc, nullptr, &m_d3d11Cb);

    D3D11_TEXTURE2D_DESC td{};
    td.Width = m_width; td.Height = m_height; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DYNAMIC; td.BindFlags = D3D11_BIND_SHADER_RESOURCE; td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateTexture2D(&td, nullptr, &m_d3d11OverlayTex);
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateShaderResourceView(m_d3d11OverlayTex, nullptr, &m_d3d11OverlaySrv);

    D3D11_TEXTURE2D_DESC sd = td;
    sd.Format = m_format; sd.Usage = D3D11_USAGE_DEFAULT; sd.CPUAccessFlags = 0;
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateTexture2D(&sd, nullptr, &m_d3d11SceneTex);
    if (SUCCEEDED(hr)) hr = m_d3d11Device->CreateShaderResourceView(m_d3d11SceneTex, nullptr, &m_d3d11SceneSrv);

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
    LogInfo("Present backend bound (D3D11): %ux%u format=%u", m_width, m_height, static_cast<unsigned>(m_format));
    return true;
}

bool PresentBackend::SubmitD3D12(IDXGISwapChain* swapChain, ID3D12CommandQueue* queueOverride) {
    ID3D12CommandQueue* activeQueue = queueOverride ? queueOverride : m_d3d12Queue;
    if (!m_d3d12Device || !activeQueue || !m_fence) return false;
    if (m_gpuSubmitFailed.load(std::memory_order_acquire)) return false;
    if (FAILED(m_d3d12Device->GetDeviceRemovedReason())) {
        m_gpuSubmitFailed.store(true, std::memory_order_release);
        LogError("D3D12 device removed; overlay GPU submit fail-closed");
        return false;
    }

    const UINT64 completed = m_fence->GetCompletedValue();
    std::size_t slot = kFrameSlots;
    for (std::size_t off = 0; off < kFrameSlots; ++off) {
        const std::size_t cand = (m_nextSlot + off) % kFrameSlots;
        if (m_slotFenceValues[cand] == 0 || completed >= m_slotFenceValues[cand]) {
            slot = cand;
            break;
        }
    }
    if (slot >= kFrameSlots) return false;

    const UINT bbIndex = m_swapChain3 ? m_swapChain3->GetCurrentBackBufferIndex() : 0;
    if (bbIndex >= m_bufferCount || !m_backBuffers[bbIndex]) return false;

    if (!m_gpuOverlayActive) {
        for (UINT row = 0; row < m_height; ++row) {
            std::memcpy(m_uploadMapped[slot] + static_cast<std::size_t>(row) * m_uploadRowPitch,
                        m_dibPixels + static_cast<std::size_t>(row) * m_dibStride,
                        m_dibStride);
        }
    }

    auto* alloc = m_allocators[slot];
    auto* list = m_cmdLists[slot];
    if (FAILED(alloc->Reset()) || FAILED(list->Reset(alloc, nullptr))) return false;

    auto barrier = [&](ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        if (before == after) return;
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = { res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after };
        list->ResourceBarrier(1, &b);
    };

    if (!m_gpuOverlayActive) {
        barrier(m_overlayTex, m_overlayTexState, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION srcLoc{};
        srcLoc.pResource = m_uploadBuffers[slot];
        srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        srcLoc.PlacedFootprint.Footprint = { DXGI_FORMAT_B8G8R8A8_UNORM, m_width, m_height, 1, m_uploadRowPitch };
        D3D12_TEXTURE_COPY_LOCATION dstLoc{};
        dstLoc.pResource = m_overlayTex;
        dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dstLoc.SubresourceIndex = 0;
        list->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
        barrier(m_overlayTex, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        m_overlayTexState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    } else {
        barrier(m_overlayTex, m_overlayTexState, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        m_overlayTexState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    }

    ID3D12Resource* bb = m_backBuffers[bbIndex];
    const bool hdrPq = (m_colorMode > 1.5f);
    if (hdrPq) {
        barrier(bb, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
        barrier(m_sceneTex, m_sceneTexState, D3D12_RESOURCE_STATE_COPY_DEST);
        list->CopyResource(m_sceneTex, bb);
        barrier(m_sceneTex, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        m_sceneTexState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        barrier(bb, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    } else {
        barrier(bb, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    }

    D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += static_cast<SIZE_T>(bbIndex) * m_rtvStride;
    const D3D12_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f };
    const D3D12_RECT scissor{ 0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height) };
    const float consts[4]{ m_colorMode, m_sdrWhiteNits, m_studioRange, 0.0f };

    ID3D12DescriptorHeap* heaps[] = { m_srvHeap };
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootSignature(m_rootSig);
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
    list->DrawInstanced(3, 1, 0, 0);

    barrier(bb, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    bool executed = false;
    if (SUCCEEDED(list->Close())) {
        ID3D12CommandList* lists[] = { list };
        activeQueue->ExecuteCommandLists(1, lists);
        executed = true;
        const UINT64 val = ++m_nextFenceValue;
        const HRESULT signalHr = activeQueue->Signal(m_fence, val);
        m_slotFenceValues[slot] = val;
        if (FAILED(signalHr)) {
            static ULONGLONG lastSignalFailTick = 0;
            const ULONGLONG nowTick = GetTickCount64();
            if (lastSignalFailTick == 0 || nowTick - lastSignalFailTick >= 30000) {
                LogError("D3D12_overlay_fence_signal_failed=1; hr=0x%08X; command_slot=%zu; slot_quarantined=1",
                         static_cast<unsigned>(signalHr), slot);
                lastSignalFailTick = nowTick;
            }
        }
        m_nextSlot = (slot + 1) % kFrameSlots;
    }

    if (FAILED(m_d3d12Device->GetDeviceRemovedReason())) {
        m_gpuSubmitFailed.store(true, std::memory_order_release);
        LogError("D3D12 device removed after submit; overlay GPU submit fail-closed");
        return false;
    }
    (void)swapChain;
    return executed;
}

bool PresentBackend::SubmitD3D11(IDXGISwapChain* swapChain) {
    if (!m_d3d11Ctx || !m_d3d11Rtvs[0] || !m_d3d11OverlayTex) return false;
    if (m_gpuSubmitFailed.load(std::memory_order_acquire)) return false;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(m_d3d11Ctx->Map(m_d3d11OverlayTex, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
    for (UINT row = 0; row < m_height; ++row) {
        std::memcpy(static_cast<std::uint8_t*>(mapped.pData) + static_cast<std::size_t>(row) * mapped.RowPitch,
                    m_dibPixels + static_cast<std::size_t>(row) * m_dibStride, m_dibStride);
    }
    m_d3d11Ctx->Unmap(m_d3d11OverlayTex, 0);

    const bool hdrPq = (m_colorMode > 1.5f);
    if (hdrPq && m_d3d11SceneTex) {
        ID3D11Resource* bbRes = nullptr;
        m_d3d11Rtvs[0]->GetResource(&bbRes);
        if (bbRes) {
            m_d3d11Ctx->CopyResource(m_d3d11SceneTex, bbRes);
            bbRes->Release();
        }
    }

    const float consts[4]{ m_colorMode, m_sdrWhiteNits, m_studioRange, 0.0f };
    m_d3d11Ctx->UpdateSubresource(m_d3d11Cb, 0, nullptr, consts, 0, 0);
    const D3D11_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f };
    const float bf[4]{ 0, 0, 0, 0 };
    m_d3d11Ctx->OMSetRenderTargets(1, &m_d3d11Rtvs[0], nullptr);
    m_d3d11Ctx->OMSetBlendState(hdrPq ? m_d3d11Overwrite : m_d3d11Blend, bf, 0xffffffffu);
    m_d3d11Ctx->RSSetState(m_d3d11Raster);
    m_d3d11Ctx->RSSetViewports(1, &vp);
    m_d3d11Ctx->IASetInputLayout(nullptr);
    m_d3d11Ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_d3d11Ctx->VSSetShader(m_d3d11Vs, nullptr, 0);
    m_d3d11Ctx->PSSetShader(m_d3d11Ps, nullptr, 0);
    m_d3d11Ctx->PSSetConstantBuffers(0, 1, &m_d3d11Cb);
    ID3D11ShaderResourceView* srvs[2]{ m_d3d11OverlaySrv, m_d3d11SceneSrv };
    m_d3d11Ctx->PSSetShaderResources(0, 2, srvs);
    m_d3d11Ctx->PSSetSamplers(0, 1, &m_d3d11Sampler);
    m_d3d11Ctx->Draw(3, 0);
    ID3D11ShaderResourceView* nullSrvs[2]{ nullptr, nullptr };
    m_d3d11Ctx->PSSetShaderResources(0, 2, nullSrvs);
    (void)swapChain;
    return true;
}

PresentBackend::FrameResult PresentBackend::RenderAndSubmit(
    IDXGISwapChain* swapChain, ID3D12CommandQueue* perFrameQueue,
    HMODULE selfModule, const PresentRenderCallback& renderCb) {
    FrameResult res{};
    if (!m_bound || !renderCb) return res;

    ID2D1RenderTarget* activeTarget = nullptr;
    if (m_isD3D12 && EnsureGpuD2dTarget(selfModule)) {
        activeTarget = m_gpuD2dTarget;
    } else {
        if (!EnsureSoftwareDib(selfModule)) return res;
        activeTarget = m_d2dTarget;
    }

    activeTarget->BeginDraw();
    res.keepOpen = renderCb(activeTarget, static_cast<float>(m_width), static_cast<float>(m_height));
    const HRESULT hr = activeTarget->EndDraw();

    if (!res.keepOpen) return res;
    if (FAILED(hr)) {
        if (hr == D2DERR_RECREATE_TARGET) {
            res.recreateTarget = true;
            if (m_gpuOverlayActive) {
                ReleaseGpuD2dTarget();
            } else {
                ReleaseSoftwareDib();
            }
        }
        return res;
    }

    if (m_gpuOverlayActive && m_gpuD3d11Ctx) {
        if (m_gpuD3d11Query) m_gpuD3d11Ctx->End(m_gpuD3d11Query);
        m_gpuD3d11Ctx->Flush();
        if (m_gpuD3d11Query) {
            for (int i = 0; i < 2000; ++i) {
                const HRESULT qhr = m_gpuD3d11Ctx->GetData(m_gpuD3d11Query, nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
                if (qhr == S_OK) break;
                SwitchToThread();
            }
        }
    }

    res.submitted = m_isD3D12 ? SubmitD3D12(swapChain, perFrameQueue) : SubmitD3D11(swapChain);
    return res;
}

} // namespace cmm::hook
