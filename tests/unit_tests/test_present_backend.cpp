#include "overlay/hook/cmm_present_backend.h"
#include "overlay/hook/cmm_dxgi_present_hook.h"
#include "overlay/cmm_overlay_renderer.h"
#include "test_api_access.h"

#include "core/cmm_dxgi_module.h"
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <array>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <utility>

#define BACKEND_EXPECT(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "Present backend lifetime failed: %s (%d)\n", #condition, __LINE__); return 1; \
} } while (0)

namespace {

using Microsoft::WRL::ComPtr;
using cmm::hook::testing::TestPresentTarget;

// 在队列上打 fence 并等待，模拟游戏在 ResizeBuffers / 重建交换链前清空自身队列。
// Signal a fence on the queue and wait, like the game flushing its queue before ResizeBuffers / swap-chain recreation.
bool WaitQueueIdle(ID3D12Device* device, ID3D12CommandQueue* queue) {
    ComPtr<ID3D12Fence> fence;
    if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return false;
    if (FAILED(queue->Signal(fence.Get(), 1))) return false;
    const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event) return false;
    bool ok = SUCCEEDED(fence->SetEventOnCompletion(1, event)) && WaitForSingleObject(event, 5000) == WAIT_OBJECT_0;
    CloseHandle(event);
    return ok;
}

HRESULT CreateChain(IDXGIFactory4* factory, ID3D12CommandQueue* queue, HWND hwnd, ComPtr<IDXGISwapChain>* out) {
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = 64;
    desc.Height = 48;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ComPtr<IDXGISwapChain1> chain1;
    const HRESULT hr = factory->CreateSwapChainForHwnd(queue, hwnd, &desc, nullptr, nullptr, &chain1);
    if (SUCCEEDED(hr)) chain1.As(out);
    return hr;
}

using Pixels = std::array<UINT, 64 * 48>;

int ReadPixels12(ID3D12Device* device, ID3D12CommandQueue* queue, IDXGISwapChain* chain, Pixels& pixels) {
    ComPtr<IDXGISwapChain3> chain3;
    ComPtr<ID3D12Resource> buffer, readback;
    BACKEND_EXPECT(SUCCEEDED(chain->QueryInterface(IID_PPV_ARGS(&chain3))));
    BACKEND_EXPECT(SUCCEEDED(chain->GetBuffer(chain3->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&buffer))));
    const auto desc = buffer->GetDesc();
    BACKEND_EXPECT(desc.Width == 64 && desc.Height == 48 &&
        (desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM || desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM));
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    UINT64 bytes = 0;
    device->GetCopyableFootprints(&desc, 0, 1, 0, &layout, nullptr, nullptr, &bytes);
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC staging{};
    staging.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    staging.Width = bytes;
    staging.Height = staging.DepthOrArraySize = staging.MipLevels = staging.SampleDesc.Count = 1;
    staging.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    BACKEND_EXPECT(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &staging,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))));
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    BACKEND_EXPECT(SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))));
    BACKEND_EXPECT(SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(),
        nullptr, IID_PPV_ARGS(&list))));
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Transition = { buffer.Get(), 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE };
    list->ResourceBarrier(1, &barrier);
    D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
    dst.pResource = readback.Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = layout;
    src.pResource = buffer.Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    list->ResourceBarrier(1, &barrier);
    BACKEND_EXPECT(SUCCEEDED(list->Close()));

    ID3D12CommandList* copies[] = { list.Get() };
    queue->ExecuteCommandLists(1, copies);
    BACKEND_EXPECT(WaitQueueIdle(device, queue));
    void* mapped = nullptr;
    BACKEND_EXPECT(SUCCEEDED(readback->Map(0, nullptr, &mapped)));
    for (int y = 0; y < 48; ++y) {
        const auto* row = static_cast<const BYTE*>(mapped) + layout.Offset + y * layout.Footprint.RowPitch;
        std::memcpy(pixels.data() + y * 64, row, 64 * sizeof(UINT));
    }
    D3D12_RANGE noWrites{};
    readback->Unmap(0, &noWrites);
    return 0;
}

int ReadPixels11(ID3D11Device* device, ID3D11DeviceContext* ctx, IDXGISwapChain* chain, Pixels& pixels) {
    ComPtr<ID3D11Texture2D> buffer, staging;
    BACKEND_EXPECT(SUCCEEDED(chain->GetBuffer(0, IID_PPV_ARGS(&buffer))));
    D3D11_TEXTURE2D_DESC desc{};
    buffer->GetDesc(&desc);
    BACKEND_EXPECT(desc.Width == 64 && desc.Height == 48 && desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    BACKEND_EXPECT(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)));
    ctx->CopyResource(staging.Get(), buffer.Get());
    D3D11_MAPPED_SUBRESOURCE map{};
    BACKEND_EXPECT(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map)));
    for (int y = 0; y < 48; ++y)
        std::memcpy(pixels.data() + y * 64, static_cast<const BYTE*>(map.pData) + y * map.RowPitch, 64 * sizeof(UINT));
    ctx->Unmap(staging.Get(), 0);
    return 0;
}

