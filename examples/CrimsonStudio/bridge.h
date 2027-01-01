#pragma once
#include <crimson_mod_menu.hpp>
#include <wrl/client.h>
#include <dxgi1_6.h>
#include <d3d12.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <mutex>
#include <atomic>
#include <stdexcept>
#include <source_location>
#include <string>
using Microsoft::WRL::ComPtr;
template <class T> using Ptr = ComPtr<T>;
using Tex = Ptr<ID3D11Texture2D>;
using SRV = Ptr<ID3D11ShaderResourceView>;
using RTV = Ptr<ID3D11RenderTargetView>;
inline void check(HRESULT hr, std::source_location at = std::source_location::current()) {
    if (FAILED(hr)) {
        char buf[64];
        sprintf_s(buf, "DirectX or media error 0x%08X", (unsigned)hr);
        throw std::runtime_error(std::string(buf) + " " + at.file_name() + " line " + std::to_string(at.line()));
    }
}
// 项目文件使用固定编号，筛选下拉选项不能改变编码器的含义。
// Project files store stable IDs independent of the filtered picker positions.
struct EncoderCaps {
    bool sdr[4]{}, direct[4]{}, directHdr[4]{};
    bool hdr10 = false;
    bool encodesHdr(int codec) const {
        return (codec == 2 && hdr10) || (codec > 0 && codec <= 3 && directHdr[codec]);
    }
    int select(int requested, bool hdrSource, bool hdrVideo) const {
        if (requested > 0 && requested <= 3 && sdr[requested])
            return requested;
        if (hdrSource && hdrVideo && hdr10)
            return 2;
        if (hdrSource && hdrVideo && directHdr[3])
            return 3;
        for (int i : {1, 2, 3})
            if (sdr[i])
                return i;
        return 0;
    }
};
struct GPU {
    UINT vendor = 0;
    LUID adapterId{};
    EncoderCaps caps;
    Ptr<ID3D11Device> dev;
    Ptr<ID3D11DeviceContext> ctx;
    void init(LUID id) {
        Ptr<IDXGIFactory4> factory;
        Ptr<IDXGIAdapter> adapter;
        check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        check(factory->EnumAdapterByLuid(id, IID_PPV_ARGS(&adapter)));
        DXGI_ADAPTER_DESC desc{};
        check(adapter->GetDesc(&desc));
        vendor = desc.VendorId;
        adapterId = id;
        check(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0,
                                D3D11_SDK_VERSION, &dev, nullptr, &ctx));
        Ptr<ID3D11Multithread> mt;
        check(ctx.As(&mt));
        mt->SetMultithreadProtected(TRUE);
    }
    Tex make(UINT w, UINT h, DXGI_FORMAT fmt = DXGI_FORMAT_B8G8R8A8_UNORM,
             UINT flags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w;
        d.Height = h;
        d.ArraySize = d.MipLevels = d.SampleDesc.Count = 1;
        d.Format = fmt;
        d.BindFlags = flags;
        Tex t;
        check(dev->CreateTexture2D(&d, nullptr, &t));
        return t;
    }
    SRV view(const Tex& t) {
        SRV s;
        check(dev->CreateShaderResourceView(t.Get(), nullptr, &s));
        return s;
    }
    RTV target(const Tex& t) {
        RTV r;
        check(dev->CreateRenderTargetView(t.Get(), nullptr, &r));
        return r;
    }
};
struct StudioWake {
    HANDLE handle = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ~StudioWake() {
        if (handle)
            CloseHandle(handle);
    }
    void notify() const noexcept {
        SetEvent(handle);
    }
    void wait(DWORD timeout) const {
        if (WaitForSingleObject(handle, timeout) == WAIT_FAILED)
            throw std::runtime_error("Studio wait failed");
    }
};
// 自动重置事件只负责唤醒。按键状态、待处理命令和围栏值始终由各自的所有者保存。
// An auto-reset event only wakes the worker. Commands, key states and fence values stay with their owners.
static StudioWake& studioWake() {
    static StudioWake wake;
    return wake;
}
// 游戏队列在回调结束前把帧复制到私有纹理。两个设备都完成后才允许复用槽位。
// Copy on the game queue before returning the frame. Recycle a slot only after both devices finish.
struct Bridge {
    struct Slot {
        Ptr<ID3D12CommandAllocator> allocator;
        Ptr<ID3D12GraphicsCommandList> list;
        Ptr<ID3D12Resource> shared, source;
        Ptr<ID3D12Fence> ready;
        Tex opened;
        Ptr<ID3D11Query> done;
        uint64_t serial = 0, stamp = 0, frameIndex = 0;
        bool pending = false, reading = false;
        uint32_t hdr = 0;
        float white = 80;
    };
    Slot ring[3];
    std::mutex gate;
    Ptr<ID3D12Device> device;
    D3D12_RESOURCE_DESC desc{};
    UINT source = 1;
    bool changed = false;
    std::atomic_bool failed{false};
    uint64_t counter = 0, seen = 0, stamp = 0, frameIndex = 0;
    // 在提交共享纹理拷贝前过滤普通录像的多余帧。零值保证预览和外部推流按原帧率工作。
    // Skip early frames before the shared copy. Zero preserves the full preview and streaming cadence.
    std::atomic<uint64_t> earliest{0};
    uint32_t hdr = 0;
    float white = 80;
    Tex raw;
    SRV input;
    void select(UINT s) {
        std::lock_guard l(gate);
        earliest = 0;
        source = s;
        changed = true;
    }
    static void frame(const CrimsonGpuFrame* f, void* data) noexcept {
        if (!f || !f->d3d12_device || !f->d3d12_resource || !f->d3d12_command_queue)
            return;
        auto& b = *(Bridge*)data;
        std::unique_lock lock(b.gate, std::try_to_lock);
        if (!lock || b.source != f->source || b.failed)
            return;
        auto d = static_cast<ID3D12Device*>(f->d3d12_device);
        auto q = static_cast<ID3D12CommandQueue*>(f->d3d12_command_queue);
        auto t = static_cast<ID3D12Resource*>(f->d3d12_resource);
        if (!b.device)
            b.device = d;
        if (b.device.Get() != d || q->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) {
            b.failed = true;
            return;
        }
        if (b.desc.Width != f->width || b.desc.Height != f->height ||
            b.desc.Format != DXGI_FORMAT(f->dxgi_format)) {
            b.desc = t->GetDesc();
            b.changed = true;
        }
        if (b.changed) {
            studioWake().notify();
            return;
        }
        if (f->timestamp_qpc < b.earliest.load(std::memory_order_relaxed))
            return;
        for (auto& s : b.ring) {
            if (s.pending || s.reading || !s.list)
                continue;
            if (FAILED(s.allocator->Reset()) || FAILED(s.list->Reset(s.allocator.Get(), nullptr))) {
                b.failed = true;
                return;
            }
            s.source = t;
            s.list->CopyResource(s.shared.Get(), t);
            if (FAILED(s.list->Close())) {
                b.failed = true;
                return;
            }
            ID3D12CommandList* cmd = s.list.Get();
            q->ExecuteCommandLists(1, &cmd);
            s.serial = ++b.counter;
            s.pending = true;
            s.stamp = f->timestamp_qpc;
            s.frameIndex = f->frame_index;
            s.hdr = f->hdr_mode;
            s.white = f->paper_white_nits;
            // 提交后由 GPU 唤醒工作线程，不在游戏线程等待复制。
            // The GPU wakes the worker after copying. Never wait on the game thread.
            if (FAILED(q->Signal(s.ready.Get(), s.serial)) ||
                FAILED(s.ready->SetEventOnCompletion(s.serial, studioWake().handle))) {
                b.failed = true;
                studioWake().notify();
            }
            return;
        }
        studioWake().notify();
    }
    // 退回游戏后异步回收显存，绝不在回调里等待 GPU。
    // Reclaim memory asynchronously on exit without waiting for the GPU inside a callback.
    bool retire(GPU& gpu) {
        std::lock_guard lock(gate);
        for (auto& s : ring) {
            if (s.pending && s.ready->GetCompletedValue() < s.serial)
                return false;
            if (s.reading && gpu.ctx->GetData(s.done.Get(), nullptr, 0, 0) == S_FALSE)
                return false;
        }
        for (auto& s : ring)
            s = Slot{};
        input.Reset();
        raw.Reset();
        desc = {};
        stamp = 0;
        changed = false;
        return true;
    }
    bool receive(GPU& gpu) {
        std::lock_guard lock(gate);
        if (failed)
            throw std::runtime_error("Capture queue failure");
        if (!device || !desc.Width)
            return false;
        if (!gpu.dev)
            gpu.init(device->GetAdapterLuid());
        Slot* best = nullptr;
        bool busy = false;
        for (auto& s : ring) {
            if (s.reading) {
                auto hr = gpu.ctx->GetData(s.done.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
                check(hr);
                s.reading = hr != S_OK;
                busy |= s.reading;
            }
            if (!s.pending)
                continue;
            auto completed = s.ready->GetCompletedValue();
            if (completed == UINT64_MAX)
                throw std::runtime_error("GPU removed");
            if (completed < s.serial) {
                busy = true;
                continue;
            }
            s.pending = false;
            s.source.Reset();
            if (s.serial > seen && (!best || best->serial < s.serial))
                best = &s;
        }
        if (changed) {
            stamp = 0;
            input.Reset();
            raw.Reset();
            if (busy)
                return false;
            Ptr<ID3D11Device1> d;
            check(gpu.dev.As(&d));
            raw = gpu.make((UINT)desc.Width, desc.Height, desc.Format, D3D11_BIND_SHADER_RESOURCE);
            input = gpu.view(raw);
            for (auto& s : ring) {
                s = Slot{};
                D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
                auto spec = desc;
                spec.Flags =
                    D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
                check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &spec,
                                                      D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                      IID_PPV_ARGS(&s.shared)));
                HANDLE h = nullptr;
                check(device->CreateSharedHandle(s.shared.Get(), nullptr, GENERIC_ALL, nullptr, &h));
                auto hr = d->OpenSharedResource1(h, IID_PPV_ARGS(&s.opened));
                CloseHandle(h);
                check(hr);
                check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&s.allocator)));
                check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, s.allocator.Get(), nullptr,
                                                IID_PPV_ARGS(&s.list)));
                check(s.list->Close());
                check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&s.ready)));
                D3D11_QUERY_DESC q{D3D11_QUERY_EVENT};
                check(d->CreateQuery(&q, &s.done));
            }
            changed = false;
            seen = counter;
            stamp = 0;
            return false;
        }
        if (!best)
            return false;
        gpu.ctx->CopyResource(raw.Get(), best->opened.Get());
        gpu.ctx->End(best->done.Get());
        gpu.ctx->Flush();
        best->reading = true;
        seen = best->serial;
        stamp = best->stamp;
        frameIndex = best->frameIndex;
        hdr = best->hdr;
        white = best->white;
        return true;
    }
};