#include "overlay/hook/cmm_present_backend.h"

#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <cstdio>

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

}

// 后端绘制过一帧后，游戏仍须能 ResizeBuffers 并在同一 HWND 上重建交换链（后端不得跨帧持有 backbuffer / 交换链引用）。
// After the backend drew a frame the game must still be able to ResizeBuffers and recreate its swap chain on the same HWND
// (the backend must not hold back-buffer / swap-chain references across frames).
int TestPresentBackendBackBufferLifetime() {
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

    const cmm::hook::PresentRenderCallback draw = [](ID2D1RenderTarget* target, float, float) {
        target->Clear(D2D1::ColorF(0.2f, 0.4f, 0.6f, 0.5f));
        return true;
    };
    const HMODULE self = GetModuleHandleW(nullptr);
    cmm::hook::PresentBackend backend;

    // 1. 绑定并绘制一帧，然后像游戏一样 Present 并清空队列。
    // 1. Bind and draw one frame, then Present and flush the queue like the game does.
    queue->AddRef();
    BACKEND_EXPECT(backend.BindD3D12(chain.Get(), queue.Get(), DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, false));
    auto frame = backend.RenderAndSubmit(chain.Get(), queue.Get(), self, draw);
    BACKEND_EXPECT(frame.submitted && frame.keepOpen);
    BACKEND_EXPECT(SUCCEEDED(chain->Present(0, 0)));
    BACKEND_EXPECT(WaitQueueIdle(device.Get(), queue.Get()));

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

    BACKEND_EXPECT(WaitQueueIdle(device.Get(), queue.Get()));
    backend.ReleaseAll();
    std::printf("[PASS] TestPresentBackendBackBufferLifetime\n");
    return 0;
}