int VerifyHdr10(IDXGIFactory4* factory, ID3D12Device* device, ID3D12CommandQueue* queue, IDXGIAdapter* warp) {
    ComPtr<ID3D11Device> device11;
    ComPtr<ID3D11DeviceContext> ctx;
    if (!queue) {
        BACKEND_EXPECT(SUCCEEDED(D3D11CreateDevice(warp, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
            D3D11_SDK_VERSION, &device11, nullptr, &ctx)));
    }
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = 64;
    desc.Height = 48;
    desc.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    struct HiddenWindow {
        HWND handle = nullptr;
        ~HiddenWindow() { if (handle) DestroyWindow(handle); }
    } window;
    ComPtr<IDXGISwapChain1> chain;
    IUnknown* producer = queue ? static_cast<IUnknown*>(queue) : device11.Get();
    HRESULT hr = factory->CreateSwapChainForComposition(producer, &desc, nullptr, &chain);
    if (hr == E_NOTIMPL || hr == DXGI_ERROR_UNSUPPORTED) {
        // DXVK can expose flip chains for HWNDs without DirectComposition.
        window.handle = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, desc.Width, desc.Height,
                                        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        BACKEND_EXPECT(window.handle);
        hr = factory->CreateSwapChainForHwnd(producer, window.handle, &desc, nullptr, nullptr, &chain);
    }
    BACKEND_EXPECT(SUCCEEDED(hr));
    cmm::hook::PresentBackend backend;
    const auto sdr = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    if (queue) {
        queue->AddRef();
        BACKEND_EXPECT(backend.BindD3D12(chain.Get(), queue, sdr, true));
    } else {
        BACKEND_EXPECT(backend.BindD3D11(chain.Get(), sdr, true));
    }
    const auto identity = cmm::hook::CanonicalComIdentityToken(chain.Get());
    const auto self = GetModuleHandleW(nullptr);
    for (auto space : { DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020 }) {
        BACKEND_EXPECT(backend.RefreshBoundColorSpace(identity, space, true));
        BACKEND_EXPECT(backend.GetColorMode() == 2);
        auto frame = backend.RenderAndSubmit(TestPresentTarget(chain.Get(), queue), self, [](cmm::gfx::Surface* rt, float, float) {
            rt->Clear(cmm::gfx::MakeColor(1, 1, 1, 1));
            return true;
        });
        BACKEND_EXPECT(frame.submitted);
        backend.DeclareGameFrameDemand(true);
        frame = backend.RenderOverlayOnly(self, [](cmm::gfx::Surface* rt, float, float) {
            rt->Clear(cmm::gfx::MakeColor(0, 0, 0, 0));
            cmm::gfx::Brush *blackRaw = nullptr, *goldRaw = nullptr;
            if (!rt->CreateSolidColorBrush({0, 0, 0, 0.5f}, &blackRaw)) return false;
            cmm::gfx::BrushHolder black(blackRaw);
            if (!rt->CreateSolidColorBrush({1, 210.f / 255, 127.f / 255, 1}, &goldRaw)) return false;
            cmm::gfx::BrushHolder gold(goldRaw);
            rt->FillRectangle(cmm::gfx::MakeRect(16, 0, 32, 48), black.get());
            rt->FillRectangle(cmm::gfx::MakeRect(32, 0, 48, 48), gold.get());
            // 保留 alpha 并清零 RGB，验证滤镜也在 PQ 编码之前运行。
            // Keep alpha and zero RGB to check that filters run before PQ encoding.
            CrimsonLayerFilter filter{};
            filter.struct_size = sizeof(filter);
            filter.kind = CRIMSON_LAYER_COLOR_MATRIX;
            filter.matrix_amount = 1.f;
            filter.matrix[15] = 1.f;
            const auto bounds = cmm::gfx::MakeRect(48, 0, 64, 48);
            rt->PushLayer(bounds, 1.f, &filter, 1, cmm::gfx::Surface::LayerFallback::Skip);
            rt->FillRectangle(bounds, gold.get());
            rt->PopLayer();
            return true;
        });
        BACKEND_EXPECT(frame.submitted && backend.GameFrameCopyAvailable());
        BACKEND_EXPECT(backend.SubmitPreparedOverlay(TestPresentTarget(chain.Get(), queue)).submitted);
        Pixels pixels{};
        BACKEND_EXPECT((queue ? ReadPixels12(device, queue, chain.Get(), pixels)
                              : ReadPixels11(device11.Get(), ctx.Get(), chain.Get(), pixels)) == 0);
        const bool studio = space == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020;
        const double white = backend.GetPaperWhiteNits();
        // ST 2084 参考值：白色、半透明黑色覆盖的白色、金色和滤镜输出的黑色。
        // ST 2084 codes for untouched white, half-shaded white, sRGB #FFD27F in Rec.2020 and filtered black.
        auto check = [&](int x, int channel, double scale) {
            const double p = std::pow(white * scale / 10000., 2610. / 16384.);
            const double pq = std::pow((3424. + 2413. * 32. * p) / (4096. + 2392. * 32. * p), 2523. / 32.);
            const int expected = static_cast<int>(std::round(studio ? 64 + 876 * pq : 1023 * pq));
            const int actual = (pixels[24 * 64 + x] >> (10 * channel)) & 1023;
            if (std::abs(expected - actual) <= 2) return true;
            std::fprintf(stderr, "D3D%d studio=%d x=%d channel=%d expected %d, got %d\n",
                queue ? 12 : 11, studio, x, channel, expected, actual);
            return false;
        };
        constexpr double gold[] = {0.848812, 0.664133, 0.263187};
        for (int c = 0; c < 3; ++c) {
            BACKEND_EXPECT(check(8, c, 1.0));
            BACKEND_EXPECT(check(24, c, 0.5));
            BACKEND_EXPECT(check(40, c, gold[c]));
            for (int x = 48; x < 64; ++x) BACKEND_EXPECT(check(x, c, 0.0));
        }
    }
    // 10 位缓冲区可在不调整大小的情况下切回 SDR。
    // A 10-bit buffer can return to SDR without a resize. Use the direct pipeline again.
    BACKEND_EXPECT(backend.RefreshBoundColorSpace(identity, sdr, true));
    const auto frame = backend.RenderAndSubmit(TestPresentTarget(chain.Get(), queue), self, [](cmm::gfx::Surface* rt, float, float) {
        rt->Clear(cmm::gfx::MakeColor(1, 1, 1, 1));
        cmm::gfx::Brush* raw = nullptr;
        if (!rt->CreateSolidColorBrush({1, 1, 1, 1}, &raw)) return false;
        cmm::gfx::BrushHolder white(raw);
        CrimsonLayerFilter filter{};
        filter.struct_size = sizeof(filter);
        filter.kind = CRIMSON_LAYER_COLOR_MATRIX;
        filter.matrix_amount = 1.f;
        filter.matrix[15] = 1.f;
        const auto bounds = cmm::gfx::MakeRect(8, 12, 24, 36);
        rt->PushLayer(cmm::gfx::MakeRect(-4, 4, 40, 40), 1.f, &filter, 1,
                      cmm::gfx::Surface::LayerFallback::Skip);
        rt->PushLayer(bounds, 1.f, &filter, 1, cmm::gfx::Surface::LayerFallback::Skip);
        rt->FillRectangle(bounds, white.get());
        rt->PopLayer();
        rt->PopLayer();
        return true;
    });
    BACKEND_EXPECT(frame.submitted);
    Pixels pixels{};
    BACKEND_EXPECT((queue ? ReadPixels12(device, queue, chain.Get(), pixels)
                          : ReadPixels11(device11.Get(), ctx.Get(), chain.Get(), pixels)) == 0);
    for (int y = 0; y < 48; ++y) {
        for (int x = 0; x < 64; ++x) {
            const bool inside = x >= 8 && x < 24 && y >= 12 && y < 36;
            BACKEND_EXPECT((pixels[y * 64 + x] & 0x3fffffffu) == (inside ? 0u : 0x3fffffffu));
        }
    }
    backend.ReleaseAll();
    std::printf("[PASS] HDR10 composition D3D%d\n", queue ? 12 : 11);
    return 0;
}

