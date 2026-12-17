#include "rendering/cmm_gfx.h"
#include "overlay/hook/cmm_present_backend.h"
#include "overlay/hook/cmm_dxgi_present_hook.h"
#include "overlay/cmm_overlay_renderer.h"
#include "overlay/hook/cmm_dxgi_present_hook.h"

#include "core/cmm_dxgi_module.h"
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

#define BACKEND_EXPECT(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "Present backend lifetime failed: %s (%d)\n", #condition, __LINE__); return 1; \
} } while (0)

namespace {

using Microsoft::WRL::ComPtr;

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

int VerifyRoutePixels(ID3D12Device* device, ID3D12CommandQueue* queue, IDXGISwapChain* chain,
                      cmm::hook::PresentBackend& backend, HMODULE module) {
    struct Segment { int left, right, y; };
    for (const Segment route : { Segment{21, 43, 24}, Segment{-9, 8, 17}, Segment{0, 3, 0} }) {
        auto frame = backend.RenderAndSubmit(chain, queue, module, [](cmm::gfx::Surface* rt, float, float) {
            rt->Clear(cmm::gfx::MakeColor(0, 0, 0, 1));
            return true;
        });
        BACKEND_EXPECT(frame.submitted);
        frame = backend.RenderAndSubmit(chain, queue, module, [route](cmm::gfx::Surface* rt, float, float) {
            rt->Clear(cmm::gfx::MakeColor(0, 0, 0, 0));
            ComPtr<cmm::gfx::Brush> brush;
            if (!rt->CreateSolidColorBrush(cmm::gfx::MakeColor(1, 1, 1, 1), &brush)) return false;
            rt->FillRectangle(cmm::gfx::MakeRect(static_cast<float>(route.left), static_cast<float>(route.y),
                static_cast<float>(route.right), static_cast<float>(route.y + 1)), brush.Get());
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
    ComPtr<IDXGISwapChain1> chain;
    IUnknown* producer = queue ? static_cast<IUnknown*>(queue) : device11.Get();
    BACKEND_EXPECT(SUCCEEDED(factory->CreateSwapChainForComposition(producer, &desc, nullptr, &chain)));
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
        auto frame = backend.RenderAndSubmit(chain.Get(), queue, self, [](cmm::gfx::Surface* rt, float, float) {
            rt->Clear(cmm::gfx::MakeColor(1, 1, 1, 1));
            return true;
        });
        BACKEND_EXPECT(frame.submitted);
        frame = backend.RenderAndSubmit(chain.Get(), queue, self, [](cmm::gfx::Surface* rt, float, float) {
            rt->Clear(cmm::gfx::MakeColor(0, 0, 0, 0));
            ComPtr<cmm::gfx::Brush> black, gold;
            if (!rt->CreateSolidColorBrush({0, 0, 0, 0.5f}, &black) ||
                !rt->CreateSolidColorBrush({1, 210.f / 255, 127.f / 255, 1}, &gold)) return false;
            rt->FillRectangle(cmm::gfx::MakeRect(16, 0, 32, 48), black.Get());
            rt->FillRectangle(cmm::gfx::MakeRect(32, 0, 48, 48), gold.Get());
            return true;
        });
        BACKEND_EXPECT(frame.submitted);
        Pixels pixels{};
        BACKEND_EXPECT((queue ? ReadPixels12(device, queue, chain.Get(), pixels)
                              : ReadPixels11(device11.Get(), ctx.Get(), chain.Get(), pixels)) == 0);
        const bool studio = space == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020;
        const double white = backend.GetPaperWhiteNits();
        // Reference ST 2084 codes for untouched white, half-shaded white and sRGB #FFD27F in Rec.2020.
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
        }
    }
    // A 10-bit buffer can return to SDR without a resize. Use the direct pipeline again.
    BACKEND_EXPECT(backend.RefreshBoundColorSpace(identity, sdr, true));
    const auto frame = backend.RenderAndSubmit(chain.Get(), queue, self, [](cmm::gfx::Surface* rt, float, float) {
        rt->Clear(cmm::gfx::MakeColor(1, 1, 1, 1));
        return true;
    });
    BACKEND_EXPECT(frame.submitted);
    Pixels pixels{};
    BACKEND_EXPECT((queue ? ReadPixels12(device, queue, chain.Get(), pixels)
                          : ReadPixels11(device11.Get(), ctx.Get(), chain.Get(), pixels)) == 0);
    BACKEND_EXPECT((pixels[24 * 64 + 40] & 0x3fffffffu) == 0x3fffffffu);
    backend.ReleaseAll();
    std::printf("[PASS] HDR10 composition D3D%d\n", queue ? 12 : 11);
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
        cmm::gfx::TextFormat format;
        format.SetFontSize(12.0f);
        ComPtr<cmm::gfx::Brush> brush;
        if (!target->CreateSolidColorBrush({1, 1, 1, 1}, &brush)) return false;
        target->Clear(cmm::gfx::MakeColor(0.2f, 0.4f, 0.6f, 0.5f));
        target->DrawText(L"Menu", &format, cmm::gfx::MakeRect(0, 0, 64, 48), brush.Get());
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
    auto frame = backend.RenderAndSubmit(chain.Get(), queue.Get(), self, draw);
    BACKEND_EXPECT(frame.submitted && frame.keepOpen);
    BACKEND_EXPECT(SUCCEEDED(chain->Present(0, 0)));
    for (int expected = 2; expected <= 5; ++expected) {
        frame = backend.RenderAndSubmit(chain.Get(), queue.Get(), self, draw);
        BACKEND_EXPECT(drawCount == expected && frame.submitted && frame.keepOpen);
        BACKEND_EXPECT(SUCCEEDED(chain->Present(0, 0)));
    }
    BACKEND_EXPECT(WaitQueueIdle(device.Get(), queue.Get()));

    // 帧生成路径在每个底层呈现上重用已绘制的菜单，绘制回调只执行一次。
    // The frame generation path reuses one menu draw across multiple underlying presents.
    frame = backend.RenderOverlayOnly(self, draw);
    BACKEND_EXPECT(frame.keepOpen && frame.submitted && drawCount == 6);
    for (int present = 0; present < 2; ++present) {
        frame = backend.SubmitPreparedOverlay(chain.Get(), queue.Get());
        BACKEND_EXPECT(frame.submitted && drawCount == 6);
        BACKEND_EXPECT(SUCCEEDED(chain->Present(0, 0)));
    }
    BACKEND_EXPECT(WaitQueueIdle(device.Get(), queue.Get()));

    // Rebinding the same size should still allow the next native draw.
    BACKEND_EXPECT(backend.TryReleaseGpuResourcesWithoutWait());
    queue->AddRef();
    BACKEND_EXPECT(backend.BindD3D12(chain.Get(), queue.Get(), DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, false));
    BACKEND_EXPECT(backend.IsBound());
    frame = backend.RenderAndSubmit(chain.Get(), queue.Get(), self, draw);
    BACKEND_EXPECT(frame.submitted && !frame.swapChainChanged && drawCount == 7);
    BACKEND_EXPECT(SUCCEEDED(chain->Present(0, 0)));
    BACKEND_EXPECT(WaitQueueIdle(device.Get(), queue.Get()));

    // 缓冲数变化不再算作描述不一致：帧生成的原生链与应用链缓冲数本就不同，不应因此逐帧重绑。
    // A buffer-count change no longer counts as a desc mismatch: the frame-generation native chain and the app chain differ there by design and must not trigger per-frame rebinds.
    BACKEND_EXPECT(SUCCEEDED(chain->ResizeBuffers(3, 64, 48, DXGI_FORMAT_UNKNOWN, 0)));
    frame = backend.RenderAndSubmit(chain.Get(), queue.Get(), self, draw);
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
    frame = backend.RenderAndSubmit(chain.Get(), queue.Get(), self, draw);
    BACKEND_EXPECT(frame.swapChainChanged && !frame.submitted);
    BACKEND_EXPECT(backend.TryReleaseGpuResourcesWithoutWait());
    queue->AddRef();
    BACKEND_EXPECT(backend.BindD3D12(chain.Get(), queue.Get(), DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, false));
    BACKEND_EXPECT(backend.GetWidth() == 96 && backend.GetHeight() == 72);
    frame = backend.RenderAndSubmit(chain.Get(), queue.Get(), self, draw);
    BACKEND_EXPECT(frame.submitted && !frame.swapChainChanged);
    BACKEND_EXPECT(SUCCEEDED(chain->Present(0, 0)));
    BACKEND_EXPECT(WaitQueueIdle(device.Get(), queue.Get()));

    // 4. 游戏释放旧交换链并在同一 HWND 上新建（DLSS/显示模式切换）；仍被引用的旧链会让创建失败。
    // 4. The game releases the old chain and creates a new one on the same HWND (DLSS / display-mode switch); a still-referenced old chain makes creation fail.
    chain.Reset();
    ComPtr<IDXGISwapChain> recreated;
    const HRESULT recreateHr = CreateChain(factory.Get(), queue.Get(), hwnd, &recreated);
    if (FAILED(recreateHr)) std::fprintf(stderr, "recreate hr=0x%08X\n", static_cast<unsigned>(recreateHr));
    BACKEND_EXPECT(SUCCEEDED(recreateHr) && recreated);

    // A failed pipeline setup must skip submission and keep the menu open.
    cmm::hook::PresentBackend fallback;
    queue->AddRef();
    BACKEND_EXPECT(fallback.BindD3D12(recreated.Get(), queue.Get(), DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, false));
    BACKEND_EXPECT(fallback.SimulateFailedGpuInit());
    const auto unavailable = fallback.RenderAndSubmit(recreated.Get(), queue.Get(), self, draw);
    BACKEND_EXPECT(!unavailable.submitted && unavailable.keepOpen && !unavailable.swapChainChanged);
    BACKEND_EXPECT(WaitQueueIdle(device.Get(), queue.Get()));
    fallback.ReleaseAll();

    BACKEND_EXPECT(WaitQueueIdle(device.Get(), queue.Get()));
    backend.ReleaseAll();
    BACKEND_EXPECT(VerifyHdr10(factory.Get(), device.Get(), queue.Get(), warp.Get()) == 0);
    BACKEND_EXPECT(VerifyHdr10(factory.Get(), nullptr, nullptr, warp.Get()) == 0);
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
    BACKEND_EXPECT(SUCCEEDED(first->Wait(gate.Get(), 1)));
    struct OpenGate {
        ID3D12Fence* gate;
        ~OpenGate() { gate->Signal(1); }
    } unblockOnExit{gate.Get()};

    // 第一条队列暂停，两条队列都合成已准备好的同一帧，第二条队列必须等第一条完成。
    // Stall the first queue, submit the same prepared frame to both and verify the second cannot overtake the first.
    BACKEND_EXPECT(backend.SubmitPreparedOverlay(chain, first).submitted);
    BACKEND_EXPECT(SUCCEEDED(chain->Present(0, 0)));
    BACKEND_EXPECT(chain3->GetCurrentBackBufferIndex() == 1);
    BACKEND_EXPECT(cmm::hook::testing::CheckNativeQueue(chain3.Get(), first, queues, second.Get()));
    BACKEND_EXPECT(backend.SubmitPreparedOverlay(chain, second.Get()).submitted);
    BACKEND_EXPECT(SUCCEEDED(second->Signal(done.Get(), 1)));
    BACKEND_EXPECT(WaitForSingleObject(event.handle, 100) == WAIT_TIMEOUT);
    BACKEND_EXPECT(!backend.TryReleaseGpuResourcesWithoutWait());
    backend.ReleaseAll();
    BACKEND_EXPECT(backend.IsBound());
    BACKEND_EXPECT(done->GetCompletedValue() == 0);
    BACKEND_EXPECT(SUCCEEDED(gate->Signal(1)));
    BACKEND_EXPECT(WaitForSingleObject(event.handle, 5000) == WAIT_OBJECT_0);
    BACKEND_EXPECT(done->GetCompletedValue() == 1);
    queues[1] = first;
    BACKEND_EXPECT(SUCCEEDED(chain3->ResizeBuffers1(2, 64, 48, DXGI_FORMAT_UNKNOWN, 0, nodeMasks, queues)));
    std::printf("[PASS] TestQueueSwitch\n");
    return 0;
}
