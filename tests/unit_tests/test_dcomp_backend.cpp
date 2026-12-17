#include "rendering/cmm_gfx.h"
#include "overlay/cmm_dcomp_backend.h"
#include "overlay/cmm_dcomp_render_target.h"
#include "rendering/cmm_native_composition.h"
#include "rendering/cmm_gpu_draw.h"
#include "overlay/cmm_system_fonts.h"
#include <wrl/client.h>

#include <cstdio>
#include <thread>

// 文件用途：验证 Crimson Route 独立 DirectComposition 后端复用 CMM 配置入口并拒绝空游戏窗口。
// File purpose: verify the Crimson Route independent DirectComposition backend reuses the CMM configuration entry and rejects a null game window.
namespace cmm {
namespace {
constexpr UINT kProbeMessage = WM_APP + 1;
LRESULT CALLBACK ProbeProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == kProbeMessage) return 73;
    return DefWindowProcW(window, message, wParam, lParam);
}

// 从另一线程给宿主发送同步消息。普通句柄等待会让发送方超时。
// Send a synchronous message to the host from another thread. A plain handle wait makes the sender time out.
bool VerifyWorkerMessageDispatch() {
    WNDCLASSW cls{};
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpfnWndProc = ProbeProcedure;
    cls.lpszClassName = L"CrimsonModMenu.DcompWorkerTest";
    if (!RegisterClassW(&cls)) return false;
    HWND window = CreateWindowExW(0, cls.lpszClassName, L"", 0, 0, 0, 0, 0,
                                  HWND_MESSAGE, nullptr, cls.hInstance, nullptr);
    HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    bool ok = false;
    if (window && done) {
        bool replied = false;
        std::thread sender([&] {
            DWORD_PTR reply = 0;
            replied = SendMessageTimeoutW(window, kProbeMessage, 0, 0, SMTO_BLOCK,
                                          1000, &reply) && reply == 73;
            SetEvent(done);
        });
        const DWORD result = DcompBackend::WaitForWorkerEvents(1, &done, 3000);
        sender.join();
        ok = replied && result == WAIT_OBJECT_0 &&
             DcompBackend::WaitForWorkerEvents(1, &done, 16) == WAIT_TIMEOUT;
    }
    if (done) CloseHandle(done);
    if (window) DestroyWindow(window);
    UnregisterClassW(cls.lpszClassName, cls.hInstance);
    return ok;
}
}
struct DcompBackendTestAccess {
    static bool VerifyDiscovery() {
        HINSTANCE module = GetModuleHandleW(nullptr);
        const wchar_t* gameClass = L"CrimsonModMenu.GameWindowTest";
        const wchar_t* hostClass = L"CrimsonModMenu.IndependentOverlayHost";
        WNDCLASSW cls{};
        cls.lpfnWndProc = ProbeProcedure;
        cls.hInstance = module;
        cls.lpszClassName = gameClass;
        if (!RegisterClassW(&cls)) return false;
        HWND auxiliary = CreateWindowExW(WS_EX_TOOLWINDOW, gameClass, L"", WS_POPUP,
            -600, -600, 192, 144, nullptr, nullptr, module, nullptr);
        HWND game = CreateWindowExW(0, gameClass, L"", WS_POPUP,
            -600, -600, 120, 80, nullptr, nullptr, module, nullptr);
        HWND captured = CreateWindowExW(0, gameClass, L"", WS_POPUP,
            -600, -600, 64, 48, nullptr, nullptr, module, nullptr);
        bool valid = auxiliary && game && captured;
        int prepares = 0;
        HWND preparedWindow = nullptr;
        auto prepare = [&](HWND hwnd) {
            preparedWindow = hwnd;
            ++prepares;
            return false;
        };
        if (valid) {
            ShowWindow(auxiliary, SW_SHOWNOACTIVATE);
            DcompBackend backend;
            backend.Configure(module, prepare, {});
            backend.Tick(nullptr, true);
            valid = !backend.GameWindow() && prepares == 0;
        }
        if (valid) {
            // 注册冲突的宿主类以模拟图形宿主初始化失败，帧准备不应启用输入。
            // Occupy the host class to force host initialization failure and verify frame preparation cannot enable input.
            ShowWindow(game, SW_SHOWNOACTIVATE);
            cls.lpszClassName = hostClass;
            valid = RegisterClassW(&cls) != 0;
            if (valid) {
                DcompBackend backend;
                backend.Configure(module, prepare, {});
                backend.Tick(nullptr, true);
                valid = !backend.GameWindow() && prepares == 0;
                backend.Release();
                valid = UnregisterClassW(hostClass, module) && valid;
            }
        }
        if (valid) {
            DcompBackend backend;
            backend.Configure(module, prepare, {});
            backend.Tick(nullptr, true);
            valid = backend.GameWindow() == game && preparedWindow == game && prepares == 1;
            ShowWindow(captured, SW_SHOWNOACTIVATE);
            backend.Tick(captured, true);
            valid = valid && backend.GameWindow() == captured && preparedWindow == captured && prepares == 2;
        }
        if (captured) DestroyWindow(captured);
        if (game) DestroyWindow(game);
        if (auxiliary) DestroyWindow(auxiliary);
        UnregisterClassW(gameClass, module);
        return valid;
    }