int VerifyRoutePixels(ID3D12Device* device, ID3D12CommandQueue* queue, IDXGISwapChain* chain,
                      cmm::hook::PresentBackend& backend, HMODULE module) {
    struct Segment { int left, right, y; };
    for (const Segment route : { Segment{21, 43, 24}, Segment{-9, 8, 17}, Segment{0, 3, 0} }) {
        auto frame = backend.RenderAndSubmit(TestPresentTarget(chain, queue), module, [](cmm::gfx::Surface* rt, float, float) {
            rt->Clear(cmm::gfx::MakeColor(0,0,0,1));
            return true;
        });
        BACKEND_EXPECT(frame.submitted);
        frame = backend.RenderAndSubmit(TestPresentTarget(chain, queue), module, [route](cmm::gfx::Surface* rt, float, float) {
            rt->Clear(cmm::gfx::MakeColor(0,0,0,0));
            cmm::gfx::Brush* raw = nullptr;
            if (!rt->CreateSolidColorBrush(cmm::gfx::MakeColor(1,1,1,1), &raw)) return false;
            cmm::gfx::BrushHolder brush(raw);
            rt->FillRectangle(cmm::gfx::MakeRect(static_cast<float>(route.left), static_cast<float>(route.y),
                static_cast<float>(route.right), static_cast<float>(route.y + 1)), brush.get());
            return true;
        });
        BACKEND_EXPECT(frame.submitted);
        Pixels pixels{};
        BACKEND_EXPECT(ReadPixels12(device, queue, chain, pixels) == 0);
        bool matches = true;
        for (int y = 0; y < 48 && matches; ++y) {
            const auto* row = reinterpret_cast<const BYTE*>(pixels.data() + y * 64);
            for (int x = 0; x < 64; ++x) {
                const int expected = y == route.y && x >= route.left && x < route.right ? 255 : 0;
                const auto* pixel = row + x * 4;
                if (pixel[0] != expected || pixel[1] != expected || pixel[2] != expected) {
                    std::fprintf(stderr, "route y=%d pixel (%d,%d) expected %d, got %u,%u,%u\n",
                        route.y, x, y, expected, pixel[0], pixel[1], pixel[2]);
                    matches = false;
                    break;
                }
            }
        }
        BACKEND_EXPECT(matches);
    }
    return 0;
}


}

static int TestQueueSwitch(cmm::hook::PresentBackend& backend, IDXGISwapChain* chain,
                           ID3D12Device* device, ID3D12CommandQueue* first);

// 后端绘制过一帧后，游戏仍须能 ResizeBuffers 并在同一 HWND 上重建交换链（后端不得跨帧持有 backbuffer / 交换链引用）。
// After the backend drew a frame the game must still be able to ResizeBuffers and recreate its swap chain on the same HWND
// (the backend must not hold back-buffer / swap-chain references across frames).
int TestPresentBackendBackBufferLifetime() {
    BACKEND_EXPECT(cmm::hook::testing::CheckSwapChainHookCache());
    ComPtr<IDXGIFactory1> diagnostic;
    BACKEND_EXPECT(SUCCEEDED(cmm::dxgi::CreateDiagnosticFactory(&diagnostic)) && diagnostic);
    diagnostic.Reset();
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> warp;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) ||
        FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))) ||
        FAILED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
        std::printf("[SKIP] present backend lifetime: no D3D12 WARP device\n");
        return 0;
    }
    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    BACKEND_EXPECT(SUCCEEDED(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue))));

    const int result12 = VerifyHdr10(factory.Get(), device.Get(), queue.Get(), warp.Get());
    const int result11 = VerifyHdr10(factory.Get(), nullptr, nullptr, warp.Get());
    BACKEND_EXPECT(result12 == 0 && result11 == 0);

    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = DefWindowProcW;
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.lpszClassName = L"CmmPresentBackendLifetimeTest";
    RegisterClassW(&windowClass);
    const HWND hwnd = CreateWindowExW(0, windowClass.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 48,
                                      nullptr, nullptr, windowClass.hInstance, nullptr);
    BACKEND_EXPECT(hwnd != nullptr);
    struct WindowScope { HWND h; ~WindowScope() { DestroyWindow(h); } } windowScope{hwnd};

    ComPtr<IDXGISwapChain> chain;
    if (FAILED(CreateChain(factory.Get(), queue.Get(), hwnd, &chain)) || !chain) {
        std::printf("[SKIP] present backend lifetime: swap chain creation unavailable\n");
        return 0;
    }

    int drawCount = 0;
    const cmm::hook::PresentRenderCallback draw = [&drawCount](cmm::gfx::Surface* target, float, float) {
        ++drawCount;
        target->Clear(cmm::gfx::MakeColor(0.2f, 0.4f, 0.6f, 0.5f));
        cmm::gfx::Brush* raw = nullptr;
        if (!target->CreateSolidColorBrush(cmm::gfx::MakeColor(1,1,1,1), &raw)) return false;
        cmm::gfx::BrushHolder brush(raw);
        target->FillRectangle(cmm::gfx::MakeRect(8, 8, 36, 20), brush.get());
        return true;
    };
    const HMODULE self = GetModuleHandleW(nullptr);
    cmm::hook::PresentBackend backend;

    // 1. 绑定并绘制一帧，然后像游戏一样 Present 并清空队列。
    // 1. Bind and draw one frame, then Present and flush the queue like the game does.
    queue->AddRef();
    BACKEND_EXPECT(backend.BindD3D12(chain.Get(), queue.Get(), DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, false));
    const auto identity = cmm::hook::CanonicalComIdentityToken(chain.Get());
    BACKEND_EXPECT(!backend.RefreshBoundColorSpace(identity, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, true));
    BACKEND_EXPECT(!backend.RefreshBoundColorSpace(identity + 1, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, true));
    BACKEND_EXPECT(backend.RefreshBoundColorSpace(identity, DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709, true));
    BACKEND_EXPECT(backend.GetColorMode() == 1);
    BACKEND_EXPECT(backend.RefreshBoundColorSpace(identity, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, true));
    BACKEND_EXPECT(backend.GetColorMode() == 2);
    BACKEND_EXPECT(backend.RefreshBoundColorSpace(identity, DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020, true));
    BACKEND_EXPECT(!backend.RefreshBoundColorSpace(identity, DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020, true));
    BACKEND_EXPECT(backend.RefreshBoundColorSpace(identity, DXGI_COLOR_SPACE_CUSTOM, false));
    BACKEND_EXPECT(backend.IsBound() && backend.GetColorMode() == 0);
    BACKEND_EXPECT(VerifyRoutePixels(device.Get(), queue.Get(), chain.Get(), backend, self) == 0);
    auto frame = backend.RenderAndSubmit(TestPresentTarget(chain.Get(), queue.Get()), self, draw);
    BACKEND_EXPECT(frame.submitted && frame.keepOpen);
    BACKEND_EXPECT(SUCCEEDED(chain->Present(0, 0)));
    for (int expected = 2; expected <= 5; ++expected) {
        frame = backend.RenderAndSubmit(TestPresentTarget(chain.Get(), queue.Get()), self, draw);
        BACKEND_EXPECT(drawCount == expected && frame.submitted && frame.keepOpen);
        BACKEND_EXPECT(SUCCEEDED(chain->Present(0, 0)));
    }
    BACKEND_EXPECT(WaitQueueIdle(device.Get(), queue.Get()));

    // 帧生成路径在每个底层呈现上重用已绘制的菜单，绘制回调只执行一次。
    // The frame generation path reuses one menu draw across multiple underlying presents.
    frame = backend.RenderOverlayOnly(self, draw);
    BACKEND_EXPECT(frame.keepOpen && frame.submitted && drawCount == 6);
    for (int present = 0; present < 2; ++present) {
        frame = backend.SubmitPreparedOverlay(TestPresentTarget(chain.Get(), queue.Get()));
        BACKEND_EXPECT(frame.submitted && drawCount == 6);
        BACKEND_EXPECT(SUCCEEDED(chain->Present(0, 0)));
    }
    BACKEND_EXPECT(WaitQueueIdle(device.Get(), queue.Get()));

    // 同尺寸重绑后仍可绘制并呈现。
    // A same-size rebind can draw and present again.
    BACKEND_EXPECT(backend.TryReleaseGpuResourcesWithoutWait());
    queue->AddRef();
    BACKEND_EXPECT(backend.BindD3D12(chain.Get(), queue.Get(), DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, false));
    BACKEND_EXPECT(backend.IsBound());
    frame = backend.RenderAndSubmit(TestPresentTarget(chain.Get(), queue.Get()), self, draw);
    BACKEND_EXPECT(frame.submitted && !frame.swapChainChanged && drawCount == 7);
    BACKEND_EXPECT(SUCCEEDED(chain->Present(0, 0)));
    BACKEND_EXPECT(WaitQueueIdle(device.Get(), queue.Get()));

    // 缓冲数变化不再算作描述不一致：帧生成的原生链与应用链缓冲数本就不同，不应因此逐帧重绑。
    // A buffer-count change no longer counts as a desc mismatch: the frame-generation native chain and the app chain differ there by design and must not trigger per-frame rebinds.
    BACKEND_EXPECT(SUCCEEDED(chain->ResizeBuffers(3, 64, 48, DXGI_FORMAT_UNKNOWN, 0)));
    frame = backend.RenderAndSubmit(TestPresentTarget(chain.Get(), queue.Get()), self, draw);
    BACKEND_EXPECT(frame.submitted && !frame.swapChainChanged && drawCount == 8);
    BACKEND_EXPECT(SUCCEEDED(chain->Present(0, 0)));
    BACKEND_EXPECT(WaitQueueIdle(device.Get(), queue.Get()));

    BACKEND_EXPECT(TestQueueSwitch(backend, chain.Get(), device.Get(), queue.Get()) == 0);

    // 2. 后端仍处于绑定状态时，游戏直接 ResizeBuffers（未经过我们的 resize 钩子）必须成功。
    // 2. While the backend is still bound, the game's direct ResizeBuffers (bypassing our resize hook) must succeed.
    BACKEND_EXPECT(backend.IsBound());
    BACKEND_EXPECT(SUCCEEDED(chain->ResizeBuffers(0, 96, 72, DXGI_FORMAT_UNKNOWN, 0)));

    // 3. 尺寸变化被检测到：不提交、请求重绑；重绑后按新尺寸正常绘制。
    // 3. The size change is detected: nothing is submitted and a rebind is requested; after rebinding it draws at the new size.
    frame = backend.RenderAndSubmit(TestPresentTarget(chain.Get(), queue.Get()), self, draw);
    BACKEND_EXPECT(frame.swapChainChanged && !frame.submitted);
    BACKEND_EXPECT(backend.TryReleaseGpuResourcesWithoutWait());
    queue->AddRef();
    BACKEND_EXPECT(backend.BindD3D12(chain.Get(), queue.Get(), DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, false));
    BACKEND_EXPECT(backend.GetWidth() == 96 && backend.GetHeight() == 72);
    frame = backend.RenderAndSubmit(TestPresentTarget(chain.Get(), queue.Get()), self, draw);
    BACKEND_EXPECT(frame.submitted && !frame.swapChainChanged);
    BACKEND_EXPECT(SUCCEEDED(chain->Present(0, 0)));
    BACKEND_EXPECT(WaitQueueIdle(device.Get(), queue.Get()));

    // 4. 游戏释放旧交换链并在同一 HWND 上新建（DLSS/显示模式切换）；仍被引用的旧链会让创建失败。
    // 4. The game releases the old chain and creates a new one on the same HWND (DLSS / display-mode switch); a still-referenced old chain makes creation fail.
    // 用另一条真实链模拟帧生成配对，确认替换前后台快照不再占用任何一条链。
    // Model an FG pair with two real chains. Neither side may survive through a polling snapshot.
    WindowScope innerWindow{CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 64, 48,
                                            nullptr, nullptr, windowClass.hInstance, nullptr)};
    BACKEND_EXPECT(innerWindow.h);
    ComPtr<IDXGISwapChain> inner;
    BACKEND_EXPECT(SUCCEEDED(CreateChain(factory.Get(), queue.Get(), innerWindow.h, &inner)));
    BACKEND_EXPECT(cmm::hook::testing::CheckWindowReplacement(chain.Get(), inner.Get(), hwnd));
    inner.Reset();
    BACKEND_EXPECT(SUCCEEDED(CreateChain(factory.Get(), queue.Get(), innerWindow.h, &inner)));
    inner.Reset();
    chain.Reset();
    ComPtr<IDXGISwapChain> recreated;
    const HRESULT recreateHr = CreateChain(factory.Get(), queue.Get(), hwnd, &recreated);
    if (FAILED(recreateHr)) std::fprintf(stderr, "recreate hr=0x%08X\n", static_cast<unsigned>(recreateHr));
    BACKEND_EXPECT(SUCCEEDED(recreateHr) && recreated);

    BACKEND_EXPECT(backend.TryReleaseGpuResourcesWithoutWait());
    queue->AddRef();
    BACKEND_EXPECT(backend.BindD3D12(recreated.Get(), queue.Get(), DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, false));
    BACKEND_EXPECT(backend.RenderAndSubmit(TestPresentTarget(recreated.Get(), queue.Get()), self, draw).submitted);

    BACKEND_EXPECT(WaitQueueIdle(device.Get(), queue.Get()));
    backend.ReleaseAll();
    std::printf("[PASS] TestPresentBackendBackBufferLifetime\n");
    return 0;
}