    static bool Verify() {
        DcompBackend backend;
        bool rendered = false;
        backend.Configure(GetModuleHandleW(nullptr),
            [](HWND) { return true; },
            [&rendered](cmm::gfx::Surface* target, float, float) {
                rendered = target != nullptr;
                return true;
            });
        backend.Tick();
        if (rendered || backend.GameWindow() || backend.Create(nullptr, 64, 48)) return false;
        const HWND parent = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"",
            WS_POPUP | WS_VISIBLE, -512, -512, 64, 48, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!parent) return false;
        struct WindowScope { HWND hwnd; ~WindowScope() { DestroyWindow(hwnd); } } scope{parent};
        cmm::gfx::Surface* firstTarget = nullptr;
        Microsoft::WRL::ComPtr<cmm::gfx::Brush> brush;
        int draws = 0;
        bool valid = true;
        bool active = true;
        backend.Configure(GetModuleHandleW(nullptr), [&](HWND) { return active; },
            [&](cmm::gfx::Surface* target, float width, float height) {
                cr_output::DcompTargetEntry entry{};
                RECT client{};
                GetClientRect(parent, &client);
                valid = valid && cr_output::GetDcompTargetEntry(&entry) && entry.target == target &&
                        target->Ready() && width == client.right && height == client.bottom;
                if (!firstTarget) {
                    firstTarget = target;
                    valid = valid && target->CreateSolidColorBrush(
                        cmm::gfx::MakeColor(1, 1, 1, 1), &brush);
                }
                valid = valid && firstTarget == target;
                if (brush) target->FillRectangle(cmm::gfx::MakeRect(0, 0, width, height), brush.Get());
                ++draws;
                return true;
            });
        if (!backend.Create(parent, 64, 48)) return false;
        backend.Tick();
        backend.Tick();
        active = false;
        backend.Tick();
        active = true;
        if (!SetWindowPos(parent, nullptr, 0, 0, 96, 72, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE))
            return false;
        backend.Tick();
        backend.Tick();
        cr_output::DcompTargetEntry entry{};
        backend.Release();
        return valid && draws == 4 && !cr_output::GetDcompTargetEntry(&entry);
    }
};
}