static int TestQueueSwitch(cmm::hook::PresentBackend& backend, IDXGISwapChain* chain,
                           ID3D12Device* device, ID3D12CommandQueue* first) {
    ComPtr<ID3D12CommandQueue> second;
    const auto desc = first->GetDesc();
    BACKEND_EXPECT(SUCCEEDED(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&second))));
    BACKEND_EXPECT(WaitQueueIdle(device, second.Get()));
    ComPtr<IDXGISwapChain3> chain3;
    BACKEND_EXPECT(SUCCEEDED(chain->QueryInterface(IID_PPV_ARGS(&chain3))));
    UINT nodeMasks[] = {1, 1};
    IUnknown* queues[] = {first, second.Get()};
    BACKEND_EXPECT(SUCCEEDED(chain3->ResizeBuffers1(2, 64, 48, DXGI_FORMAT_UNKNOWN, 0, nodeMasks, queues)));
    // Some implementations keep the previous index across a same-size resize.
    // Align to the first queue before stalling it. Still require rotation to buffer 1.
    if (chain3->GetCurrentBackBufferIndex() == 1) {
        BACKEND_EXPECT(SUCCEEDED(chain->Present(0, 0)));
        BACKEND_EXPECT(WaitQueueIdle(device, second.Get()));
    }
    BACKEND_EXPECT(chain3->GetCurrentBackBufferIndex() == 0);
    IUnknown* invalid[] = {first, nullptr};
    BACKEND_EXPECT(cmm::hook::testing::CheckNativeQueue(chain3.Get(), first, invalid, nullptr));
    BACKEND_EXPECT(cmm::hook::testing::CheckNativeQueue(chain3.Get(), second.Get(), queues, first));
    ComPtr<ID3D12Fence> gate;
    ComPtr<ID3D12Fence> done;
    BACKEND_EXPECT(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate))));
    BACKEND_EXPECT(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&done))));
    struct Event {
        HANDLE handle = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        ~Event() { if (handle) CloseHandle(handle); }
    } event;
    BACKEND_EXPECT(event.handle);
    BACKEND_EXPECT(SUCCEEDED(done->SetEventOnCompletion(1, event.handle)));
    using Backend = cmm::hook::PresentBackend;
    Backend isolated(Backend::Role::PreFg);
    constexpr auto color = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    BACKEND_EXPECT(!backend.PreparePreFg(chain, first, color));
    BACKEND_EXPECT(!isolated.PreparePreFg(chain, first, DXGI_COLOR_SPACE_CUSTOM));
    BACKEND_EXPECT(isolated.PreparePreFg(chain, first, color));
    int calls = 0;
    const auto draw = [&](cmm::gfx::Surface* target, float, float) {
        ++calls;
        cmm::gfx::Brush* raw = nullptr;
        if (!target->CreateSolidColorBrush(cmm::gfx::MakeColor(1,1,1,1), &raw)) return false;
        cmm::gfx::BrushHolder brush(raw);
        target->FillRectangle(cmm::gfx::MakeRect(2, 2, 20, 12), brush.get());
        return true;
    };
    const HMODULE self = GetModuleHandleW(nullptr);
    BACKEND_EXPECT(SUCCEEDED(first->Wait(gate.Get(), 1)));
    struct OpenGate {
        ID3D12Fence* gate;
        ~OpenGate() { gate->Signal(1); }
    } unblockOnExit{gate.Get()};

    // 空批次同样只消费一次，不能重新提交上帧菜单。
    // Consume empty batches too, preventing a replay of the previous menu.
    BACKEND_EXPECT(backend.RenderOverlayOnly(self, [](auto*, float, float) { return true; }).submitted);
    BACKEND_EXPECT(isolated.SubmitPreparedPreFg(TestPresentTarget(chain, first), backend));
    BACKEND_EXPECT(!backend.SubmitPreparedOverlay(TestPresentTarget(chain, first)).submitted);

    // 暂停前置队列并填满帧槽，失败后整批命令仍能在正常队列上提交。
    // Stall the pre-FG queue and fill its slots. The entire recording stays available on failure.
    for (std::size_t i = 0; i < Backend::kFrameSlots; ++i) {
        BACKEND_EXPECT(backend.RenderOverlayOnly(self, draw).submitted);
        BACKEND_EXPECT(isolated.SubmitPreparedPreFg(TestPresentTarget(chain, first), backend));
        BACKEND_EXPECT(!backend.SubmitPreparedOverlay(TestPresentTarget(chain, first)).submitted);
    }
    BACKEND_EXPECT(backend.RenderOverlayOnly(self, draw).submitted);
    BACKEND_EXPECT(!isolated.SubmitPreparedPreFg(TestPresentTarget(chain, first), backend));
    BACKEND_EXPECT(isolated.AuditSnapshot().busySlots == 1);
    BACKEND_EXPECT(!isolated.TryReleaseGpuResourcesWithoutWait());
    BACKEND_EXPECT(SUCCEEDED(chain->Present(0, 0)));
    BACKEND_EXPECT(chain3->GetCurrentBackBufferIndex() == 1);
    BACKEND_EXPECT(cmm::hook::testing::CheckNativeQueue(chain3.Get(), first, queues, second.Get()));
    BACKEND_EXPECT(!isolated.SubmitPreparedPreFg(TestPresentTarget(chain, second.Get()), backend));
    BACKEND_EXPECT(isolated.AuditSnapshot().deferredQueueSwitches == 1);
    BACKEND_EXPECT(!isolated.IsGpuSubmitFailed());

    // 正常队列独立完成，旧资源仍须保留。解锁后验证换队列与帧槽回收。
    // The normal queue progresses independently. Retain busy resources and verify recovery after release.
    BACKEND_EXPECT(backend.SubmitPreparedOverlay(TestPresentTarget(chain, second.Get())).submitted);
    BACKEND_EXPECT(calls == static_cast<int>(Backend::kFrameSlots) + 1);
    BACKEND_EXPECT(SUCCEEDED(second->Signal(done.Get(), 1)));
    BACKEND_EXPECT(WaitForSingleObject(event.handle, 5000) == WAIT_OBJECT_0);
    BACKEND_EXPECT(done->GetCompletedValue() == 1);
    isolated.ReleaseAll();
    BACKEND_EXPECT(isolated.IsBound());
    BACKEND_EXPECT(SUCCEEDED(gate->Signal(1)));
    BACKEND_EXPECT(WaitQueueIdle(device, first));
    BACKEND_EXPECT(backend.RenderOverlayOnly(self, draw).submitted);
    BACKEND_EXPECT(isolated.SubmitPreparedPreFg(TestPresentTarget(chain, second.Get()), backend));
    BACKEND_EXPECT(!backend.SubmitPreparedOverlay(TestPresentTarget(chain, second.Get())).submitted);
    BACKEND_EXPECT(WaitQueueIdle(device, second.Get()));
    BACKEND_EXPECT(isolated.TryReleaseGpuResourcesWithoutWait());
    // 队列选择后轮换缓冲，或在索引不变时替换映射。两种情况都不能执行旧列表。
    // Advance after selection, then remap at the same index. Neither may execute the stale list.
    using namespace cmm::hook::testing;
    const auto initialFrames = backend.AuditSnapshot().frames;
    auto selected = TestResizeTarget(chain3.Get(), 2, queues);
    BACKEND_EXPECT(selected.index == 1 && selected.queue.Get() == second.Get());
    BACKEND_EXPECT(backend.RenderOverlayOnly(self, draw).submitted);
    BACKEND_EXPECT(SUCCEEDED(chain->Present(0, 0)));
    BACKEND_EXPECT(chain3->GetCurrentBackBufferIndex() == 0);
    BACKEND_EXPECT(!backend.SubmitPreparedOverlay(selected).submitted);
    BACKEND_EXPECT(!backend.IsGpuSubmitFailed() && SUCCEEDED(device->GetDeviceRemovedReason()));
    selected = TestResizeTarget(chain3.Get(), 2, queues);
    BACKEND_EXPECT(selected.queue.Get() == first);
    StoreResizePresentQueues(cmm::hook::CanonicalComIdentityToken(chain), false, 2);
    BACKEND_EXPECT(!backend.SubmitPreparedOverlay(selected).submitted);
    BACKEND_EXPECT(backend.AuditSnapshot().frames == initialFrames);
    selected = TestResizeTarget(chain3.Get(), 2, queues);
    BACKEND_EXPECT(backend.SubmitPreparedOverlay(selected).submitted);
    BACKEND_EXPECT(WaitQueueIdle(device, first));

    // 在录制后通过真实图层回调推进交换链。验证不重复回调，且下一帧能正常绘制。
    // A real pre-FG callback advances the chain after recording. Do not replay the callback.
    const auto& api = TestApi();
    CrimsonModRegistration mod{};
    mod.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    mod.struct_size = sizeof(mod);
    mod.mod_id = mod.fallback_name = "present_rotation";
    mod.mod_version = "1";
    mod.mod_author = "Tester";
    const auto owner = api.register_mod_owned(&mod, 0);
    BACKEND_EXPECT(owner);
    int dispatches = 0;
    CrimsonDrawLayer layer{};
    layer.struct_size = sizeof(layer);
    layer.layer.fields = CRIMSON_OVERLAY_CONTENT | CRIMSON_OVERLAY_ENABLED;
    layer.layer.enabled = 1;
    layer.layer.user_data = &dispatches;
    layer.present = [](const char*, const CrimsonPresentFrame* frame, void* data) {
        if (frame->before_resize) return;
        ++*static_cast<int*>(data);
        static_cast<IDXGISwapChain*>(frame->swap_chain)->Present(0, 0);
    };
    BACKEND_EXPECT(api.set_draw_layer(mod.mod_id, "advance", &layer));
    BACKEND_EXPECT(backend.RenderOverlayOnly(self, draw).submitted);
    BACKEND_EXPECT(backend.SubmitPreparedPreFg(selected, backend));
    BACKEND_EXPECT(!backend.SubmitPreparedOverlay(selected).submitted);
    BACKEND_EXPECT(dispatches == 1 && chain3->GetCurrentBackBufferIndex() == 1);
    BACKEND_EXPECT(api.unregister_mod_owned(mod.mod_id, owner));
    BACKEND_EXPECT(SUCCEEDED(device->GetDeviceRemovedReason()) && !backend.IsGpuSubmitFailed());
    selected = TestResizeTarget(chain3.Get(), 2, queues);
    BACKEND_EXPECT(backend.RenderOverlayOnly(self, draw).submitted);
    BACKEND_EXPECT(backend.SubmitPreparedOverlay(selected).submitted);
    BACKEND_EXPECT(WaitQueueIdle(device, second.Get()));
    BACKEND_EXPECT(backend.AuditSnapshot().frames == initialFrames + 2);
    BACKEND_EXPECT(SUCCEEDED(device->GetDeviceRemovedReason()));
    ResetCapturedSwapChains();
    queues[1] = first;
    BACKEND_EXPECT(SUCCEEDED(chain3->ResizeBuffers1(2, 64, 48, DXGI_FORMAT_UNKNOWN, 0, nodeMasks, queues)));
    std::printf("[PASS] TestQueueSwitch\n");
    return 0;
}

namespace {

// 把当前后台缓冲拷进回读堆并检查整屏像素，用来判断“这一帧到达屏幕时长什么样”。
// Copy the current back buffer into a readback heap and check every pixel: this is what the frame shows when it reaches
// the screen.
bool BackBufferFilled(ID3D12Device* device, ID3D12CommandQueue* queue, IDXGISwapChain* chain,
                      BYTE wantB, BYTE wantG, BYTE wantR) {
    ComPtr<IDXGISwapChain3> chain3;
    if (FAILED(chain->QueryInterface(IID_PPV_ARGS(&chain3))) || !chain3) return false;
    ComPtr<ID3D12Resource> buffer, readback;
    if (FAILED(chain->GetBuffer(chain3->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&buffer)))) return false;
    const auto desc = buffer->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    UINT64 bytes = 0;
    device->GetCopyableFootprints(&desc, 0, 1, 0, &layout, nullptr, nullptr, &bytes);
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC staging{};
    staging.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    staging.Width = bytes;
    staging.Height = staging.DepthOrArraySize = staging.MipLevels = staging.SampleDesc.Count = 1;
    staging.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &staging,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))) return false;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))) return false;
    if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
            IID_PPV_ARGS(&list)))) return false;
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Transition = { buffer.Get(), 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE };
    list->ResourceBarrier(1, &barrier);
    D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
    dst.pResource = readback.Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = layout;
    src.pResource = buffer.Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    list->ResourceBarrier(1, &barrier);
    if (FAILED(list->Close())) return false;
    ID3D12CommandList* copies[] = { list.Get() };
    queue->ExecuteCommandLists(1, copies);
    if (!WaitQueueIdle(device, queue)) return false;
    void* mapped = nullptr;
    if (FAILED(readback->Map(0, nullptr, &mapped))) return false;
    bool filled = true;
    for (UINT y = 0; y < desc.Height && filled; ++y) {
        const auto* row = static_cast<const BYTE*>(mapped) + layout.Offset + y * layout.Footprint.RowPitch;
        for (UINT x = 0; x < desc.Width; ++x) {
            const auto* pixel = row + x * 4;
            if (pixel[0] != wantB || pixel[1] != wantG || pixel[2] != wantR) {
                std::fprintf(stderr, "overlay pixel (%u,%u) expected %u,%u,%u got %u,%u,%u\n",
                    x, y, wantB, wantG, wantR, pixel[0], pixel[1], pixel[2]);
                filled = false;
                break;
            }
        }
    }
    D3D12_RANGE noWrites{};
    readback->Unmap(0, &noWrites);
    return filled;
}

}