// 在延迟上下文实际执行绘制，检查回读像素与预乘颜色。
// Execute draws through a deferred context and verify readback pixels and premultiplied color.
static bool TestNativeDraw11() {
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> immediate;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &immediate))) return false;
    ComPtr<ID3D11DeviceContext> deferred;
    if (FAILED(device->CreateDeferredContext(0, &deferred))) return false;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = 32;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> image;
    ComPtr<ID3D11RenderTargetView> target;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &image)) ||
        FAILED(device->CreateRenderTargetView(image.Get(), nullptr, &target))) return false;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) return false;

    constexpr float transparent[4]{};
    deferred->ClearRenderTargetView(target.Get(), transparent);
    CrimsonDrawCommand command{};
    command.kind = CRIMSON_DRAW_FILL_ELLIPSE;
    command.left = command.top = 4;
    command.right = command.bottom = 28;
    command.color = {255,0,0,128};
    cmm::rendering::GpuDrawBatch batch;
    batch.Begin(nullptr);
    cmm::rendering::GpuDraw11 renderer;
    if (!batch.Append(&command, 1) || !renderer.Initialize(device.Get()) ||
        !renderer.Record(deferred.Get(), target.Get(), 32, 32, batch)) return false;
    deferred->OMSetRenderTargets(0, nullptr, nullptr);
    ComPtr<ID3D11CommandList> commands;
    if (FAILED(deferred->FinishCommandList(FALSE, &commands))) return false;
    immediate->ExecuteCommandList(commands.Get(), TRUE);
    immediate->CopyResource(staging.Get(), image.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(immediate->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
    const auto* pixels = static_cast<const std::uint8_t*>(mapped.pData);
    const auto* center = pixels + mapped.RowPitch * 16 + 16 * 4;
    const bool result = center[2] == 128 && center[3] == 128 && pixels[3] == 0;
    immediate->Unmap(staging.Get(), 0);
    return result;
}

int TestNativeComposition() {
    if (!TestNativeDraw11()) {
        std::puts("[FAIL] TestNativeDraw11");
        return 1;
    }
    std::puts("[PASS] TestNativeDraw11");
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D12Device> device;
    if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
        std::printf("[SKIP] Native composition requires hardware D3D12\n");
        return 0;
    }

    D3D12_COMMAND_QUEUE_DESC desc{};
    desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ComPtr<ID3D12CommandQueue> queue;
    if (FAILED(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)))) return 1;
    HWND window = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                 L"STATIC", L"", WS_POPUP, 0, 0, 64, 48,
                                 nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) return 1;

    const HRESULT result = [&] {
        cmm::rendering::NativeComposition composition;
        HRESULT hr = composition.Initialize(window, queue.Get(), 64, 48);
        if (FAILED(hr)) return hr;
        ComPtr<ID3D12Resource> buffer;
        const auto index = composition.SwapChain()->GetCurrentBackBufferIndex();
        hr = composition.SwapChain()->GetBuffer(index, IID_PPV_ARGS(&buffer));
        if (FAILED(hr)) return hr;
        const auto texture = buffer->GetDesc();
        if (texture.Width != 64 || texture.Height != 48 || texture.Format != DXGI_FORMAT_B8G8R8A8_UNORM)
            return E_UNEXPECTED;
        ComPtr<ID3D12DescriptorHeap> heap;
        D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
        heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        heapDesc.NumDescriptors = 1;
        if (FAILED(hr = device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&heap)))) return hr;
        const auto rtv = heap->GetCPUDescriptorHandleForHeapStart();
        device->CreateRenderTargetView(buffer.Get(), nullptr, rtv);
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> list;
        ComPtr<ID3D12Fence> fence;
        if (FAILED(hr = device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))) return hr;
        if (FAILED(hr = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(),
                                                 nullptr, IID_PPV_ARGS(&list)))) return hr;
        if (FAILED(hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return hr;
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition = {buffer.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                              D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET};
        list->ResourceBarrier(1, &barrier);
        constexpr float sampleColor[]{0.05f, 0.15f, 0.3f, 0.5f};
        list->ClearRenderTargetView(rtv, sampleColor, 0, nullptr);

        auto font = cmm::OpenInstalledFont(L"Segoe UI");
        if (!font) font = cmm::OpenInstalledFont({});
        if (!font) return E_FAIL;

        const std::uint8_t image[]{0,255,0,255};
        CrimsonDrawCommand commands[3]{};
        commands[0].kind = CRIMSON_DRAW_FILL_ROUNDED_RECT;
        commands[0].left = 4; commands[0].top = 4; commands[0].right = 24; commands[0].bottom = 24;
        commands[0].radius = 4; commands[0].color = {255,0,0,255};
        commands[1].kind = CRIMSON_DRAW_BGRA;
        commands[1].left = 32; commands[1].top = 4; commands[1].right = 48; commands[1].bottom = 24;
        commands[1].pixels = image; commands[1].pixel_width = 1; commands[1].pixel_height = 1;
        commands[1].stride = 4; commands[1].byte_count = 4;
        commands[2].kind = CRIMSON_DRAW_TEXT_UTF8;
        commands[2].left = 4; commands[2].top = 24; commands[2].right = 24; commands[2].bottom = 47;
        commands[2].utf8 = "A";
        cmm::rendering::GpuDrawBatch batch;
        batch.Begin(font.get());
        if (!batch.Append(commands, 3)) return E_FAIL;
        cmm::rendering::GpuDraw12 renderer;
        if (!renderer.Initialize(device.Get(), texture.Format, 1) ||
            !renderer.Record(list.Get(), 0, rtv, 64, 48, batch)) return E_FAIL;

        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        UINT64 totalBytes{};
        device->GetCopyableFootprints(&texture, 0, 1, 0, &footprint, nullptr, nullptr, &totalBytes);
        D3D12_HEAP_PROPERTIES readbackHeap{};
        readbackHeap.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC readbackDesc{};
        readbackDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        readbackDesc.Width = totalBytes;
        readbackDesc.Height = readbackDesc.DepthOrArraySize = readbackDesc.MipLevels = 1;
        readbackDesc.SampleDesc.Count = 1;
        readbackDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> readback;
        if (FAILED(hr = device->CreateCommittedResource(&readbackHeap, D3D12_HEAP_FLAG_NONE,
            &readbackDesc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))) return hr;

        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        list->ResourceBarrier(1, &barrier);
        D3D12_TEXTURE_COPY_LOCATION source{};
        source.pResource = buffer.Get();
        D3D12_TEXTURE_COPY_LOCATION destination{};
        destination.pResource = readback.Get();
        destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        destination.PlacedFootprint = footprint;
        list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        list->ResourceBarrier(1, &barrier);
        if (FAILED(hr = list->Close())) return hr;
        ID3D12CommandList* const lists[]{list.Get()};
        queue->ExecuteCommandLists(1, lists);
        if (FAILED(hr = queue->Signal(fence.Get(), 1))) return hr;
        if (FAILED(hr = fence->SetEventOnCompletion(1, nullptr))) return hr;
        void* mapped = nullptr;
        const D3D12_RANGE readRange{0, static_cast<size_t>(totalBytes)};
        if (FAILED(hr = readback->Map(0, &readRange, &mapped))) return hr;
        const auto pixel = [&](unsigned x, unsigned y) {
            return static_cast<const std::uint8_t*>(mapped) + size_t(y) * footprint.Footprint.RowPitch + x * 4;
        };
        const auto* rect = pixel(14, 14);
        const auto* bitmap = pixel(40, 14);
        bool textDrawn = false;
        for (unsigned y = 24; y < 47; ++y)
            for (unsigned x = 4; x < 24; ++x)
                textDrawn |= pixel(x,y)[2] > 170 && pixel(x,y)[1] > 170;
        const bool verified = rect[2] == 255 && rect[1] == 0 && rect[3] == 255 &&
                              bitmap[1] > 240 && bitmap[2] < 10 && textDrawn;
        const D3D12_RANGE noWrite{};
        readback->Unmap(0, &noWrite);
        return verified ? composition.SwapChain()->Present(0, 0) : E_FAIL;
    }();
    DestroyWindow(window);
    std::printf("[%s] TestNativeComposition (HRESULT %08lX)\n", SUCCEEDED(result) ? "PASS" : "FAIL",
                static_cast<unsigned long>(result));
    return FAILED(result) ? 1 : 0;
}

int TestDcompBackend() {
    if (TestNativeComposition() != 0) return 1;
    const bool result = cmm::VerifyWorkerMessageDispatch() && cmm::DcompBackendTestAccess::VerifyDiscovery() &&
                        cmm::DcompBackendTestAccess::Verify();
    std::printf("[%s] TestDcompBackend\n", result ? "PASS" : "FAIL");
    return result ? 0 : 1;
}