// 前后台切换会在两帧之间发生重绑或改尺寸。本回归测试不需要真实窗口就模拟这段序列，断言：
// 变化后的那一帧仍然带着叠加层实例，并且没有任何到达屏幕的帧是“清了屏却没有实例”。
// A foreground/background switch rebinds or resizes between two frames. This regression simulates that sequence without a
// real window and asserts that the frame after the change still carries overlay instances and that no frame reaching the
// screen clears the target with an empty batch.
int TestPresentOverlaySurvivesRebind() {
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> warp;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) ||
        FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))) ||
        FAILED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
        std::printf("[SKIP] present overlay rebind: no D3D12 WARP device\n");
        return 0;
    }
    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    BACKEND_EXPECT(SUCCEEDED(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue))));

    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = DefWindowProcW;
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.lpszClassName = L"CmmPresentOverlayRebindTest";
    RegisterClassW(&windowClass);
    const HWND hwnd = CreateWindowExW(0, windowClass.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 48,
                                      nullptr, nullptr, windowClass.hInstance, nullptr);
    BACKEND_EXPECT(hwnd != nullptr);
    struct WindowScope { HWND h; ~WindowScope() { DestroyWindow(h); } } windowScope{hwnd};

    ComPtr<IDXGISwapChain> chain;
    if (FAILED(CreateChain(factory.Get(), queue.Get(), hwnd, &chain)) || !chain) {
        std::printf("[SKIP] present overlay rebind: swap chain creation unavailable\n");
        return 0;
    }

    // 菜单画一整屏不透明白色：整屏像素就是“叠加层占了这一帧”的证据（清屏不会写穿到后台缓冲，只有填充矩形会）。
    // The menu paints a full-screen opaque white fill, so the whole buffer proves the overlay owns this frame (a clear
    // does not write through to the back buffer, only a filled rectangle does).
    const cmm::hook::PresentRenderCallback paintWhite = [](cmm::gfx::Surface* target, float w, float h) {
        cmm::gfx::Brush* raw = nullptr;
        if (!target->CreateSolidColorBrush(cmm::gfx::MakeColor(1, 1, 1, 1), &raw)) return false;
        cmm::gfx::BrushHolder brush(raw);
        target->FillRectangle(cmm::gfx::MakeRect(0, 0, w, h), brush.get());
        return true;
    };
    // 仅作探针：保底帧不得重新录制，所以这个红色回调一次都不该跑。
    // A probe only: the retained frame must not re-record, so this red callback must never run.
    const cmm::hook::PresentRenderCallback paintRed = [](cmm::gfx::Surface* target, float w, float h) {
        cmm::gfx::Brush* raw = nullptr;
        if (!target->CreateSolidColorBrush(cmm::gfx::MakeColor(1, 0, 0, 1), &raw)) return false;
        cmm::gfx::BrushHolder brush(raw);
        target->FillRectangle(cmm::gfx::MakeRect(0, 0, w, h), brush.get());
        return true;
    };

    const HMODULE self = GetModuleHandleW(nullptr);
    cmm::hook::PresentBackend backend;
    backend.ResetAudit();

    // 1. 第一帧：绘制并呈现，屏幕上确有叠加层。
    // 1. First frame: draw and present, the overlay really is on screen.
    queue->AddRef();
    BACKEND_EXPECT(backend.BindD3D12(chain.Get(), queue.Get(), DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, false));
    // 两个区域共用一次录制，读回整屏验证菜单和图层均在插帧前绘制。
    // Read back both regions to verify the menu and overlay share one pre-FG recording.
    int recordings = 0;
    BACKEND_EXPECT(backend.RenderOverlayOnly(self, [&](cmm::gfx::Surface* target, float w, float h) {
        ++recordings;
        cmm::gfx::Brush* raw = nullptr;
        if (!target->CreateSolidColorBrush(cmm::gfx::MakeColor(1, 1, 1, 1), &raw)) return false;
        cmm::gfx::BrushHolder brush(raw);
        target->FillRectangle(cmm::gfx::MakeRect(0, 0, w / 2, h), brush.get());
        target->FillRectangle(cmm::gfx::MakeRect(w / 2, 0, w, h), brush.get());
        return true;
    }).submitted);
    BACKEND_EXPECT(backend.SubmitPreparedPreFg(TestPresentTarget(chain.Get(), queue.Get()), backend));
    BACKEND_EXPECT(!backend.SubmitPreparedPreFg(TestPresentTarget(chain.Get(), queue.Get()), backend));
    BACKEND_EXPECT(!backend.SubmitPreparedOverlay(TestPresentTarget(chain.Get(), queue.Get())).submitted);
    BACKEND_EXPECT(recordings == 1 && BackBufferFilled(device.Get(), queue.Get(), chain.Get(), 255, 255, 255));
    auto frame = backend.RenderAndSubmit(TestPresentTarget(chain.Get(), queue.Get()), self, paintWhite);
    BACKEND_EXPECT(frame.submitted && frame.keepOpen);
    BACKEND_EXPECT(BackBufferFilled(device.Get(), queue.Get(), chain.Get(), 255, 255, 255));
    BACKEND_EXPECT(SUCCEEDED(chain->Present(0, 0)));
    BACKEND_EXPECT(WaitQueueIdle(device.Get(), queue.Get()));

    // 2. 窗口重新激活：尺寸变化 + 释放 GPU 资源 + 同帧重绑（钩子在 CanSubmitOn 失败时的顺序），
    //    然后立刻画同一帧：变化后的帧必须真的带上叠加层，而不是被推到下一帧。
    // 2. The window comes back: a size change, the GPU resources released and a rebind in the same frame (the order the
    //    hook uses when CanSubmitOn fails), then the same frame draws. The frame after the change must really carry the
    //    overlay instead of being deferred to the next frame.
    BACKEND_EXPECT(SUCCEEDED(chain->ResizeBuffers(0, 96, 72, DXGI_FORMAT_UNKNOWN, 0)));
    BACKEND_EXPECT(backend.TryReleaseGpuResourcesWithoutWait());
    queue->AddRef();
    BACKEND_EXPECT(backend.BindD3D12(chain.Get(), queue.Get(), DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, false));
    BACKEND_EXPECT(backend.GetWidth() == 96 && backend.GetHeight() == 72);
    frame = backend.RenderAndSubmit(TestPresentTarget(chain.Get(), queue.Get()), self, paintWhite);
    BACKEND_EXPECT(frame.submitted && !frame.swapChainChanged);
    BACKEND_EXPECT(BackBufferFilled(device.Get(), queue.Get(), chain.Get(), 255, 255, 255));
    BACKEND_EXPECT(SUCCEEDED(chain->Present(0, 0)));
    BACKEND_EXPECT(WaitQueueIdle(device.Get(), queue.Get()));

    // 3. 审计：两帧都真的画了实例，没有空提交，也没有“清了屏却没有实例”的帧。
    // 3. Audit: both frames really drew instances, with no empty submission and no frame that cleared without instances.
    auto audit = backend.AuditSnapshot();
    BACKEND_EXPECT(audit.frames >= 2 && audit.drawnFrames >= 2);
    BACKEND_EXPECT(audit.emptyFrames == 0);
    BACKEND_EXPECT(audit.clearedWithoutInstances == 0);
    BACKEND_EXPECT(audit.retainedFrames == 0);

    // 4. 恢复后的某一帧录制失败（字体栈或绘制对象还没就绪）：屏幕必须保住上一帧的叠加层，
    //    而不是清空后什么都不画。红色回调一次都不应该跑，像素仍是白色。
    // 4. A frame after the restore fails to record (font stack or draw objects not ready yet): the screen must keep the
    //    previous overlay instead of clearing and drawing nothing. The red callback must never run; pixels stay white.
    backend.SimulateRecordFailureOnce();
    frame = backend.RenderAndSubmit(TestPresentTarget(chain.Get(), queue.Get()), self, paintRed);
    BACKEND_EXPECT(frame.submitted && frame.keepOpen);
    audit = backend.AuditSnapshot();
    BACKEND_EXPECT(audit.retainedFrames == 1);
    BACKEND_EXPECT(audit.emptyFrames == 0);
    BACKEND_EXPECT(audit.clearedWithoutInstances == 0);
    BACKEND_EXPECT(BackBufferFilled(device.Get(), queue.Get(), chain.Get(), 255, 255, 255));
    BACKEND_EXPECT(SUCCEEDED(chain->Present(0, 0)));
    BACKEND_EXPECT(WaitQueueIdle(device.Get(), queue.Get()));

    backend.ReleaseAll();
    std::printf("[PASS] TestPresentOverlaySurvivesRebind\n");
    return 0;
}
