#include "rendering/cmm_gfx.h"
#include "rendering/cmm_gpu_draw.h"
#include "overlay/hook/cmm_dxgi_hook.h"
#include "overlay/hook/cmm_frame_capture.h"
#include "ui_hook/cmm_ui_hook.h"
#include "test_api_access.h"
#include "mod_discovery/cmm_registry.h"

#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <cstdio>
#include <cstring>
#include <vector>

// 本文件：滤镜通行的像素验证 —— 模糊、投影与颜色矩阵各一个已知形状，D3D11 与 D3D12 逐像素对照。
// This file: pixel proof for the filter passes — one known shape each for blur, drop shadow and the colour
// matrix, with D3D11 and D3D12 compared pixel for pixel. Two hand-written pass chains are exactly where drift
// hides, so the cross-backend comparison is the assertion that matters; the per-backend samples state what the
// effect did on its own.
//
// 几何的取法让每个断言都能从高斯函数推出，而不是拟合实测值：方块 32x32，模糊 sigma 4，
// 因此中心距每条边 4 sigma，归一化核之下应当接近不透明；距边 2 像素的采样点处于过渡带；
// 图层范围之外的点合成从不触碰，必须严格为零。
// The geometry is chosen so every assertion follows from the Gaussian instead of being fitted to a measurement:
// a 32x32 square blurred with sigma 4 puts the centre 4 sigma from every edge, so the normalized kernel leaves it
// near opaque; a sample 2 px outside an edge sits in the transition band; and a point outside the layer bounds is
// never touched by the composite and must stay exactly zero.

#define CMM_EXPECT_FILTER(condition) do { \
    if (!(condition)) { \
        std::fprintf(stderr, "Assertion failed: %s (%s:%d)\n", #condition, __FILE__, __LINE__); \
        return 1; \
    } \
} while (0)

namespace {

using Microsoft::WRL::ComPtr;
using cmm::rendering::GpuDraw11;
using cmm::rendering::GpuDraw12;
using cmm::rendering::GpuDrawBatch;
using cmm::rendering::Rect;

constexpr unsigned kSize = 64;
constexpr unsigned kPixels = kSize * kSize * 4;

// 已知形状：32x32 不透明白方块，中心 (32,32)，图层范围 (4,4)-(60,60)。
// The known shape: a 32x32 opaque white square centred at (32,32) inside layer bounds (4,4)-(60,60).
constexpr float kSquareLeft = 16.0f;
constexpr float kSquareTop = 16.0f;
constexpr float kSquareRight = 48.0f;
constexpr float kSquareBottom = 48.0f;
constexpr float kLayerLeft = 4.0f;
constexpr float kLayerTop = 4.0f;
constexpr float kLayerRight = 60.0f;
constexpr float kLayerBottom = 60.0f;

const CrimsonColorRGBA kWhite{255, 255, 255, 255};

// ---------------------------------------------------------------- D3D11 fixture

struct Target11 {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> image;
    ComPtr<ID3D11Texture2D> staging;
    ComPtr<ID3D11RenderTargetView> rtv;
    GpuDraw11 renderer;

    bool Initialize() {
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                     nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context))) return false;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = kSize;
        desc.Height = kSize;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &image)) ||
            FAILED(device->CreateRenderTargetView(image.Get(), nullptr, &rtv))) return false;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) return false;
        return renderer.Initialize(device.Get());
    }

    bool Render(const GpuDrawBatch& batch, std::vector<std::uint8_t>& pixels) {
        const float clear[4]{};
        context->ClearRenderTargetView(rtv.Get(), clear);
        if (!renderer.Record(context.Get(), rtv.Get(), kSize, kSize, batch)) return false;
        context->CopyResource(staging.Get(), image.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
        pixels.resize(kPixels);
        const auto* source = static_cast<const std::uint8_t*>(mapped.pData);
        for (unsigned y = 0; y < kSize; ++y)
            std::memcpy(pixels.data() + std::size_t(y) * kSize * 4u, source + std::size_t(y) * mapped.RowPitch,
                        kSize * 4u);
        context->Unmap(staging.Get(), 0);
        return true;
    }
};

// ---------------------------------------------------------------- D3D12 fixture

struct Target12 {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D12DescriptorHeap> rtvHeap;
    ComPtr<ID3D12Resource> image;
    ComPtr<ID3D12Resource> readback;
    GpuDraw12 renderer;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    // 每帧递增的围栏值：重复使用同一个值会让 SetEventOnCompletion 立即返回，
    // 读回的就是上一帧的像素而不是本帧的。
    // A fence value that increments every frame: reusing one value makes SetEventOnCompletion return
    // immediately, so the readback would return the previous frame's pixels instead of this frame's.
    UINT64 fenceValue = 0;

    bool Initialize() {
        ComPtr<IDXGIFactory4> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
        ComPtr<IDXGIAdapter> warp;
        if (FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)))) return false;
        if (FAILED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) return false;
        D3D12_COMMAND_QUEUE_DESC queueDesc{};
        queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)))) return false;
        if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))))
            return false;
        if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                                             IID_PPV_ARGS(&list)))) return false;
        // 创建出的命令列表处于记录状态，必须先关闭，否则第一次 Render 里的 allocator->Reset 会失败。
        // A freshly created command list is in the recording state and must be closed, otherwise the first
        // Render's allocator->Reset fails.
        if (FAILED(list->Close())) return false;
        if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return false;
        D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
        heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        heapDesc.NumDescriptors = 1;
        if (FAILED(device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&rtvHeap)))) return false;

        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        heap.CreationNodeMask = heap.VisibleNodeMask = 1;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = kSize;
        desc.Height = kSize;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        const D3D12_CLEAR_VALUE clear{DXGI_FORMAT_B8G8R8A8_UNORM, {0.f, 0.f, 0.f, 0.f}};
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_RENDER_TARGET, &clear, IID_PPV_ARGS(&image)))) return false;
        device->CreateRenderTargetView(image.Get(), nullptr, rtvHeap->GetCPUDescriptorHandleForHeapStart());

        UINT64 totalBytes = 0;
        device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &totalBytes);
        D3D12_HEAP_PROPERTIES readHeap{};
        readHeap.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC readDesc{};
        readDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        readDesc.Width = totalBytes;
        readDesc.Height = readDesc.DepthOrArraySize = readDesc.MipLevels = 1;
        readDesc.SampleDesc.Count = 1;
        readDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(device->CreateCommittedResource(&readHeap, D3D12_HEAP_FLAG_NONE, &readDesc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)))) return false;
        return renderer.Initialize(device.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, 2);
    }

    bool Render(const GpuDrawBatch& batch, std::vector<std::uint8_t>& pixels, unsigned slot = 0) {
        if (FAILED(allocator->Reset()) || FAILED(list->Reset(allocator.Get(), nullptr))) return false;
        const auto rtv = rtvHeap->GetCPUDescriptorHandleForHeapStart();
        const float clear[4]{};
        list->ClearRenderTargetView(rtv, clear, 0, nullptr);
        if (!renderer.Record(list.Get(), slot, rtv, kSize, kSize, batch)) return false;
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition = {image.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                              D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE};
        list->ResourceBarrier(1, &barrier);
        D3D12_TEXTURE_COPY_LOCATION source{};
        source.pResource = image.Get();
        D3D12_TEXTURE_COPY_LOCATION destination{};
        destination.pResource = readback.Get();
        destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        destination.PlacedFootprint = footprint;
        list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        list->ResourceBarrier(1, &barrier);
        if (FAILED(list->Close())) return false;
        ID3D12CommandList* const lists[]{list.Get()};
        queue->ExecuteCommandLists(1, lists);
        ++fenceValue;
        if (FAILED(queue->Signal(fence.Get(), fenceValue))) return false;
        if (FAILED(fence->SetEventOnCompletion(fenceValue, nullptr))) return false;
        void* mapped = nullptr;
        const D3D12_RANGE readRange{0, static_cast<size_t>(footprint.Footprint.RowPitch) * kSize};
        if (FAILED(readback->Map(0, &readRange, &mapped))) return false;
        pixels.resize(kPixels);
        const auto* sourceBytes = static_cast<const std::uint8_t*>(mapped);
        for (unsigned y = 0; y < kSize; ++y)
            std::memcpy(pixels.data() + std::size_t(y) * kSize * 4u,
                        sourceBytes + std::size_t(y) * footprint.Footprint.RowPitch, kSize * 4u);
        const D3D12_RANGE noWrite{0, 0};
        readback->Unmap(0, &noWrite);
        return true;
    }
};

// ---------------------------------------------------------------- batch builders

// BGRA 目标上的一个像素：b、g、r、a。
// One pixel on the BGRA target: b, g, r, a.
struct Sample {
    int blue = 0, green = 0, red = 0, alpha = 0;
    int operator[](unsigned channel) const {
        switch (channel) {
            case 0: return blue;
            case 1: return green;
            case 2: return red;
            default: return alpha;
        }
    }
};

Sample At(const std::vector<std::uint8_t>& pixels, unsigned x, unsigned y) {
    const auto* pixel = pixels.data() + (std::size_t(y) * kSize + x) * 4u;
    return Sample{pixel[0], pixel[1], pixel[2], pixel[3]};
}

// 生成一张纯色 BGRA 图，alpha 为 255（预乘下与直通相同）。
// Build a solid BGRA image with alpha 255 (identical premultiplied and straight).
void SolidImage(std::vector<std::uint8_t>& buffer, unsigned width, unsigned height, std::uint8_t b,
                std::uint8_t g, std::uint8_t r) {
    buffer.assign(size_t(width) * height * 4, 0);
    for (size_t i = 0; i < buffer.size(); i += 4) {
        buffer[i] = b;
        buffer[i + 1] = g;
        buffer[i + 2] = r;
        buffer[i + 3] = 255;
    }
}

// 常驻图像提供者桩：按登记的标识返回纯色图，供命令级退化测试使用。
// Resident image provider stub: returns a solid image per registered identity, for the command-level
// degradation test.
// 自适应瓦片：宽高各取图集一半，四张恰好装满整个图集，第五张必定分配失败。
// Adaptive tiles: half the atlas in each dimension, so four exactly fill it and a fifth must fail.
constexpr unsigned kTileWidth = GpuDrawBatch::UiAtlasWidth / 2;
constexpr unsigned kTileHeight = GpuDrawBatch::UiAtlasHeight / 2;

struct StubProvider {
    std::uint64_t ids[8]{};
    const std::vector<std::uint8_t>* pixels[8]{};
    unsigned count = 0;

    void Add(std::uint64_t id, const std::vector<std::uint8_t>& buffer) {
        ids[count] = id;
        pixels[count] = &buffer;
        ++count;
    }

    static bool Fetch(void* context, std::uint64_t id, const std::uint8_t** pixels, unsigned* width,
                      unsigned* height, unsigned* stride, std::uint64_t* revision) {
        const auto* self = static_cast<const StubProvider*>(context);
        for (unsigned i = 0; i < self->count; ++i) {
            if (self->ids[i] != id) continue;
            *pixels = self->pixels[i]->data();
            *width = kTileWidth;
            *height = kTileHeight;
            *stride = kTileWidth * 4;
            *revision = 1;
            return true;
        }
        return false;
    }
};

CrimsonLayerFilter Filter(int kind) {
    CrimsonLayerFilter filter{};
    filter.struct_size = sizeof(filter);
    filter.kind = kind;
    filter.edge = CRIMSON_BLUR_EDGE_MIRROR;
    filter.matrix_amount = 1.0f;
    filter.spread = 0.0f;
    filter.color = {0, 0, 0, 0};
    return filter;
}

// 一个图层：范围、滤镜链、内部画已知方块。
// One layer: bounds, filter chain and the known square drawn inside it.
bool BuildLayer(GpuDrawBatch& batch, const CrimsonLayerFilter* filters, unsigned filterCount,
                float opacity = 1.0f, bool skipFallback = false) {
    CrimsonLayerEffect layer{};
    layer.struct_size = sizeof(layer);
    layer.left = kLayerLeft;
    layer.top = kLayerTop;
    layer.right = kLayerRight;
    layer.bottom = kLayerBottom;
    layer.opacity = opacity;
    layer.filter_count = filterCount;
    layer.filters = filterCount ? filters : nullptr;
    layer.include_game_frame = 0;

    CrimsonDrawPaint paint{};
    paint.struct_size = sizeof(paint);
    paint.layer = &layer;
    if (skipFallback) paint.flags |= CRIMSON_PAINT_LAYER_SKIP_FALLBACK;

    CrimsonDrawCommand commands[3]{};
    commands[0].kind = CRIMSON_DRAW_LAYER_BEGIN;
    commands[0].left = kLayerLeft;
    commands[0].top = kLayerTop;
    commands[0].right = kLayerRight;
    commands[0].bottom = kLayerBottom;
    commands[0].paint = &paint;
    commands[1].kind = CRIMSON_DRAW_FILL_RECT;
    commands[1].left = kSquareLeft;
    commands[1].top = kSquareTop;
    commands[1].right = kSquareRight;
    commands[1].bottom = kSquareBottom;
    commands[1].color = kWhite;
    commands[2].kind = CRIMSON_DRAW_LAYER_END;
    return batch.Append(commands, 3);
}

bool BuildBlur(GpuDrawBatch& batch) {
    CrimsonLayerFilter blur = Filter(CRIMSON_LAYER_BLUR);
    blur.radius = 8.0f;   // sigma = radius * 0.5 = 4
    blur.quality = 0.5f;
    return BuildLayer(batch, &blur, 1);
}

bool BuildShadow(GpuDrawBatch& batch) {
    CrimsonLayerFilter shadow = Filter(CRIMSON_LAYER_SHADOW);
    shadow.radius = 8.0f;
    shadow.quality = 1.0f;
    shadow.offset[0] = 8.0f;
    shadow.offset[1] = 0.0f;
    shadow.color = {0, 0, 0, 191};
    return BuildLayer(batch, &shadow, 1);
}

bool BuildGrade(GpuDrawBatch& batch, float amount = 1.0f) {
    CrimsonLayerFilter grade = Filter(CRIMSON_LAYER_COLOR_MATRIX);
    grade.matrix_amount = amount;
    // 红色通道归零，绿蓝与 alpha 恒等，最后一行是加性偏移（全零）。
    // Red goes to zero, green, blue and alpha stay identity, and the last row is the additive offset (all zero).
    const float matrix[20] = {
        0.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
        0.0f, 0.0f, 0.0f, 0.0f};
    std::memcpy(grade.matrix, matrix, sizeof(matrix));
    return BuildLayer(batch, &grade, 1);
}

// 被拒的滤镜链：四条滤镜超过声明的上限，图层保留但按无滤镜绘制。
// A rejected chain: four filters pass the declared cap, so the layer stays but draws unfiltered.
bool BuildRejected(GpuDrawBatch& batch) {
    CrimsonLayerFilter filters[4];
    for (auto& filter : filters) {
        filter = Filter(CRIMSON_LAYER_BLUR);
        filter.radius = 8.0f;
        filter.quality = 0.5f;
    }
    return BuildLayer(batch, filters, 4);
}

bool BuildSkip(GpuDrawBatch& batch) {
    CrimsonLayerFilter blur = Filter(CRIMSON_LAYER_BLUR);
    blur.radius = 8.0f;
    // 回退声明为跳过：拿不到离屏目标时整层不画，绝不画成不带滤镜的样子。
    // The fallback is Skip: with no offscreen target the whole layer draws nothing rather than drawing unfiltered.
    return BuildLayer(batch, &blur, 1, 1.0f, true);
}

// 边缘取样模式：方块贴着设备左边界（列 0..2），图层范围覆盖整宽，因此模糊抽样会越过纹理左边界。
// 采样点 (1,32) 处三种模式可区分：夹取对每个越界抽样都重复白色边缘像素（最亮），镜像只在前几步
// 反射回方块（居中），重复绕到右侧空白（最暗）。
// Edge sampling modes: the square sits flush against the left device edge (columns 0..2) and the layer
// spans the full width, so blur taps cross the left texture boundary. At the sample point (1,32) the
// three modes are distinguishable: clamp repeats the white edge texel for every out-of-range tap
// (brightest), mirror reflects back into the square only for the first few taps (middle), wrap wraps
// to the empty right side (darkest).
bool BuildEdge(GpuDrawBatch& batch, int edge) {
    CrimsonLayerFilter blur = Filter(CRIMSON_LAYER_BLUR);
    blur.radius = 8.0f;   // sigma = 4
    blur.quality = 1.0f;  // taps = 12
    blur.edge = edge;
    CrimsonLayerEffect layer{};
    layer.struct_size = sizeof(layer);
    layer.left = 0.0f;
    layer.top = 24.0f;
    layer.right = float(kSize);
    layer.bottom = 40.0f;
    layer.opacity = 1.0f;
    layer.filter_count = 1;
    layer.filters = &blur;
    layer.include_game_frame = 0;
    CrimsonDrawPaint paint{};
    paint.struct_size = sizeof(paint);
    paint.layer = &layer;
    CrimsonDrawCommand commands[3]{};
    commands[0].kind = CRIMSON_DRAW_LAYER_BEGIN;
    commands[0].left = layer.left;
    commands[0].top = layer.top;
    commands[0].right = layer.right;
    commands[0].bottom = layer.bottom;
    commands[0].paint = &paint;
    commands[1].kind = CRIMSON_DRAW_FILL_RECT;
    commands[1].left = 0.0f;
    commands[1].top = 30.0f;
    commands[1].right = 3.0f;
    commands[1].bottom = 34.0f;
    commands[1].color = kWhite;
    commands[2].kind = CRIMSON_DRAW_LAYER_END;
    return batch.Append(commands, 3);
}

// ---------------------------------------------------------------- comparisons

// 逐像素对照：两个后端的结果必须在 1/255 之内一致。
// Pixel for pixel: the two backends have to agree within 1/255.
int CompareBackends(const std::vector<std::uint8_t>& left, const std::vector<std::uint8_t>& right,
                    const char* label) {
    if (left.size() != right.size()) {
        std::fprintf(stderr, "%s: size mismatch %zu vs %zu\n", label, left.size(), right.size());
        return 1;
    }
    for (unsigned y = 0; y < kSize; ++y) {
        for (unsigned x = 0; x < kSize; ++x) {
            const auto a = At(left, x, y);
            const auto b = At(right, x, y);
            for (unsigned channel = 0; channel < 4; ++channel) {
                const int delta = a[channel] - b[channel];
                if (delta > 1 || delta < -1) {
                    std::fprintf(stderr,
                                 "%s: D3D11 and D3D12 disagree at (%u,%u) channel %u: %d vs %d\n",
                                 label, x, y, channel, a[channel], b[channel]);
                    return 1;
                }
            }
        }
    }
    return 0;
}

// 每个用例在两个后端上各跑一次，先断言这一侧的像素，再逐像素对照。
// Run each case once per backend, assert that side's pixels, then compare the two.
template <typename Check>
int RunBoth(const char* label, const GpuDrawBatch& batch, Target11& target11, Target12& target12, Check check) {
    std::vector<std::uint8_t> pixels11, pixels12;
    if (!target11.Render(batch, pixels11)) {
        std::fprintf(stderr, "%s: D3D11 record failed\n", label);
        return 1;
    }
    if (!target12.Render(batch, pixels12)) {
        std::fprintf(stderr, "%s: D3D12 record failed\n", label);
        return 1;
    }
    if (check(pixels11, "D3D11") != 0 || check(pixels12, "D3D12") != 0) return 1;
    return CompareBackends(pixels11, pixels12, label);
}

// 用游戏列表绘制一次后停止绘制，代理应能在进入宿主的调整回调前直接更换后台缓冲。
// Stop drawing after one game list. A proxy must be able to resize before reaching the host callback.
int CheckUiBufferResize(Target12& gpu) {
    namespace hooks = cmm::hook::testing;
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = DefWindowProcW;
    wc.lpszClassName = L"CmmResizeTest";
    CMM_EXPECT_FILTER(RegisterClassW(&wc));
    struct Window {
        HWND hwnd;
        ~Window() {
            hooks::ResetCapturedSwapChains();
            if (hwnd) DestroyWindow(hwnd);
            UnregisterClassW(L"CmmResizeTest", GetModuleHandleW(nullptr));
        }
    } window{CreateWindowW(wc.lpszClassName, L"", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr)};
    CMM_EXPECT_FILTER(window.hwnd);
    ComPtr<IDXGIFactory4> factory;
    CMM_EXPECT_FILTER(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = desc.Height = kSize;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ComPtr<IDXGISwapChain1> chain;
    CMM_EXPECT_FILTER(SUCCEEDED(factory->CreateSwapChainForHwnd(gpu.queue.Get(), window.hwnd,
        &desc, nullptr, nullptr, &chain)));
    cmm::hook::PresentTarget target;
    CMM_EXPECT_FILTER(SUCCEEDED(chain.As(&target.chain3)));
    target.chain = chain.Get();
    target.queue = gpu.queue;
    target.uiList = gpu.list.Get();
    target.SnapshotRevisionForTest();
    cmm::hook::GpuBackend backend;
    GpuDrawBatch batch;
    batch.Begin(nullptr);
    const cmm::rendering::Point triangle[]{{1, 1}, {20, 1}, {1, 20}};
    CMM_EXPECT_FILTER(batch.FillPath(triangle, 3, kWhite, nullptr));
    for (UINT height : {32u, 96u}) {
        target.index = target.chain3->GetCurrentBackBufferIndex();
        ComPtr<ID3D12Resource> color;
        CMM_EXPECT_FILTER(SUCCEEDED(chain->GetBuffer(target.index, IID_PPV_ARGS(&color))));
        target.uiColor = color.Get();
        gpu.queue->AddRef();
        CMM_EXPECT_FILTER(backend.BindD3D12(chain.Get(), gpu.queue.Get(),
            DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, false, color.Get()));
        CMM_EXPECT_FILTER(backend.GetHeight() == color->GetDesc().Height);
        CMM_EXPECT_FILTER(SUCCEEDED(gpu.allocator->Reset()));
        CMM_EXPECT_FILTER(SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)));
        CMM_EXPECT_FILTER(backend.SubmitForTest(target, batch));
        CMM_EXPECT_FILTER(SUCCEEDED(gpu.list->Close()));
        ID3D12CommandList* lists[]{gpu.list.Get()};
        gpu.queue->ExecuteCommandLists(1, lists);
        CMM_EXPECT_FILTER(backend.FinishUiList(gpu.list.Get(), gpu.queue.Get()));
        CMM_EXPECT_FILTER(SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.fenceValue)));
        CMM_EXPECT_FILTER(SUCCEEDED(gpu.fence->SetEventOnCompletion(gpu.fenceValue, nullptr)));
        target.uiColor = nullptr;
        color.Reset();
        const UINT masks[]{1, 1};
        IUnknown* queues[]{gpu.queue.Get(), gpu.queue.Get()};
        const HRESULT hr = height < kSize
            ? chain->ResizeBuffers(0, kSize, height, DXGI_FORMAT_UNKNOWN, 0)
            : target.chain3->ResizeBuffers1(2, kSize, height, DXGI_FORMAT_UNKNOWN, 0, masks, queues);
        if (FAILED(hr)) std::fprintf(stderr, "Resize to height %u failed: 0x%08X\n", height, unsigned(hr));
        CMM_EXPECT_FILTER(SUCCEEDED(hr));
        CMM_EXPECT_FILTER(SUCCEEDED(chain->GetDesc1(&desc)) && desc.Height == height);
        CMM_EXPECT_FILTER(!backend.CanSubmitOn(chain.Get()));
    }
    // 零缓冲数保留现有映射。创建失败后只借用游戏颜色附件，不解引用旧交换链。
    // Zero preserves the mapping. After failed creation borrow the game attachment without dereferencing the old chain.
    hooks::RegisterLiveChain(chain.Get(), gpu.queue.Get(), window.hwnd);
    const UINT masks[]{1, 1};
    IUnknown* queues[]{gpu.queue.Get(), gpu.queue.Get()};
    hooks::ObserveResize(target.chain3.Get(), 2, queues);
    CMM_EXPECT_FILTER(SUCCEEDED(target.chain3->ResizeBuffers1(0, kSize, 48, DXGI_FORMAT_UNKNOWN, 0, masks, queues)));
    hooks::ObserveResize(target.chain3.Get(), 0, queues);
    CMM_EXPECT_FILTER(hooks::SelectOutput(window.hwnd).presentQueue.Get() == gpu.queue.Get());
    hooks::FailWindowReplacement(window.hwnd);
    auto output = hooks::SelectOutput(window.hwnd);
    CMM_EXPECT_FILTER(!output.chain && !output.allowPresentLayers && output.display.BufferDesc.Height == 48);
    ComPtr<ID3D12Resource> color;
    CMM_EXPECT_FILTER(SUCCEEDED(chain->GetBuffer(target.chain3->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&color))));
    output.uiColor = color.Get();
    output.uiList = gpu.list.Get();
    hooks::RegisterCapturedSwapChain(0x1234, GetDesktopWindow());
    CMM_EXPECT_FILTER(output.Current("auxiliary"));

    // 两张列表均已录制但尚未执行时，各自的资源必须保留到各自提交。
    // Two recorded lists awaiting execution must keep independent resources until each is submitted.
    ComPtr<ID3D12CommandAllocator> otherAllocator;
    ComPtr<ID3D12GraphicsCommandList> otherList;
    CMM_EXPECT_FILTER(SUCCEEDED(gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
        IID_PPV_ARGS(&otherAllocator))));
    CMM_EXPECT_FILTER(SUCCEEDED(gpu.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
        otherAllocator.Get(), nullptr, IID_PPV_ARGS(&otherList))));
    CMM_EXPECT_FILTER(SUCCEEDED(gpu.allocator->Reset()));
    CMM_EXPECT_FILTER(SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)));
    ID3D12CommandList* lists[]{gpu.list.Get(), otherList.Get()};
    cmm::hook::GpuBackend* owners[2]{};
    for (int i = 0; i < 2; ++i) {
        output.uiList = static_cast<ID3D12GraphicsCommandList*>(lists[i]);
        auto* owner = owners[i] = hooks::SelectBackend(output);
        CMM_EXPECT_FILTER(owner && (!i || owners[0] != owner));
        gpu.queue->AddRef();
        CMM_EXPECT_FILTER(owner->BindD3D12(nullptr, gpu.queue.Get(), DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
            false, color.Get(), &output.display));
        CMM_EXPECT_FILTER(owner->SubmitForTest(output, batch));
        CMM_EXPECT_FILTER(SUCCEEDED(output.uiList->Close()));
        CMM_EXPECT_FILTER(!owner->TryReleaseGpuResourcesWithoutWait(false));
        CMM_EXPECT_FILTER(owner->PrepareUiQueue(gpu.queue.Get()));
    }
    gpu.queue->ExecuteCommandLists(2, lists);
    for (int i = 0; i < 2; ++i)
        CMM_EXPECT_FILTER(owners[i]->FinishUiList(lists[i], gpu.queue.Get()));
    CMM_EXPECT_FILTER(SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.fenceValue)));
    CMM_EXPECT_FILTER(SUCCEEDED(gpu.fence->SetEventOnCompletion(gpu.fenceValue, nullptr)));
    for (auto* owner : owners) CMM_EXPECT_FILTER(owner->TryReleaseGpuResourcesWithoutWait(false));
    color.Reset();
    CMM_EXPECT_FILTER(SUCCEEDED(target.chain3->ResizeBuffers1(0, kSize, 80, DXGI_FORMAT_UNKNOWN, 0, masks, queues)));
    hooks::ObserveResize(target.chain3.Get(), 0, queues);
    CMM_EXPECT_FILTER(!output.Current("changed"));
    auto resumed = hooks::SelectOutput(window.hwnd);
    CMM_EXPECT_FILTER(resumed.chain && resumed.allowPresentLayers && resumed.display.BufferDesc.Height == 80);
    return 0;
}

struct HandoffFixtureState {
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    IDXGISwapChain3* chain = nullptr;
    ID3D12Resource* engineColor = nullptr;
    ID3D12Resource* expectedBackBuffer = nullptr;
    cmm::hook::GpuBackend* backend = nullptr;
    const GpuDrawBatch* batch = nullptr;
    bool switchedToBackBuffer = false;
    bool submitSucceeded = false;
    bool sawAnyOutput = false;
};

HandoffFixtureState* g_handoffFixture = nullptr;
volatile int g_fixtureSink = 0;

__declspec(noinline) void FixtureUiRender(void*, void*, int first, int last) {
    g_fixtureSink += first + last + 1;
}

__declspec(noinline) void FixtureUiPlayback(void*, void*, void*, const void*) {
    g_fixtureSink += 3;
}

void OnHandoffSubmit(ID3D12GraphicsCommandList* list,
                     std::span<const cmm::hook::native_ui::Candidate> outputs) noexcept {
    auto* state = g_handoffFixture;
    if (!state || outputs.empty()) return;
    state->sawAnyOutput = true;
    const auto& choice = outputs.front();
    ComPtr<ID3D12Resource> chosen = choice.Acquire();
    if (!chosen) return;
    D3D12_RESOURCE_STATES initialState = choice.state;
    if (choice.handoff && choice.handoff->cursor && state->chain) {
        const UINT idx = state->chain->GetCurrentBackBufferIndex();
        ComPtr<ID3D12Resource> backBuffer;
        if (SUCCEEDED(state->chain->GetBuffer(idx, IID_PPV_ARGS(&backBuffer))) && backBuffer &&
            choice.handoff->Released(backBuffer.Get()) && backBuffer.Get() != chosen.Get()) {
            chosen = std::move(backBuffer);
            initialState = D3D12_RESOURCE_STATE_PRESENT;
            state->switchedToBackBuffer = (chosen.Get() == state->expectedBackBuffer);
        }
    }
    state->queue->AddRef();
    if (!state->backend->BindD3D12(state->chain, state->queue,
            DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709, false, chosen.Get())) {
        return;
    }
    cmm::hook::PresentTarget target;
    state->chain->QueryInterface(IID_PPV_ARGS(&target.chain3));
    target.chain = state->chain;
    target.queue = state->queue;
    target.uiList = list;
    target.uiColor = chosen.Get();
    target.uiState = initialState;
    target.index = state->chain->GetCurrentBackBufferIndex();
    target.SnapshotRevisionForTest();
    state->submitSucceeded = state->backend->SubmitForTest(target, *state->batch);
}

void OnHandoffFinish(ID3D12CommandList* list, ID3D12CommandQueue* queue) noexcept {
    if (g_handoffFixture && g_handoffFixture->backend) {
        g_handoffFixture->backend->FinishUiList(list, queue);
    }
}

// 真实 D3D12 同列表合成测试：模拟游戏在 Close 前用 Enhanced Barrier 把 BackBuffer 切到 PRESENT，
// 验证 CMM 切换到已释放的 BackBuffer 并实际写出像素，以及 CopyResource 使旧释放失效后回退。
// Real D3D12 same-list composition test: simulate the game transitioning the back buffer to PRESENT via
// Enhanced Barrier before Close, verifying CMM switches to the released back buffer and renders pixels,
// and falls back after CopyResource invalidates the prior release.
int CheckNativeUiSameListHandoffPixels(Target12& gpu) {
    namespace hooks = cmm::hook::testing;
    namespace native_ui = cmm::hook::native_ui;

    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = DefWindowProcW;
    wc.lpszClassName = L"CmmHandoffPixelTest";
    CMM_EXPECT_FILTER(RegisterClassW(&wc));
    struct Window {
        HWND hwnd;
        ~Window() {
            cmm::hook::testing::ResetCapturedSwapChains();
            if (hwnd) DestroyWindow(hwnd);
            UnregisterClassW(L"CmmHandoffPixelTest", GetModuleHandleW(nullptr));
        }
    } window{CreateWindowW(wc.lpszClassName, L"", WS_POPUP, 0, 0, kSize, kSize, nullptr, nullptr, wc.hInstance, nullptr)};
    CMM_EXPECT_FILTER(window.hwnd);
    ComPtr<IDXGIFactory4> factory;
    CMM_EXPECT_FILTER(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));
    DXGI_SWAP_CHAIN_DESC1 scDesc{};
    scDesc.Width = kSize;
    scDesc.Height = kSize;
    scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scDesc.SampleDesc.Count = 1;
    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scDesc.BufferCount = 2;
    scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ComPtr<IDXGISwapChain1> chain1;
    CMM_EXPECT_FILTER(SUCCEEDED(factory->CreateSwapChainForHwnd(
        gpu.queue.Get(), window.hwnd, &scDesc, nullptr, nullptr, &chain1)));
    ComPtr<IDXGISwapChain3> chain3;
    CMM_EXPECT_FILTER(SUCCEEDED(chain1.As(&chain3)));

    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC texDesc{};
    texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texDesc.Width = kSize;
    texDesc.Height = kSize;
    texDesc.DepthOrArraySize = 1;
    texDesc.MipLevels = 1;
    texDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    texDesc.SampleDesc.Count = 1;
    texDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    texDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    const D3D12_CLEAR_VALUE clearVal{DXGI_FORMAT_B8G8R8A8_UNORM, {0.f, 0.f, 0.f, 0.f}};
    ComPtr<ID3D12Resource> engineColor;
    ComPtr<ID3D12Resource> copyScratch;
    CMM_EXPECT_FILTER(SUCCEEDED(gpu.device->CreateCommittedResource(
        &heap, D3D12_HEAP_FLAG_NONE, &texDesc, D3D12_RESOURCE_STATE_RENDER_TARGET,
        &clearVal, IID_PPV_ARGS(&engineColor))));
    CMM_EXPECT_FILTER(SUCCEEDED(gpu.device->CreateCommittedResource(
        &heap, D3D12_HEAP_FLAG_NONE, &texDesc, D3D12_RESOURCE_STATE_COPY_SOURCE,
        &clearVal, IID_PPV_ARGS(&copyScratch))));

    D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDesc{};
    rtvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvHeapDesc.NumDescriptors = 2;
    ComPtr<ID3D12DescriptorHeap> rtvHeap;
    CMM_EXPECT_FILTER(SUCCEEDED(gpu.device->CreateDescriptorHeap(&rtvHeapDesc, IID_PPV_ARGS(&rtvHeap))));
    const UINT rtvStride = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    const D3D12_CPU_DESCRIPTOR_HANDLE engineRtv = rtvHeap->GetCPUDescriptorHandleForHeapStart();
    D3D12_CPU_DESCRIPTOR_HANDLE bbRtv = engineRtv;
    bbRtv.ptr += rtvStride;
    gpu.device->CreateRenderTargetView(engineColor.Get(), nullptr, engineRtv);

    // 构造 ReadAttachment 所需的最小模拟上下文（匹配 StartFixture 设置的 gpuDraw/commands 偏移）
    // Build the minimal mock context expected by ReadAttachment (matching gpuDraw/commands offsets set by StartFixture)
    struct MockContext {
        void* table[0x330 / sizeof(void*)]{};
        std::uint8_t gpuObj[0xAB0]{};
        std::uint8_t first[0x38]{};
        std::uint8_t texture[0x108]{};
        void* targets[1]{};
        void* commands[2]{};
        void* gpuPtr = nullptr;
    } mockCtx{};
    mockCtx.table[0xB8 / sizeof(void*)] = reinterpret_cast<void*>(&FixtureUiPlayback);
    mockCtx.table[0x328 / sizeof(void*)] = reinterpret_cast<void*>(std::uintptr_t{1});
    mockCtx.commands[1] = gpu.list.Get();
    std::uintptr_t tableAddr = reinterpret_cast<std::uintptr_t>(mockCtx.table);
    std::memcpy(mockCtx.gpuObj, &tableAddr, sizeof(tableAddr));
    std::uintptr_t cmdsAddr = reinterpret_cast<std::uintptr_t>(mockCtx.commands);
    std::memcpy(mockCtx.gpuObj + 0xAA8, &cmdsAddr, sizeof(cmdsAddr));
    mockCtx.targets[0] = mockCtx.first;
    std::uintptr_t targetsAddr = reinterpret_cast<std::uintptr_t>(mockCtx.targets);
    std::memcpy(mockCtx.gpuObj + 0x50, &targetsAddr, sizeof(targetsAddr));
    const unsigned rtCount = 1;
    std::memcpy(mockCtx.gpuObj + 0x58, &rtCount, sizeof(rtCount));
    std::uintptr_t texAddr = reinterpret_cast<std::uintptr_t>(mockCtx.texture);
    std::memcpy(mockCtx.first + 0x30, &texAddr, sizeof(texAddr));
    ID3D12Resource* engPtr = engineColor.Get();
    std::memcpy(mockCtx.texture + 0x100, &engPtr, sizeof(engPtr));
    mockCtx.gpuPtr = mockCtx.gpuObj;

    GpuDrawBatch batch;
    batch.Begin(nullptr);
    const cmm::rendering::Point triangle[]{{2.0f, 2.0f}, {28.0f, 2.0f}, {2.0f, 28.0f}};
    CMM_EXPECT_FILTER(batch.FillPath(triangle, 3, kWhite, nullptr));

    cmm::hook::GpuBackend backend;
    HandoffFixtureState fixture{};
    fixture.device = gpu.device.Get();
    fixture.queue = gpu.queue.Get();
    fixture.chain = chain3.Get();
    fixture.engineColor = engineColor.Get();
    fixture.backend = &backend;
    fixture.batch = &batch;
    g_handoffFixture = &fixture;

    CMM_EXPECT_FILTER(native_ui::TestRecorderRewind());
    native_ui::StartFixture(reinterpret_cast<void*>(&FixtureUiRender),
                            reinterpret_cast<void*>(&FixtureUiPlayback),
                            &OnHandoffSubmit, &OnHandoffFinish);
    native_ui::Install(gpu.queue.Get());
    if (!native_ui::Active()) {
        native_ui::Stop();
        g_handoffFixture = nullptr;
        std::printf("[SKIP] CheckNativeUiSameListHandoffPixels requires native_ui hooks\n");
        return 0;
    }

    auto readbackBackBuffer = [&](ID3D12Resource* bb, D3D12_RESOURCE_STATES bbState,
                                  std::vector<std::uint8_t>& pixels) -> bool {
        HRESULT hr = gpu.allocator->Reset();
        if (FAILED(hr)) { std::fprintf(stderr, "readback allocator->Reset failed: 0x%08X (removed=0x%08X)\n", unsigned(hr), unsigned(gpu.device->GetDeviceRemovedReason())); return false; }
        hr = gpu.list->Reset(gpu.allocator.Get(), nullptr);
        if (FAILED(hr)) { std::fprintf(stderr, "readback list->Reset failed: 0x%08X\n", unsigned(hr)); return false; }
        D3D12_RESOURCE_BARRIER toCopy{};
        toCopy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        toCopy.Transition = {bb, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                             bbState, D3D12_RESOURCE_STATE_COPY_SOURCE};
        gpu.list->ResourceBarrier(1, &toCopy);
        D3D12_TEXTURE_COPY_LOCATION src{};
        src.pResource = bb;
        D3D12_TEXTURE_COPY_LOCATION dst{};
        dst.pResource = gpu.readback.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = gpu.footprint;
        gpu.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        D3D12_RESOURCE_BARRIER toPresent = toCopy;
        toPresent.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
        toPresent.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        gpu.list->ResourceBarrier(1, &toPresent);
        hr = gpu.list->Close();
        if (FAILED(hr)) { std::fprintf(stderr, "readback list->Close failed: 0x%08X\n", unsigned(hr)); return false; }
        ID3D12CommandList* const lists[]{gpu.list.Get()};
        gpu.queue->ExecuteCommandLists(1, lists);
        if (FAILED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.fenceValue))) return false;
        if (FAILED(gpu.fence->SetEventOnCompletion(gpu.fenceValue, nullptr))) return false;
        void* mapped = nullptr;
        const D3D12_RANGE readRange{0, static_cast<size_t>(gpu.footprint.Footprint.RowPitch) * kSize};
        if (FAILED(gpu.readback->Map(0, &readRange, &mapped))) return false;
        pixels.resize(kPixels);
        const auto* srcBytes = static_cast<const std::uint8_t*>(mapped);
        for (unsigned y = 0; y < kSize; ++y)
            std::memcpy(pixels.data() + std::size_t(y) * kSize * 4u,
                        srcBytes + std::size_t(y) * gpu.footprint.Footprint.RowPitch, kSize * 4u);
        const D3D12_RANGE noWrite{0, 0};
        gpu.readback->Unmap(0, &noWrite);
        return true;
    };

    // 场景 1：同一命令列表内先画 engineColor，再通过 Enhanced Barrier 将 BackBuffer 切回 PRESENT
    // Case 1: Draw to engineColor, then transition the back buffer to PRESENT via Enhanced Barrier on the same list
    {
        const UINT bbIndex = chain3->GetCurrentBackBufferIndex();
        ComPtr<ID3D12Resource> bb;
        CMM_EXPECT_FILTER(SUCCEEDED(chain3->GetBuffer(bbIndex, IID_PPV_ARGS(&bb))));
        gpu.device->CreateRenderTargetView(bb.Get(), nullptr, bbRtv);
        fixture.expectedBackBuffer = bb.Get();
        fixture.switchedToBackBuffer = false;
        fixture.submitSucceeded = false;
        fixture.sawAnyOutput = false;

        CMM_EXPECT_FILTER(SUCCEEDED(gpu.allocator->Reset()));
        CMM_EXPECT_FILTER(SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)));
        const float clear[4]{0.f, 0.f, 0.f, 0.f};
        gpu.list->ClearRenderTargetView(engineRtv, clear, 0, nullptr);
        D3D12_RESOURCE_BARRIER bbToRt{};
        bbToRt.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bbToRt.Transition = {bb.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                             D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET};
        gpu.list->ResourceBarrier(1, &bbToRt);
        gpu.list->ClearRenderTargetView(bbRtv, clear, 0, nullptr);

        FixtureUiRender(nullptr, &mockCtx.gpuPtr, 0, 1);

        D3D12_RESOURCE_BARRIER engToSrv{};
        engToSrv.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        engToSrv.Transition = {engineColor.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                               D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
        gpu.list->ResourceBarrier(1, &engToSrv);

        ComPtr<ID3D12GraphicsCommandList7> list7;
        if (SUCCEEDED(gpu.list.As(&list7)) && list7) {
            D3D12_TEXTURE_BARRIER texBarrier{};
            texBarrier.SyncBefore = D3D12_BARRIER_SYNC_RENDER_TARGET;
            texBarrier.SyncAfter = D3D12_BARRIER_SYNC_NONE;
            texBarrier.AccessBefore = D3D12_BARRIER_ACCESS_RENDER_TARGET;
            texBarrier.AccessAfter = D3D12_BARRIER_ACCESS_NO_ACCESS;
            texBarrier.LayoutBefore = D3D12_BARRIER_LAYOUT_RENDER_TARGET;
            texBarrier.LayoutAfter = D3D12_BARRIER_LAYOUT_PRESENT;
            texBarrier.pResource = bb.Get();
            texBarrier.Subresources.IndexOrFirstMipLevel = 0;
            D3D12_BARRIER_GROUP group{};
            group.Type = D3D12_BARRIER_TYPE_TEXTURE;
            group.NumBarriers = 1;
            group.pTextureBarriers = &texBarrier;
            list7->Barrier(1, &group);
        } else {
            D3D12_RESOURCE_BARRIER bbToPresent = bbToRt;
            bbToPresent.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
            bbToPresent.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
            gpu.list->ResourceBarrier(1, &bbToPresent);
        }

        CMM_EXPECT_FILTER(SUCCEEDED(gpu.list->Close()));
        ID3D12CommandList* const lists[]{gpu.list.Get()};
        gpu.queue->ExecuteCommandLists(1, lists);
        CMM_EXPECT_FILTER(SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.fenceValue)));
        CMM_EXPECT_FILTER(SUCCEEDED(gpu.fence->SetEventOnCompletion(gpu.fenceValue, nullptr)));

        CMM_EXPECT_FILTER(fixture.sawAnyOutput);
        CMM_EXPECT_FILTER(fixture.switchedToBackBuffer);
        CMM_EXPECT_FILTER(fixture.submitSucceeded);

        std::vector<std::uint8_t> pixels;
        CMM_EXPECT_FILTER(readbackBackBuffer(bb.Get(), D3D12_RESOURCE_STATE_PRESENT, pixels));
        const auto inside = At(pixels, 6, 6);
        const auto outside = At(pixels, 50, 50);
        CMM_EXPECT_FILTER(inside.red >= 250 && inside.green >= 250 && inside.blue >= 250 && inside.alpha >= 250);
        CMM_EXPECT_FILTER(outside.red == 0 && outside.green == 0 && outside.blue == 0 && outside.alpha == 0);
        std::printf("[native_ui_handoff/d3d12] inside=(%d,%d,%d,%d) outside=(%d,%d,%d,%d)\n",
                    inside.red, inside.green, inside.blue, inside.alpha,
                    outside.red, outside.green, outside.blue, outside.alpha);
    }

    // 场景 2：释放 BackBuffer 之后又发生 CopyResource（写入 BackBuffer），应使交接记录失效并保持 BackBuffer 为空
    // Case 2: CopyResource into the back buffer after releasing it invalidates handoff and keeps the back buffer empty
    {
        const UINT bbIndex = chain3->GetCurrentBackBufferIndex();
        ComPtr<ID3D12Resource> bb;
        CMM_EXPECT_FILTER(SUCCEEDED(chain3->GetBuffer(bbIndex, IID_PPV_ARGS(&bb))));
        gpu.device->CreateRenderTargetView(bb.Get(), nullptr, bbRtv);
        fixture.expectedBackBuffer = bb.Get();
        fixture.switchedToBackBuffer = false;
        fixture.submitSucceeded = false;
        fixture.sawAnyOutput = false;

        CMM_EXPECT_FILTER(SUCCEEDED(gpu.allocator->Reset()));
        CMM_EXPECT_FILTER(SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)));
        const float clear[4]{0.f, 0.f, 0.f, 0.f};
        D3D12_RESOURCE_BARRIER engToRt{};
        engToRt.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        engToRt.Transition = {engineColor.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                              D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET};
        gpu.list->ResourceBarrier(1, &engToRt);
        gpu.list->ClearRenderTargetView(engineRtv, clear, 0, nullptr);
        D3D12_RESOURCE_BARRIER bbToRt{};
        bbToRt.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        bbToRt.Transition = {bb.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                             D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET};
        gpu.list->ResourceBarrier(1, &bbToRt);
        gpu.list->ClearRenderTargetView(bbRtv, clear, 0, nullptr);

        FixtureUiRender(nullptr, &mockCtx.gpuPtr, 0, 1);

        D3D12_RESOURCE_BARRIER bbToPresent = bbToRt;
        bbToPresent.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        bbToPresent.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        gpu.list->ResourceBarrier(1, &bbToPresent);

        // 随后重新将 BackBuffer 切回 RENDER_TARGET，使之前的 PRESENT 释放失效
        // Reopening the back buffer as RENDER_TARGET invalidates the prior PRESENT release
        gpu.list->ResourceBarrier(1, &bbToRt);

        CMM_EXPECT_FILTER(SUCCEEDED(gpu.list->Close()));
        ID3D12CommandList* const lists[]{gpu.list.Get()};
        gpu.queue->ExecuteCommandLists(1, lists);
        CMM_EXPECT_FILTER(SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.fenceValue)));
        CMM_EXPECT_FILTER(SUCCEEDED(gpu.fence->SetEventOnCompletion(gpu.fenceValue, nullptr)));

        CMM_EXPECT_FILTER(fixture.sawAnyOutput);
        CMM_EXPECT_FILTER(!fixture.switchedToBackBuffer);

        std::vector<std::uint8_t> pixels;
        CMM_EXPECT_FILTER(readbackBackBuffer(bb.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, pixels));
        const auto inside = At(pixels, 6, 6);
        CMM_EXPECT_FILTER(inside.red == 0 && inside.green == 0 && inside.blue == 0 && inside.alpha == 0);
    }

    backend.ReleaseAll();
    native_ui::Stop();
    hooks::ResetCapturedSwapChains();
    g_handoffFixture = nullptr;
    return 0;
}

// 真实 D3D12 截图（有 UI / 无 UI）与 GPU-only 帧流（含 NT 共享句柄与 HDR 元数据）测试
// Real D3D12 screenshot (WITH_UI / NO_UI) and GPU-only frame-stream test (including NT shared handles and HDR metadata)
int CheckFrameCaptureAndStreamApi(Target12& gpu, Target11& offscreen) {
    const auto& api = TestApi();
    CMM_EXPECT_FILTER(CRIMSON_API_HAS(api, request_screenshot));
    CMM_EXPECT_FILTER(CRIMSON_API_HAS(api, set_frame_stream));

    CrimsonModRegistration reg{};
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.struct_size = sizeof(reg);
    reg.mod_id = "capture_api_test";
    reg.fallback_name = "Capture API Test";
    CMM_EXPECT_FILTER(api.register_mod(&reg) == 1);

    // 通过公开表绘制红色块，验证左上像素和未被清除的绿色底图。
    // Draw a red block through the public table and verify both its pixel and the preserved green background.
    CMM_EXPECT_FILTER(CRIMSON_API_HAS(api, draw_to_texture_d3d11));
    const float initialGreen[] = {0, 1, 0, 1};
    offscreen.context->ClearRenderTargetView(offscreen.rtv.Get(), initialGreen);
    CrimsonDrawCommand block{};
    block.kind = CRIMSON_DRAW_FILL_RECT;
    block.right = block.bottom = 12;
    block.color = {255, 0, 0, 255};
    CMM_EXPECT_FILTER(!api.draw_to_texture_d3d11("unknown", offscreen.image.Get(), &block, 1));
    CMM_EXPECT_FILTER(api.draw_to_texture_d3d11(reg.mod_id, offscreen.image.Get(), &block, 1));
    offscreen.context->CopyResource(offscreen.staging.Get(), offscreen.image.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    CMM_EXPECT_FILTER(SUCCEEDED(offscreen.context->Map(offscreen.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
    const auto* row = static_cast<const std::uint8_t*>(mapped.pData) + 5 * mapped.RowPitch;
    const bool valid = row[22] > 250 && row[21] < 5 && row[81] > 250 && row[82] < 5;
    offscreen.context->Unmap(offscreen.staging.Get(), 0);
    CMM_EXPECT_FILTER(valid);
    CMM_EXPECT_FILTER(api.draw_to_texture_d3d11(reg.mod_id, nullptr, nullptr, 0));

    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC texDesc{};
    texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texDesc.Width = kSize;
    texDesc.Height = kSize;
    texDesc.DepthOrArraySize = 1;
    texDesc.MipLevels = 1;
    texDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    texDesc.SampleDesc.Count = 1;
    texDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    texDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    const D3D12_CLEAR_VALUE clearVal{DXGI_FORMAT_B8G8R8A8_UNORM, {0.f, 0.f, 0.f, 1.f}};
    ComPtr<ID3D12Resource> noUiTex;
    ComPtr<ID3D12Resource> gameUiTex;
    ComPtr<ID3D12Resource> allUiTex;
    CMM_EXPECT_FILTER(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &texDesc,
                                                                    D3D12_RESOURCE_STATE_RENDER_TARGET, &clearVal,
                                                                    IID_PPV_ARGS(&noUiTex))));
    CMM_EXPECT_FILTER(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &texDesc,
                                                                    D3D12_RESOURCE_STATE_RENDER_TARGET, &clearVal,
                                                                    IID_PPV_ARGS(&gameUiTex))));
    CMM_EXPECT_FILTER(SUCCEEDED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &texDesc,
                                                                    D3D12_RESOURCE_STATE_RENDER_TARGET, &clearVal,
                                                                    IID_PPV_ARGS(&allUiTex))));

    D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDesc{};
    rtvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvHeapDesc.NumDescriptors = 3;
    ComPtr<ID3D12DescriptorHeap> rtvHeap;
    CMM_EXPECT_FILTER(SUCCEEDED(gpu.device->CreateDescriptorHeap(&rtvHeapDesc, IID_PPV_ARGS(&rtvHeap))));
    const UINT stride = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    const D3D12_CPU_DESCRIPTOR_HANDLE noUiRtv = rtvHeap->GetCPUDescriptorHandleForHeapStart();
    D3D12_CPU_DESCRIPTOR_HANDLE gameUiRtv = noUiRtv;
    gameUiRtv.ptr += stride;
    D3D12_CPU_DESCRIPTOR_HANDLE allUiRtv = gameUiRtv;
    allUiRtv.ptr += stride;
    gpu.device->CreateRenderTargetView(noUiTex.Get(), nullptr, noUiRtv);
    gpu.device->CreateRenderTargetView(gameUiTex.Get(), nullptr, gameUiRtv);
    gpu.device->CreateRenderTargetView(allUiTex.Get(), nullptr, allUiRtv);

    struct ShotResult {
        HANDLE doneEvent = nullptr;
        uint32_t status = 999;
        uint32_t dxgiFormat = 0;
        uint32_t hdrMode = 999;
        float paperWhite = 0.0f;
        uint32_t width = 0;
        uint32_t height = 0;
        uint8_t pixel[4]{};
    };
    ShotResult noUiShot{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    ShotResult gameUiShot{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    ShotResult allUiShot{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    CMM_EXPECT_FILTER(noUiShot.doneEvent && gameUiShot.doneEvent && allUiShot.doneEvent);

    auto onShot = +[](uint32_t status, const CrimsonCapturedFrame* frame, void* user) {
        auto* out = static_cast<ShotResult*>(user);
        out->status = status;
        if (frame && frame->pixels && frame->byte_count >= 4) {
            out->dxgiFormat = frame->dxgi_format;
            out->hdrMode = frame->hdr_mode;
            out->paperWhite = frame->paper_white_nits;
            out->width = frame->width;
            out->height = frame->height;
            std::memcpy(out->pixel, frame->pixels + static_cast<std::size_t>(6) * frame->stride + 6u * 4u, 4);
        }
        SetEvent(out->doneEvent);
    };

    struct StreamResult {
        bool called = false;
        uint32_t dxgiFormat = 0;
        uint32_t hdrMode = 999;
        float paperWhite = 0.0f;
        uint32_t width = 0;
        uint32_t height = 0;
        bool hasResource = false;
        bool hasFence = false;
        uint64_t fenceValue = 0;
        bool hasSharedHandle = false;
        bool hasFenceSharedHandle = false;
    } streamResult;

    CrimsonFrameStreamConfig streamCfg{};
    streamCfg.struct_size = sizeof(streamCfg);
    streamCfg.source = CRIMSON_CAPTURE_SOURCE_ALL_UI;
    streamCfg.flags = CRIMSON_STREAM_FLAG_SHARED_HANDLE;
    streamCfg.max_fps = 0;
    streamCfg.on_frame = +[](const CrimsonGpuFrame* frame, void* user) {
        auto* out = static_cast<StreamResult*>(user);
        if (!frame)
            return;
        out->called = true;
        out->dxgiFormat = frame->dxgi_format;
        out->hdrMode = frame->hdr_mode;
        out->paperWhite = frame->paper_white_nits;
        out->width = frame->width;
        out->height = frame->height;
        out->hasResource = (frame->d3d12_resource != nullptr);
        out->hasFence = (frame->d3d12_fence != nullptr);
        out->fenceValue = frame->fence_value;
        out->hasSharedHandle = (frame->shared_handle != nullptr);
        out->hasFenceSharedHandle = (frame->fence_shared_handle != nullptr);
    };
    streamCfg.user_data = &streamResult;
    CMM_EXPECT_FILTER(api.set_frame_stream("capture_api_test", "encode", &streamCfg) == 1);

    CrimsonScreenshotRequest reqNoUi{};
    reqNoUi.struct_size = sizeof(reqNoUi);
    reqNoUi.source = CRIMSON_CAPTURE_SOURCE_NO_UI;
    reqNoUi.on_complete = onShot;
    reqNoUi.user_data = &noUiShot;
    CMM_EXPECT_FILTER(api.request_screenshot("capture_api_test", &reqNoUi) == 1);

    CrimsonScreenshotRequest reqGameUi{};
    reqGameUi.struct_size = sizeof(reqGameUi);
    reqGameUi.source = CRIMSON_CAPTURE_SOURCE_GAME_UI;
    reqGameUi.on_complete = onShot;
    reqGameUi.user_data = &gameUiShot;
    CMM_EXPECT_FILTER(api.request_screenshot("capture_api_test", &reqGameUi) == 1);

    CrimsonScreenshotRequest reqAllUi{};
    reqAllUi.struct_size = sizeof(reqAllUi);
    reqAllUi.source = CRIMSON_CAPTURE_SOURCE_ALL_UI;
    reqAllUi.on_complete = onShot;
    reqAllUi.user_data = &allUiShot;
    CMM_EXPECT_FILTER(api.request_screenshot("capture_api_test", &reqAllUi) == 1);

    CMM_EXPECT_FILTER(SUCCEEDED(gpu.allocator->Reset()));
    CMM_EXPECT_FILTER(SUCCEEDED(gpu.list->Reset(gpu.allocator.Get(), nullptr)));
    const float blue[4]{0.f, 0.f, 1.f, 1.f};
    const float red[4]{1.f, 0.f, 0.f, 1.f};
    const float green[4]{0.f, 1.f, 0.f, 1.f};
    gpu.list->ClearRenderTargetView(noUiRtv, blue, 0, nullptr);
    gpu.list->ClearRenderTargetView(gameUiRtv, red, 0, nullptr);
    gpu.list->ClearRenderTargetView(allUiRtv, green, 0, nullptr);

    auto& capture = cmm::hook::FrameCaptureService::Instance();
    CMM_EXPECT_FILTER(capture.RecordCapture(gpu.device.Get(), gpu.list.Get(), noUiTex.Get(),
                                            D3D12_RESOURCE_STATE_RENDER_TARGET, CRIMSON_CAPTURE_SOURCE_NO_UI, 0u,
                                            200.0f, 100, 1000));
    CMM_EXPECT_FILTER(capture.RecordCapture(gpu.device.Get(), gpu.list.Get(), gameUiTex.Get(),
                                            D3D12_RESOURCE_STATE_RENDER_TARGET, CRIMSON_CAPTURE_SOURCE_GAME_UI, 1u,
                                            250.0f, 101, 1500));
    CMM_EXPECT_FILTER(capture.RecordCapture(gpu.device.Get(), gpu.list.Get(), allUiTex.Get(),
                                            D3D12_RESOURCE_STATE_RENDER_TARGET, CRIMSON_CAPTURE_SOURCE_ALL_UI, 2u,
                                            400.0f, 102, 2000));
    CMM_EXPECT_FILTER(SUCCEEDED(gpu.list->Close()));

    ID3D12CommandList* const lists[]{gpu.list.Get()};
    gpu.queue->ExecuteCommandLists(1, lists);
    capture.OnListExecuted(gpu.list.Get(), gpu.queue.Get());
    CMM_EXPECT_FILTER(SUCCEEDED(gpu.queue->Signal(gpu.fence.Get(), ++gpu.fenceValue)));
    CMM_EXPECT_FILTER(SUCCEEDED(gpu.fence->SetEventOnCompletion(gpu.fenceValue, nullptr)));

    CMM_EXPECT_FILTER(streamResult.called);
    CMM_EXPECT_FILTER(streamResult.dxgiFormat == DXGI_FORMAT_B8G8R8A8_UNORM);
    CMM_EXPECT_FILTER(streamResult.hdrMode == 2u && streamResult.paperWhite == 400.0f);
    CMM_EXPECT_FILTER(streamResult.width == kSize && streamResult.height == kSize);
    CMM_EXPECT_FILTER(streamResult.hasResource && streamResult.hasFence && streamResult.fenceValue > 0);
    CMM_EXPECT_FILTER(streamResult.hasSharedHandle && streamResult.hasFenceSharedHandle);
    // 预览纹理与帧流独立交付，模拟在途帧保留引用，最后释放才允许重写。
    // Retain a preview like an in-flight frame and check that only the last release enables rewriting.
    Microsoft::WRL::ComPtr<ID3D12Fence> returned;
    CMM_EXPECT_FILTER(SUCCEEDED(gpu.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&returned))));
    CrimsonCustomPageOptions preview{};
    preview.struct_size = sizeof preview;
    preview.flags = CRIMSON_PAGE_PREVIEW;
    CMM_EXPECT_FILTER(!api.set_page_texture("capture_api_test", allUiTex.Get(), returned.Get(), 1));
    CMM_EXPECT_FILTER(api.open_custom_page_ex("capture_api_test", "studio", &preview));
    CMM_EXPECT_FILTER(!api.set_capture_exclusion("other", nullptr, 1));
    CMM_EXPECT_FILTER(api.set_capture_exclusion("capture_api_test", nullptr, 1));
    CMM_EXPECT_FILTER(api.set_page_texture("capture_api_test", allUiTex.Get(), returned.Get(), 1));
    auto retained = cmm::ModRegistry::Instance().GetActiveCustomPage();
    CMM_EXPECT_FILTER(retained.texture && retained.excludeCapture);
    CMM_EXPECT_FILTER(api.set_page_texture("capture_api_test", nullptr, nullptr, 0));
    CMM_EXPECT_FILTER(api.close_custom_page("capture_api_test"));
    CMM_EXPECT_FILTER(returned->GetCompletedValue() == 0);
    retained.texture.reset();
    CMM_EXPECT_FILTER(returned->GetCompletedValue() == 1);

    CMM_EXPECT_FILTER(WaitForSingleObject(noUiShot.doneEvent, 3000) == WAIT_OBJECT_0);
    CMM_EXPECT_FILTER(WaitForSingleObject(gameUiShot.doneEvent, 3000) == WAIT_OBJECT_0);
    CMM_EXPECT_FILTER(WaitForSingleObject(allUiShot.doneEvent, 3000) == WAIT_OBJECT_0);
    CMM_EXPECT_FILTER(noUiShot.status == CRIMSON_CAPTURE_STATUS_OK && noUiShot.hdrMode == 0u);
    CMM_EXPECT_FILTER(noUiShot.dxgiFormat == DXGI_FORMAT_B8G8R8A8_UNORM);
    CMM_EXPECT_FILTER(noUiShot.pixel[0] == 255 && noUiShot.pixel[1] == 0 && noUiShot.pixel[2] == 0 &&
                      noUiShot.pixel[3] == 255);
    CMM_EXPECT_FILTER(gameUiShot.status == CRIMSON_CAPTURE_STATUS_OK && gameUiShot.hdrMode == 1u);
    CMM_EXPECT_FILTER(gameUiShot.pixel[0] == 0 && gameUiShot.pixel[1] == 0 && gameUiShot.pixel[2] == 255 &&
                      gameUiShot.pixel[3] == 255);
    CMM_EXPECT_FILTER(allUiShot.status == CRIMSON_CAPTURE_STATUS_OK && allUiShot.hdrMode == 2u);
    CMM_EXPECT_FILTER(allUiShot.pixel[0] == 0 && allUiShot.pixel[1] == 255 && allUiShot.pixel[2] == 0 &&
                      allUiShot.pixel[3] == 255);

    // 三张未提交的真实列表占满帧流。第四张必须等到某张列表放弃录制后才能取得槽位。
    // Three unsubmitted lists fill the stream ring. The fourth can record only after one list is discarded.
    {
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocators[4];
        Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> pending[4];
        auto record = [&](int i) {
            return capture.RecordCapture(gpu.device.Get(), pending[i].Get(), allUiTex.Get(),
                                         D3D12_RESOURCE_STATE_RENDER_TARGET, CRIMSON_CAPTURE_SOURCE_ALL_UI, 2u,
                                         400.f, 103 + i, 3000 + i);
        };
        for (int i = 0; i < 4; ++i) {
            CMM_EXPECT_FILTER(SUCCEEDED(
                gpu.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocators[i]))));
            CMM_EXPECT_FILTER(SUCCEEDED(gpu.device->CreateCommandList(
                0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocators[i].Get(), nullptr, IID_PPV_ARGS(&pending[i]))));
            CMM_EXPECT_FILTER(record(i) == (i < 3));
        }
        CMM_EXPECT_FILTER(SUCCEEDED(pending[1]->Close()));
        capture.OnListReset(pending[1].Get());
        CMM_EXPECT_FILTER(record(3));
        for (int i : {0, 2, 3}) {
            CMM_EXPECT_FILTER(SUCCEEDED(pending[i]->Close()));
            capture.OnListReset(pending[i].Get());
        }
    }

    // 验证注销模组时取消未完成截图并停止帧流
    // Verify unregistering the mod cancels pending screenshots and stops active streams
    ShotResult cancelledShot{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    reqNoUi.user_data = &cancelledShot;
    CMM_EXPECT_FILTER(api.request_screenshot("capture_api_test", &reqNoUi) == 1);
    CMM_EXPECT_FILTER(api.unregister_mod("capture_api_test") == 1);
    CMM_EXPECT_FILTER(WaitForSingleObject(cancelledShot.doneEvent, 3000) == WAIT_OBJECT_0);
    CMM_EXPECT_FILTER(cancelledShot.status == CRIMSON_CAPTURE_STATUS_CANCELLED);

    CloseHandle(noUiShot.doneEvent);
    CloseHandle(gameUiShot.doneEvent);
    CloseHandle(allUiShot.doneEvent);
    CloseHandle(cancelledShot.doneEvent);
    capture.ReleaseGpuResources();
    std::printf("[frame_capture_api/d3d12] no_ui_bgra=(%d,%d,%d,%d) game_ui_bgra=(%d,%d,%d,%d) "
                "all_ui_bgra=(%d,%d,%d,%d) stream_shared=%d\n",
                noUiShot.pixel[0], noUiShot.pixel[1], noUiShot.pixel[2], noUiShot.pixel[3], gameUiShot.pixel[0],
                gameUiShot.pixel[1], gameUiShot.pixel[2], gameUiShot.pixel[3], allUiShot.pixel[0],
                allUiShot.pixel[1], allUiShot.pixel[2], allUiShot.pixel[3], int(streamResult.hasSharedHandle));
    return 0;
}

} // namespace

int TestLayerFilterPixels() {
    Target11 target11;
    Target12 target12;
    if (!target11.Initialize()) {
        std::printf("[SKIP] TestLayerFilterPixels requires a D3D11 WARP device\n");
        return 0;
    }
    if (!target12.Initialize()) {
        std::printf("[SKIP] TestLayerFilterPixels requires a D3D12 WARP device\n");
        return 0;
    }
    if (CheckUiBufferResize(target12)) return 1;
    if (CheckNativeUiSameListHandoffPixels(target12)) return 1;
    if (CheckFrameCaptureAndStreamApi(target12, target11)) return 1;
    {
        GpuDrawBatch first, second;
        first.Begin(nullptr);
        second.Begin(nullptr);
        const std::uint8_t red[]{0, 0, 255, 255}, green[]{0, 255, 0, 255};
        const Rect source{0, 0, 1, 1};
        CMM_EXPECT_FILTER(first.AddUiBitmap(1, red, 1, 1, sizeof(red), 1));
        CMM_EXPECT_FILTER(second.AddUiBitmap(1, green, 1, 1, sizeof(green), 1));
        CMM_EXPECT_FILTER(first.UiQuad(1, 0, 0, 32, 32, source, kWhite, {}));
        CMM_EXPECT_FILTER(second.UiQuad(1, 0, 0, 32, 32, source, kWhite, {}));
        std::vector<std::uint8_t> pixels;
        CMM_EXPECT_FILTER(target12.Render(first, pixels, 0) && At(pixels, 16, 16).red == 255);
        CMM_EXPECT_FILTER(target12.Render(second, pixels, 1) && At(pixels, 16, 16).green == 255);
        CMM_EXPECT_FILTER(target12.Render(first, pixels, 0) && At(pixels, 16, 16).red == 255);
    }

    {
        const cmm::rendering::Point crossing[]{{8.5f, 8.5f}, {56.5f, 56.5f}, {8.5f, 56.5f}, {56.5f, 8.5f}};
        GpuDrawBatch batch;
        batch.Begin(nullptr);
        CMM_EXPECT_FILTER(batch.StrokePath(crossing, 4, {255, 255, 255, 128}, 3.5f, false, nullptr));
        std::vector<std::uint8_t> pixels;
        CMM_EXPECT_FILTER(target12.Render(batch, pixels, 1));
        CMM_EXPECT_FILTER(At(pixels, 32, 32).alpha == 128);
        for (std::size_t i = 3; i < pixels.size(); i += 4) CMM_EXPECT_FILTER(pixels[i] <= 128);
    }

    // ---- 模糊：中心距每条边 4 sigma，归一化核之下接近不透明；距边 2 像素处于过渡带；
    //      图层范围之外合成从不触碰，必须严格为零。
    // ---- Blur: the centre is 4 sigma from every edge and stays near opaque under the normalized kernel; a sample
    // 2 px outside an edge sits in the transition band; outside the layer bounds the composite never touches and
    // the pixel must stay exactly zero.
    {
        GpuDrawBatch batch;
        batch.Begin(nullptr);
        CMM_EXPECT_FILTER(BuildBlur(batch));
        CMM_EXPECT_FILTER(batch.LayerOperations().size() == 2);
        CMM_EXPECT_FILTER(batch.LayerOperations()[0].layer.filter_count == 1);
        CMM_EXPECT_FILTER(batch.LayerOperations()[0].filters.size() == 1);
        const int result = RunBoth("blur", batch, target11, target12,
            [](const std::vector<std::uint8_t>& pixels, const char* backend) {
                const auto centre = At(pixels, 32, 32);
                const auto leftEdge = At(pixels, 14, 32);
                const auto topEdge = At(pixels, 32, 14);
                const auto outside = At(pixels, 2, 2);
                if (centre.alpha < 240) {
                    std::fprintf(stderr, "blur/%s: centre alpha %d should stay near opaque (4 sigma from every edge)\n",
                                 backend, centre.alpha);
                    return 1;
                }
                if (leftEdge.alpha <= 0 || leftEdge.alpha >= centre.alpha) {
                    std::fprintf(stderr, "blur/%s: 2 px outside the left edge alpha %d should be a partial edge below the centre %d\n",
                                 backend, leftEdge.alpha, centre.alpha);
                    return 1;
                }
                if (topEdge.alpha <= 0 || topEdge.alpha >= centre.alpha) {
                    std::fprintf(stderr, "blur/%s: 2 px above the top edge alpha %d should be a partial edge below the centre %d\n",
                                 backend, topEdge.alpha, centre.alpha);
                    return 1;
                }
                if (outside.alpha != 0) {
                    std::fprintf(stderr, "blur/%s: alpha %d outside the layer bounds should be zero\n",
                                 backend, outside.alpha);
                    return 1;
                }
                std::printf("[blur/%s] centre=%d leftEdge=%d topEdge=%d outside=%d\n", backend,
                            centre.alpha, leftEdge.alpha, topEdge.alpha, outside.alpha);
                return 0;
            });
        if (result != 0) return 1;
    }

    // ---- 投影：偏移方向出现近黑的阴影带，反方向 3 sigma 之外应当几乎为零，方块本体仍是白色。
    // ---- Drop shadow: a near-black band appears in the offset direction, the opposite side 3 sigma away stays
    // nearly zero, and the square itself remains white.
    {
        GpuDrawBatch batch;
        batch.Begin(nullptr);
        CMM_EXPECT_FILTER(BuildShadow(batch));
        const int result = RunBoth("shadow", batch, target11, target12,
            [](const std::vector<std::uint8_t>& pixels, const char* backend) {
                const auto centre = At(pixels, 32, 32);
                const auto band = At(pixels, 52, 32);
                const auto opposite = At(pixels, 12, 32);
                const auto outside = At(pixels, 2, 2);
                if (centre.alpha < 240 || centre.red < 240) {
                    std::fprintf(stderr, "shadow/%s: centre red %d alpha %d should stay opaque white\n",
                                 backend, centre.red, centre.alpha);
                    return 1;
                }
                if (band.alpha <= 40) {
                    std::fprintf(stderr, "shadow/%s: offset band alpha %d should be clearly visible\n",
                                 backend, band.alpha);
                    return 1;
                }
                if (band.red > 16 || band.green > 16 || band.blue > 16) {
                    std::fprintf(stderr, "shadow/%s: offset band %d/%d/%d should be near black\n", backend,
                                 band.red, band.green, band.blue);
                    return 1;
                }
                if (opposite.alpha > 8) {
                    std::fprintf(stderr, "shadow/%s: opposite side alpha %d should be nearly zero 3 sigma away\n",
                                 backend, opposite.alpha);
                    return 1;
                }
                if (outside.alpha != 0) {
                    std::fprintf(stderr, "shadow/%s: alpha %d outside the layer bounds should be zero\n",
                                 backend, outside.alpha);
                    return 1;
                }
                std::printf("[shadow/%s] centre=%d/%d band=%d/%d/%d/%d opposite=%d outside=%d\n", backend,
                            centre.red, centre.alpha, band.red, band.green, band.blue, band.alpha,
                            opposite.alpha, outside.alpha);
                return 0;
            });
        if (result != 0) return 1;
    }

    // ---- 颜色矩阵：红色通道归零，绿蓝与 alpha 保持，方块之外仍为空。
    // ---- Colour matrix: red goes to zero, green, blue and alpha stay, and outside the square stays empty.
    {
        GpuDrawBatch batch;
        batch.Begin(nullptr);
        CMM_EXPECT_FILTER(BuildGrade(batch));
        const int result = RunBoth("grade", batch, target11, target12,
            [](const std::vector<std::uint8_t>& pixels, const char* backend) {
                const auto centre = At(pixels, 32, 32);
                const auto inside = At(pixels, 8, 8);
                const auto outside = At(pixels, 2, 2);
                if (centre.red > 2) {
                    std::fprintf(stderr, "grade/%s: centre red %d should be zero\n", backend, centre.red);
                    return 1;
                }
                if (centre.green < 250 || centre.blue < 250 || centre.alpha < 250) {
                    std::fprintf(stderr, "grade/%s: centre %d/%d/%d should keep green, blue and alpha\n", backend,
                                 centre.green, centre.blue, centre.alpha);
                    return 1;
                }
                if (inside.alpha != 0) {
                    std::fprintf(stderr, "grade/%s: alpha %d inside the layer but outside the square should be zero\n",
                                 backend, inside.alpha);
                    return 1;
                }
                if (outside.alpha != 0) {
                    std::fprintf(stderr, "grade/%s: alpha %d outside the layer bounds should be zero\n",
                                 backend, outside.alpha);
                    return 1;
                }
                std::printf("[grade/%s] centre=%d/%d/%d/%d inside=%d outside=%d\n", backend,
                            centre.red, centre.green, centre.blue, centre.alpha, inside.alpha, outside.alpha);
                return 0;
            });
        if (result != 0) return 1;
    }

    // ---- 被拒的滤镜链：图层照画但不带滤镜，边缘必须是硬的，一像素外严格为零。
    // ---- Rejected chain: the layer still draws, without filters, so the edge stays hard and one pixel outside is
    // exactly zero.
    {
        GpuDrawBatch batch;
        batch.Begin(nullptr);
        CMM_EXPECT_FILTER(BuildRejected(batch));
        CMM_EXPECT_FILTER(batch.LayerOperations()[0].filtersRejected);
        CMM_EXPECT_FILTER(batch.LayerOperations()[0].layer.filter_count == 0);
        const int result = RunBoth("rejected", batch, target11, target12,
            [](const std::vector<std::uint8_t>& pixels, const char* backend) {
                const auto inside = At(pixels, 32, 32);
                const auto hardEdge = At(pixels, 15, 32);
                if (inside.alpha < 250) {
                    std::fprintf(stderr, "rejected/%s: inside alpha %d should stay opaque\n", backend, inside.alpha);
                    return 1;
                }
                if (hardEdge.alpha != 0) {
                    std::fprintf(stderr, "rejected/%s: alpha %d one pixel outside the square should be zero\n",
                                 backend, hardEdge.alpha);
                    return 1;
                }
                std::printf("[rejected/%s] inside=%d hardEdge=%d\n", backend, inside.alpha, hardEdge.alpha);
                return 0;
            });
        if (result != 0) return 1;
    }

    // ---- matrix_amount 为 0 的颜色矩阵必须完全不改色：与未过滤一致，证明链路真正写入了 params.w，
    //      否则着色器读到的永远是 0，分级就会静默成为无操作。
    // ---- A colour matrix with matrix_amount 0 must leave the colour untouched, identical to unfiltered.
    // That proves the chain really writes params.w; otherwise the shader would always read 0 and grading
    // would silently become a no-op.
    {
        GpuDrawBatch batch;
        batch.Begin(nullptr);
        CMM_EXPECT_FILTER(BuildGrade(batch, 0.0f));
        const int result = RunBoth("grade_amount0", batch, target11, target12,
            [](const std::vector<std::uint8_t>& pixels, const char* backend) {
                const auto centre = At(pixels, 32, 32);
                const auto inside = At(pixels, 8, 8);
                if (centre.red < 250 || centre.green < 250 || centre.blue < 250 || centre.alpha < 250) {
                    std::fprintf(stderr, "grade_amount0/%s: centre %d/%d/%d/%d should stay opaque white\n",
                                 backend, centre.red, centre.green, centre.blue, centre.alpha);
                    return 1;
                }
                if (inside.alpha != 0) {
                    std::fprintf(stderr, "grade_amount0/%s: alpha %d inside the layer but outside the square should be zero\n",
                                 backend, inside.alpha);
                    return 1;
                }
                std::printf("[grade_amount0/%s] centre=%d/%d/%d/%d inside=%d\n", backend,
                            centre.red, centre.green, centre.blue, centre.alpha, inside.alpha);
                return 0;
            });
        if (result != 0) return 1;
    }

    // ---- 边缘取样模式：同一形状分别以夹取、镜像、重复运行。采样点 (1,32) 紧贴左边界，模糊抽样越过
    //      纹理边界，三种模式必须两两可分（夹取最亮、镜像居中、重复最暗），否则 offset.z 没有真正被写入。
    // ---- Edge sampling modes: the same shape runs as clamp, mirror and wrap. The sample point (1,32)
    // hugs the left boundary, so blur taps cross the texture edge and the three modes must be pairwise
    // separated (clamp brightest, mirror middle, wrap darkest); otherwise offset.z is not really written.
    {
        const int edges[3]{CRIMSON_BLUR_EDGE_CLAMP, CRIMSON_BLUR_EDGE_MIRROR, CRIMSON_BLUR_EDGE_WRAP};
        const char* names[3]{"clamp", "mirror", "wrap"};
        int alpha11[3]{};
        int alpha12[3]{};
        for (unsigned e = 0; e < 3; ++e) {
            GpuDrawBatch batch;
            batch.Begin(nullptr);
            CMM_EXPECT_FILTER(BuildEdge(batch, edges[e]));
            std::vector<std::uint8_t> pixels11, pixels12;
            if (!target11.Render(batch, pixels11) || !target12.Render(batch, pixels12)) {
                std::fprintf(stderr, "edge/%s: record failed\n", names[e]);
                return 1;
            }
            if (CompareBackends(pixels11, pixels12, names[e]) != 0) return 1;
            alpha11[e] = At(pixels11, 1, 32).alpha;
            alpha12[e] = At(pixels12, 1, 32).alpha;
            std::printf("[edge/%s] D3D11 alpha=%d D3D12 alpha=%d\n", names[e], alpha11[e], alpha12[e]);
        }
        for (unsigned backend = 0; backend < 2; ++backend) {
            const int* alphas = backend == 0 ? alpha11 : alpha12;
            const char* name = backend == 0 ? "D3D11" : "D3D12";
            if (alphas[2] <= 0) {
                std::fprintf(stderr, "edge/%s: wrap alpha %d should be above zero, the blur did run\n",
                             name, alphas[2]);
                return 1;
            }
            if (alphas[0] < alphas[1] + 8 || alphas[1] < alphas[2] + 8) {
                std::fprintf(stderr, "edge/%s: clamp %d, mirror %d, wrap %d should be strictly separated "
                                     "(clamp > mirror > wrap) by at least 8\n", name, alphas[0], alphas[1],
                             alphas[2]);
                return 1;
            }
        }
    }

    // ---- 越界的 edge 必须大声拒绝：Append 标记滤镜链被拒并记录独立原因，图层按无滤镜绘制（硬边）。
    // ---- An out-of-range edge is refused loudly: Append marks the chain rejected with a distinct reason
    // and the layer draws unfiltered (hard edge).
    {
        GpuDrawBatch batch;
        batch.Begin(nullptr);
        CrimsonLayerFilter blur = Filter(CRIMSON_LAYER_BLUR);
        blur.radius = 8.0f;
        blur.quality = 0.5f;
        blur.edge = 99;
        CMM_EXPECT_FILTER(BuildLayer(batch, &blur, 1));
        CMM_EXPECT_FILTER(batch.LayerOperations()[0].filtersRejected);
        CMM_EXPECT_FILTER(batch.LayerOperations()[0].filtersMalformed);
        CMM_EXPECT_FILTER(batch.LayerOperations()[0].layer.filter_count == 0);
        const int result = RunBoth("bad_edge", batch, target11, target12,
            [](const std::vector<std::uint8_t>& pixels, const char* backend) {
                const auto inside = At(pixels, 32, 32);
                const auto hardEdge = At(pixels, 15, 32);
                if (inside.alpha < 250) {
                    std::fprintf(stderr, "bad_edge/%s: inside alpha %d should stay opaque\n", backend,
                                 inside.alpha);
                    return 1;
                }
                if (hardEdge.alpha != 0) {
                    std::fprintf(stderr, "bad_edge/%s: alpha %d one pixel outside the square should be zero (unfiltered)\n",
                                 backend, hardEdge.alpha);
                    return 1;
                }
                std::printf("[bad_edge/%s] inside=%d hardEdge=%d\n", backend, inside.alpha, hardEdge.alpha);
                return 0;
            });
        if (result != 0) return 1;
    }

    // ---- 旧版短结构：struct_size 止于 edge 之前，edge 与 matrix_amount 取历史默认值（镜像、1），
    //      宿主不越界读，旧调用方行为不变。
    // ---- An older short struct: struct_size stops before edge, so edge and matrix_amount take the
    // historical defaults (mirror, 1); the host reads nothing out of bounds and old callers keep their
    // behaviour.
    {
        GpuDrawBatch batch;
        batch.Begin(nullptr);
        CrimsonLayerFilter blur = Filter(CRIMSON_LAYER_BLUR);
        blur.radius = 8.0f;
        blur.quality = 0.5f;
        blur.struct_size = offsetof(CrimsonLayerFilter, edge);
        CMM_EXPECT_FILTER(BuildLayer(batch, &blur, 1));
        CMM_EXPECT_FILTER(!batch.LayerOperations()[0].filtersRejected);
        CMM_EXPECT_FILTER(batch.LayerOperations()[0].filters.size() == 1);
        CMM_EXPECT_FILTER(batch.LayerOperations()[0].filters[0].edge == CRIMSON_BLUR_EDGE_MIRROR);
        CMM_EXPECT_FILTER(batch.LayerOperations()[0].filters[0].matrix_amount == 1.0f);
    }

    // ---- 跳过的回退：图层带滤镜但不允许退化，断言命令被接受、图层被记录，且回退标志随命令到达批次。
    // ---- Skip fallback: the layer carries filters and refuses to degrade; assert the command is accepted, the
    // layer is recorded and the fallback flag reaches the batch with the command.
    {
        GpuDrawBatch batch;
        batch.Begin(nullptr);
        CMM_EXPECT_FILTER(BuildSkip(batch));
        CMM_EXPECT_FILTER(batch.LayerOperations()[0].skipWhenUnsupported);
        CMM_EXPECT_FILTER(batch.LayerOperations()[0].filters.size() == 1);
    }

    // ---- Surface 路线：带滤镜的 PushLayer 必须真的把滤镜送进批次，否则这条能力对模组不可达。
    // ---- Surface route: the filter-carrying PushLayer has to reach the batch, otherwise the capability stays
    // unreachable for mods.
    {
        GpuDrawBatch batch;
        batch.Begin(nullptr);
        cmm::rendering::FontStack fonts;
        cmm::gfx::Surface surface;
        surface.Attach(&batch, &fonts, kSize, kSize);
        cmm::gfx::BrushHolder white;
        {
            cmm::gfx::Brush* raw = nullptr;
            CMM_EXPECT_FILTER(surface.CreateSolidColorBrush({1.0f, 1.0f, 1.0f, 1.0f}, &raw) && raw);
            white.reset(raw);
        }
        CrimsonLayerFilter blur = Filter(CRIMSON_LAYER_BLUR);
        blur.radius = 8.0f;
        blur.quality = 0.5f;
        surface.PushLayer(cmm::gfx::MakeRect(kLayerLeft, kLayerTop, kLayerRight, kLayerBottom), 1.0f, &blur, 1,
                          cmm::gfx::Surface::LayerFallback::DrawUnfiltered);
        surface.FillRectangle(cmm::gfx::MakeRect(kSquareLeft, kSquareTop, kSquareRight, kSquareBottom), white.get());
        surface.PopLayer();
        CMM_EXPECT_FILTER(batch.LayerOperations().size() == 2);
        CMM_EXPECT_FILTER(batch.LayerOperations()[0].kind == CRIMSON_DRAW_LAYER_BEGIN);
        CMM_EXPECT_FILTER(batch.LayerOperations()[0].layer.filter_count == 1);
        CMM_EXPECT_FILTER(batch.LayerOperations()[0].filters.size() == 1);
        CMM_EXPECT_FILTER(batch.LayerOperations()[0].filters[0].kind == CRIMSON_LAYER_BLUR);
        const int result = RunBoth("surface", batch, target11, target12,
            [](const std::vector<std::uint8_t>& pixels, const char* backend) {
                const auto centre = At(pixels, 32, 32);
                const auto blurredEdge = At(pixels, 14, 32);
                if (centre.alpha < 240) {
                    std::fprintf(stderr, "surface/%s: centre alpha %d should stay near opaque\n", backend,
                                 centre.alpha);
                    return 1;
                }
                if (blurredEdge.alpha <= 0 || blurredEdge.alpha >= centre.alpha) {
                    std::fprintf(stderr, "surface/%s: edge alpha %d should show the blur reaching past the shape\n",
                                 backend, blurredEdge.alpha);
                    return 1;
                }
                std::printf("[surface/%s] centre=%d edge=%d\n", backend, centre.alpha, blurredEdge.alpha);
                return 0;
            });
        if (result != 0) return 1;
    }

    // ---- 原有调用形状不变：无滤镜的 PushLayer 仍然只压不透明度，不产生图层命令。
    // ---- The old call shapes are unchanged: the unfiltered PushLayer still only pushes opacity and records no
    // layer command.
    {
        GpuDrawBatch batch;
        batch.Begin(nullptr);
        cmm::rendering::FontStack fonts;
        cmm::gfx::Surface surface;
        surface.Attach(&batch, &fonts, kSize, kSize);
        surface.PushLayer(0.5f);
        surface.PopLayer();
        CMM_EXPECT_FILTER(batch.LayerOperations().empty());
    }

    // ---- 界面图集满时的中帧重排（回归）：四张各占图集一半宽高的纯色图恰好装满整个界面图集，
    //      第五张必定分配失败。旧实现在失败时中帧清空并重排图集，本帧早先发射的四边形会采样被清零或
    //      重分配的空间（行背景消失）；现在重排挂到帧边界，早先的四边形必须保持原像素，放不下的图像
    //      只跳过这一条命令。
    // ---- Mid-frame repack on a full UI atlas (regression): four solid images each half the atlas in
    // both dimensions exactly fill it, so a fifth must fail allocation. The old implementation cleared and
    // repacked the atlas mid-frame, making quads emitted earlier this frame sample zeroed or reassigned
    // space (vanished row backgrounds). The repack is now deferred to the frame boundary: earlier quads
    // must keep their pixels and the image that did not fit is skipped as a single command.
    {
        const std::uint64_t kIdA = 0xA11, kIdB = 0xB22, kIdC = 0xC33, kIdD = 0xD44, kIdE = 0xE55;
        std::vector<std::uint8_t> pixA, pixB, pixC, pixD, pixE;
        SolidImage(pixA, kTileWidth, kTileHeight, 0, 0, 255);     // red
        SolidImage(pixB, kTileWidth, kTileHeight, 0, 255, 0);     // green
        SolidImage(pixC, kTileWidth, kTileHeight, 255, 0, 0);     // blue
        SolidImage(pixD, kTileWidth, kTileHeight, 0, 255, 255);   // yellow
        SolidImage(pixE, kTileWidth, kTileHeight, 255, 0, 255);   // magenta
        const Rect whole{0.0f, 0.0f, float(kTileWidth), float(kTileHeight)};

        GpuDrawBatch batch(1);
        batch.Begin(nullptr);
        CMM_EXPECT_FILTER(batch.AddUiBitmap(kIdA, pixA.data(), kTileWidth, kTileHeight, kTileWidth * 4, 1));
        CMM_EXPECT_FILTER(batch.UiQuad(kIdA, 0.0f, 0.0f, 16.0f, 16.0f, whole, kWhite, Rect{}));
        CMM_EXPECT_FILTER(batch.AddUiBitmap(kIdB, pixB.data(), kTileWidth, kTileHeight, kTileWidth * 4, 1));
        CMM_EXPECT_FILTER(batch.UiQuad(kIdB, 16.0f, 0.0f, 32.0f, 16.0f, whole, kWhite, Rect{}));
        CMM_EXPECT_FILTER(batch.AddUiBitmap(kIdC, pixC.data(), kTileWidth, kTileHeight, kTileWidth * 4, 1));
        CMM_EXPECT_FILTER(batch.UiQuad(kIdC, 0.0f, 16.0f, 16.0f, 32.0f, whole, kWhite, Rect{}));
        CMM_EXPECT_FILTER(batch.AddUiBitmap(kIdD, pixD.data(), kTileWidth, kTileHeight, kTileWidth * 4, 1));
        CMM_EXPECT_FILTER(batch.UiQuad(kIdD, 16.0f, 16.0f, 32.0f, 32.0f, whole, kWhite, Rect{}));
        // 四张恰好装满：第五张必须失败，且不得清空或移动已经登记的内容。
        // Four exactly fill the atlas: the fifth must fail without clearing or moving what is registered.
        CMM_EXPECT_FILTER(!batch.AddUiBitmap(kIdE, pixE.data(), kTileWidth, kTileHeight, kTileWidth * 4, 1));
        const size_t mark = batch.Instances().size();
        CMM_EXPECT_FILTER(batch.UiQuad(kIdA, 0.0f, 0.0f, 16.0f, 16.0f, whole, kWhite, Rect{}));
        CMM_EXPECT_FILTER(batch.Instances().size() == mark + 1);
        // 两次 A 四边形的 uv 必须逐位相同：登记既没有被清空也没有被移动。
        // Both A quads must carry byte-identical uv: the registration was neither cleared nor moved.
        CMM_EXPECT_FILTER(std::memcmp(&batch.Instances()[0].texture[0],
                                     &batch.Instances()[mark].texture[0], sizeof(float) * 4) == 0);
        // E 登记失败，按标识取四边形必须报告找不到，而不是画出空框。
        // E failed to register, so looking up its quad must report the missing identity, not draw an
        // empty box.
        CMM_EXPECT_FILTER(!batch.UiQuad(kIdE, 32.0f, 0.0f, 48.0f, 16.0f, whole, kWhite, Rect{}));

        const auto checkColors = [](const std::vector<std::uint8_t>& pixels, const char* backend,
                                    const char* label) {
            const auto a = At(pixels, 8, 8);
            const auto b = At(pixels, 24, 8);
            const auto c = At(pixels, 8, 24);
            const auto d = At(pixels, 24, 24);
            const auto e = At(pixels, 40, 8);
            if (a.red < 250 || a.green > 5 || a.blue > 5 || a.alpha < 250) {
                std::fprintf(stderr, "%s/%s: A %d/%d/%d/%d should stay red; a mid-frame repack would "
                                     "have made it sample reassigned space\n", label, backend, a.red,
                             a.green, a.blue, a.alpha);
                return 1;
            }
            if (b.green < 250 || b.red > 5 || b.blue > 5 || b.alpha < 250) {
                std::fprintf(stderr, "%s/%s: B %d/%d/%d/%d should stay green\n", label, backend,
                             b.red, b.green, b.blue, b.alpha);
                return 1;
            }
            if (c.blue < 250 || c.red > 5 || c.green > 5 || c.alpha < 250) {
                std::fprintf(stderr, "%s/%s: C %d/%d/%d/%d should stay blue\n", label, backend,
                             c.red, c.green, c.blue, c.alpha);
                return 1;
            }
            if (d.red < 250 || d.green < 250 || d.blue > 5 || d.alpha < 250) {
                std::fprintf(stderr, "%s/%s: D %d/%d/%d/%d should stay yellow\n", label, backend,
                             d.red, d.green, d.blue, d.alpha);
                return 1;
            }
            if (e.alpha != 0) {
                std::fprintf(stderr, "%s/%s: E alpha %d should be zero, the image that did not fit was "
                                     "skipped\n", label, backend, e.alpha);
                return 1;
            }
            std::printf("[%s/%s] A=%d/%d/%d/%d B=%d/%d/%d/%d C=%d/%d/%d/%d D=%d/%d/%d/%d E=%d\n",
                        label, backend, a.red, a.green, a.blue, a.alpha, b.red, b.green, b.blue,
                        b.alpha, c.red, c.green, c.blue, c.alpha, d.red, d.green, d.blue, d.alpha,
                        e.alpha);
            return 0;
        };
        const int result = RunBoth("ui_atlas_full", batch, target11, target12,
            [&](const std::vector<std::uint8_t>& pixels, const char* backend) {
                return checkColors(pixels, backend, "ui_atlas_full");
            });
        if (result != 0) return 1;

        // 帧边界重排：Begin() 执行挂起的重排，登记表清空，之后按需重新登记，像素必须与第一帧相同。
        // Boundary repack: Begin() runs the pending repack, the registry is dropped, identities
        // re-register on demand, and the pixels must match the first frame.
        batch.Begin(nullptr);
        CMM_EXPECT_FILTER(!batch.UiQuad(kIdA, 0.0f, 0.0f, 16.0f, 16.0f, whole, kWhite, Rect{}));
        CMM_EXPECT_FILTER(batch.AddUiBitmap(kIdA, pixA.data(), kTileWidth, kTileHeight, kTileWidth * 4, 1));
        CMM_EXPECT_FILTER(batch.AddUiBitmap(kIdB, pixB.data(), kTileWidth, kTileHeight, kTileWidth * 4, 1));
        CMM_EXPECT_FILTER(batch.AddUiBitmap(kIdC, pixC.data(), kTileWidth, kTileHeight, kTileWidth * 4, 1));
        CMM_EXPECT_FILTER(batch.AddUiBitmap(kIdD, pixD.data(), kTileWidth, kTileHeight, kTileWidth * 4, 1));
        CMM_EXPECT_FILTER(batch.UiQuad(kIdA, 0.0f, 0.0f, 16.0f, 16.0f, whole, kWhite, Rect{}));
        CMM_EXPECT_FILTER(batch.UiQuad(kIdB, 16.0f, 0.0f, 32.0f, 16.0f, whole, kWhite, Rect{}));
        CMM_EXPECT_FILTER(batch.UiQuad(kIdC, 0.0f, 16.0f, 16.0f, 32.0f, whole, kWhite, Rect{}));
        CMM_EXPECT_FILTER(batch.UiQuad(kIdD, 16.0f, 16.0f, 32.0f, 32.0f, whole, kWhite, Rect{}));
        const int repackResult = RunBoth("ui_atlas_repack", batch, target11, target12,
            [&](const std::vector<std::uint8_t>& pixels, const char* backend) {
                return checkColors(pixels, backend, "ui_atlas_repack");
            });
        if (repackResult != 0) return 1;
    }

    // ---- 命令级退化：通过 Append 提交常驻图像命令，放不下的那一条只被跳过，整批仍被接受，已登记的
    //      图像照常绘制。
    // ---- Command-level degradation: resident image commands submitted through Append skip only the
    // command that did not fit; the batch is still accepted and registered images draw normally.
    {
        const std::uint64_t kIdA = 0xA11, kIdB = 0xB22, kIdC = 0xC33, kIdD = 0xD44, kIdE = 0xE55;
        std::vector<std::uint8_t> pixA, pixB, pixC, pixD, pixE;
        SolidImage(pixA, kTileWidth, kTileHeight, 0, 0, 255);
        SolidImage(pixB, kTileWidth, kTileHeight, 0, 255, 0);
        SolidImage(pixC, kTileWidth, kTileHeight, 255, 0, 0);
        SolidImage(pixD, kTileWidth, kTileHeight, 0, 255, 255);
        SolidImage(pixE, kTileWidth, kTileHeight, 255, 0, 255);

        GpuDrawBatch batch(1);
        batch.Begin(nullptr);
        // 直接登记装满图集，A 也在其中；随后的命令里 A 命中登记表，E 触发分配失败。
        // Pre-fill the atlas by direct registration including A; in the commands below A hits the
        // registry and E triggers the allocation failure.
        CMM_EXPECT_FILTER(batch.AddUiBitmap(kIdA, pixA.data(), kTileWidth, kTileHeight, kTileWidth * 4, 1));
        CMM_EXPECT_FILTER(batch.AddUiBitmap(kIdB, pixB.data(), kTileWidth, kTileHeight, kTileWidth * 4, 1));
        CMM_EXPECT_FILTER(batch.AddUiBitmap(kIdC, pixC.data(), kTileWidth, kTileHeight, kTileWidth * 4, 1));
        CMM_EXPECT_FILTER(batch.AddUiBitmap(kIdD, pixD.data(), kTileWidth, kTileHeight, kTileWidth * 4, 1));
        StubProvider provider;
        provider.Add(kIdA, pixA);
        provider.Add(kIdE, pixE);
        batch.SetImageProvider(&StubProvider::Fetch, &provider);

        CrimsonDrawCommand commands[2]{};
        commands[0].kind = CRIMSON_DRAW_IMAGE;
        commands[0].image_id = kIdA;
        commands[0].left = 0.0f;
        commands[0].top = 0.0f;
        commands[0].right = 16.0f;
        commands[0].bottom = 16.0f;
        commands[0].image_opacity = 1.0f;
        commands[1].kind = CRIMSON_DRAW_IMAGE;
        commands[1].image_id = kIdE;
        commands[1].left = 32.0f;
        commands[1].top = 0.0f;
        commands[1].right = 48.0f;
        commands[1].bottom = 16.0f;
        commands[1].image_opacity = 1.0f;
        // 整批必须被接受：E 只跳过自己这一条，而不是拒掉整批。
        // The batch must be accepted: E skips only itself instead of refusing the whole batch.
        CMM_EXPECT_FILTER(batch.Append(commands, 2));
        CMM_EXPECT_FILTER(batch.AcceptedAll());
        CMM_EXPECT_FILTER(batch.Instances().size() == 1);
        const int result = RunBoth("ui_atlas_command", batch, target11, target12,
            [](const std::vector<std::uint8_t>& pixels, const char* backend) {
                const auto a = At(pixels, 8, 8);
                const auto e = At(pixels, 40, 8);
                if (a.red < 250 || a.alpha < 250) {
                    std::fprintf(stderr, "ui_atlas_command/%s: A %d/%d/%d/%d should draw red\n",
                                 backend, a.red, a.green, a.blue, a.alpha);
                    return 1;
                }
                if (e.alpha != 0) {
                    std::fprintf(stderr, "ui_atlas_command/%s: E alpha %d should be zero, skipped\n",
                                 backend, e.alpha);
                    return 1;
                }
                std::printf("[ui_atlas_command/%s] A=%d/%d/%d/%d E=%d\n", backend, a.red, a.green,
                            a.blue, a.alpha, e.alpha);
                return 0;
            });
        if (result != 0) return 1;
    }

    // ---- 常驻图像原地更新与 D3D11 / D3D12 脏矩形局部上传（回归）：连续三帧原地修改不同图像的像素，
    //      验证切片数保持为 1、不触发全量重传，且两套后端都能精确采样到最新像素。
    // ---- In-place resident image update & D3D11/D3D12 dirty-rect upload: update different images across
    // three frames, verifying slice count stays 1 without full repack and both backends sample updated pixels.
    {
        struct MutableEntry {
            std::vector<std::uint8_t> pixels;
            std::uint64_t revision = 1;
        };
        struct MutableProvider {
            std::unordered_map<std::uint64_t, MutableEntry> entries;
            static bool Fetch(void* ctx, std::uint64_t id, const std::uint8_t** pixels, unsigned* width,
                              unsigned* height, unsigned* stride, std::uint64_t* revision) {
                auto* self = static_cast<MutableProvider*>(ctx);
                const auto it = self->entries.find(id);
                if (it == self->entries.end()) return false;
                *pixels = it->second.pixels.data();
                *width = 16;
                *height = 16;
                *stride = 16 * 4;
                *revision = it->second.revision;
                return true;
            }
            static std::uint64_t Revision(void* ctx, std::uint64_t id) {
                auto* self = static_cast<MutableProvider*>(ctx);
                const auto it = self->entries.find(id);
                return it == self->entries.end() ? 0 : it->second.revision;
            }
        };

        const std::uint64_t kIdA = 0xD001, kIdB = 0xD002;
        MutableProvider provider;
        SolidImage(provider.entries[kIdA].pixels, 16, 16, 0, 0, 255);   // red
        SolidImage(provider.entries[kIdB].pixels, 16, 16, 255, 0, 0);   // blue

        GpuDrawBatch batch;
        batch.SetImageProvider(&MutableProvider::Fetch, &provider);
        batch.SetImageRevisionProvider(&MutableProvider::Revision, &provider);

        CrimsonDrawCommand cmds[2]{};
        cmds[0].kind = CRIMSON_DRAW_IMAGE;
        cmds[0].image_id = kIdA;
        cmds[0].left = 0.0f; cmds[0].top = 0.0f; cmds[0].right = 32.0f; cmds[0].bottom = 32.0f;
        cmds[0].image_opacity = 1.0f;
        cmds[1].kind = CRIMSON_DRAW_IMAGE;
        cmds[1].image_id = kIdB;
        cmds[1].left = 32.0f; cmds[1].top = 0.0f; cmds[1].right = 64.0f; cmds[1].bottom = 32.0f;
        cmds[1].image_opacity = 1.0f;

        // 第 1 帧：首次登记 A(红)、B(蓝)
        // Frame 1: initial registration A(red), B(blue)
        batch.Begin(nullptr);
        CMM_EXPECT_FILTER(batch.Append(cmds, 2));
        if (RunBoth("ui_atlas_inplace_f1", batch, target11, target12,
            [](const std::vector<std::uint8_t>& pixels, const char* backend) {
                const auto a = At(pixels, 16, 16);
                const auto b = At(pixels, 48, 16);
                if (a.red < 250 || a.green > 10 || b.blue < 250 || b.red > 10) {
                    std::fprintf(stderr, "ui_atlas_inplace_f1/%s: unexpected A=%d/%d/%d B=%d/%d/%d\n",
                                 backend, a.red, a.green, a.blue, b.red, b.green, b.blue);
                    return 1;
                }
                return 0;
            }) != 0) return 1;

        // 第 2 帧：仅原地更新 A 为绿，B 不变 -> 只有 1 个脏矩形，无全量重传
        // Frame 2: update only A to green, B unchanged -> 1 dirty rect, no full upload
        SolidImage(provider.entries[kIdA].pixels, 16, 16, 0, 255, 0);
        ++provider.entries[kIdA].revision;
        batch.Begin(nullptr);
        CMM_EXPECT_FILTER(batch.Append(cmds, 2));
        CMM_EXPECT_FILTER(batch.UiAtlasSlices() == 1);
        CMM_EXPECT_FILTER(!batch.UiFullUploadPending());
        CMM_EXPECT_FILTER(batch.UiDirtyRects().size() == 1);
        if (RunBoth("ui_atlas_inplace_f2", batch, target11, target12,
            [](const std::vector<std::uint8_t>& pixels, const char* backend) {
                const auto a = At(pixels, 16, 16);
                const auto b = At(pixels, 48, 16);
                if (a.green < 250 || a.red > 10 || b.blue < 250 || b.red > 10) {
                    std::fprintf(stderr, "ui_atlas_inplace_f2/%s: unexpected A=%d/%d/%d B=%d/%d/%d\n",
                                 backend, a.red, a.green, a.blue, b.red, b.green, b.blue);
                    return 1;
                }
                return 0;
            }) != 0) return 1;

        // 第 3 帧：同时原地更新 A 为青、B 为黄 -> 2 个脏矩形，切片仍为 1
        // Frame 3: update both A to cyan and B to yellow -> 2 dirty rects, slices still 1
        SolidImage(provider.entries[kIdA].pixels, 16, 16, 255, 255, 0);
        ++provider.entries[kIdA].revision;
        SolidImage(provider.entries[kIdB].pixels, 16, 16, 0, 255, 255);
        ++provider.entries[kIdB].revision;
        batch.Begin(nullptr);
        CMM_EXPECT_FILTER(batch.Append(cmds, 2));
        CMM_EXPECT_FILTER(batch.UiAtlasSlices() == 1);
        CMM_EXPECT_FILTER(!batch.UiFullUploadPending());
        CMM_EXPECT_FILTER(batch.UiDirtyRects().size() == 2);
        if (RunBoth("ui_atlas_inplace_f3", batch, target11, target12,
            [](const std::vector<std::uint8_t>& pixels, const char* backend) {
                const auto a = At(pixels, 16, 16);
                const auto b = At(pixels, 48, 16);
                if (a.blue < 250 || a.green < 250 || a.red > 10 ||
                    b.red < 250 || b.green < 250 || b.blue > 10) {
                    std::fprintf(stderr, "ui_atlas_inplace_f3/%s: unexpected A=%d/%d/%d B=%d/%d/%d\n",
                                 backend, a.red, a.green, a.blue, b.red, b.green, b.blue);
                    return 1;
                }
                std::printf("[ui_atlas_inplace/%s] A=%d/%d/%d B=%d/%d/%d\n", backend,
                            a.red, a.green, a.blue, b.red, b.green, b.blue);
                return 0;
            }) != 0) return 1;
    }

    // ---- 层描述与滤镜值的校验（回归）：struct_size 有界拷贝、非有限值拒绝。
    // ---- Descriptor and filter-value validation (regression): struct_size-bounded layer copy and
    // non-finite value refusal.
    {
        CrimsonDrawCommand commands[3]{};
        commands[0].kind = CRIMSON_DRAW_LAYER_BEGIN;
        commands[0].left = kLayerLeft;
        commands[0].top = kLayerTop;
        commands[0].right = kLayerRight;
        commands[0].bottom = kLayerBottom;
        commands[1].kind = CRIMSON_DRAW_FILL_RECT;
        commands[1].left = kSquareLeft;
        commands[1].top = kSquareTop;
        commands[1].right = kSquareRight;
        commands[1].bottom = kSquareBottom;
        commands[1].color = kWhite;
        commands[2].kind = CRIMSON_DRAW_LAYER_END;

        // 短层结构：struct_size 只覆盖 bounds，Append 必须有界拷贝（尾部字段清零）而不是越界读。
        // Short layer struct: struct_size covers only the bounds; Append must copy bounded (tail
        // zeroed) instead of reading out of bounds.
        GpuDrawBatch batch;
        batch.Begin(nullptr);
        CrimsonLayerEffect layer{};
        layer.struct_size = offsetof(CrimsonLayerEffect, opacity);
        layer.left = kLayerLeft;
        layer.top = kLayerTop;
        layer.right = kLayerRight;
        layer.bottom = kLayerBottom;
        CrimsonDrawPaint paint{};
        paint.struct_size = sizeof(paint);
        paint.layer = &layer;
        commands[0].paint = &paint;
        CMM_EXPECT_FILTER(batch.Append(commands, 3));
        CMM_EXPECT_FILTER(batch.LayerOperations().size() == 2);
        CMM_EXPECT_FILTER(batch.LayerOperations()[0].layer.opacity == 0.0f);
        CMM_EXPECT_FILTER(batch.LayerOperations()[0].layer.filter_count == 0u);

        // 连 bounds 都覆盖不了的 struct_size 必须拒绝整条命令。
        // A struct_size too short to cover the bounds must refuse the command.
        GpuDrawBatch batch2;
        batch2.Begin(nullptr);
        CrimsonLayerEffect shortLayer{};
        shortLayer.struct_size = 8;
        shortLayer.left = kLayerLeft;
        paint.layer = &shortLayer;
        CMM_EXPECT_FILTER(!batch2.Append(commands, 3));

        // NaN 层边界同样拒绝整条命令。
        // NaN layer bounds refuse the command as well.
        GpuDrawBatch batch3;
        batch3.Begin(nullptr);
        CrimsonLayerEffect nanLayer{};
        nanLayer.struct_size = sizeof(nanLayer);
        nanLayer.left = std::numeric_limits<float>::quiet_NaN();
        nanLayer.top = kLayerTop;
        nanLayer.right = kLayerRight;
        nanLayer.bottom = kLayerBottom;
        nanLayer.opacity = 1.0f;
        paint.layer = &nanLayer;
        CMM_EXPECT_FILTER(!batch3.Append(commands, 3));

        // NaN 滤镜字段：链按畸形处理——标记拒绝、按不带滤镜绘制（硬边），两条后端一致。
        // NaN filter fields: the chain is treated as malformed — flagged rejected and drawn unfiltered
        // (hard edge), identically on both backends.
        GpuDrawBatch batch4;
        batch4.Begin(nullptr);
        CrimsonLayerFilter nanBlur = Filter(CRIMSON_LAYER_BLUR);
        nanBlur.radius = std::numeric_limits<float>::quiet_NaN();
        nanBlur.quality = 0.5f;
        CMM_EXPECT_FILTER(BuildLayer(batch4, &nanBlur, 1));
        CMM_EXPECT_FILTER(batch4.LayerOperations()[0].filtersRejected);
        CMM_EXPECT_FILTER(batch4.LayerOperations()[0].filtersMalformed);
        CMM_EXPECT_FILTER(batch4.LayerOperations()[0].layer.filter_count == 0u);
        const int nanResult = RunBoth("nan_radius", batch4, target11, target12,
            [](const std::vector<std::uint8_t>& pixels, const char* backend) {
                const auto inside = At(pixels, 32, 32);
                const auto hardEdge = At(pixels, 15, 32);
                if (inside.alpha < 250) {
                    std::fprintf(stderr, "nan_radius/%s: inside alpha %d should stay opaque\n", backend,
                                 inside.alpha);
                    return 1;
                }
                if (hardEdge.alpha != 0) {
                    std::fprintf(stderr, "nan_radius/%s: alpha %d one pixel outside the square should be "
                                         "zero (unfiltered)\n", backend, hardEdge.alpha);
                    return 1;
                }
                std::printf("[nan_radius/%s] inside=%d hardEdge=%d\n", backend, inside.alpha,
                            hardEdge.alpha);
                return 0;
            });
        if (nanResult != 0) return 1;

        // NaN 颜色矩阵元素同样按畸形链拒绝。
        // A NaN colour-matrix entry is refused as a malformed chain too.
        GpuDrawBatch batch5;
        batch5.Begin(nullptr);
        CrimsonLayerFilter nanGrade = Filter(CRIMSON_LAYER_COLOR_MATRIX);
        nanGrade.matrix[3] = std::numeric_limits<float>::quiet_NaN();
        CMM_EXPECT_FILTER(BuildLayer(batch5, &nanGrade, 1));
        CMM_EXPECT_FILTER(batch5.LayerOperations()[0].filtersRejected);
        CMM_EXPECT_FILTER(batch5.LayerOperations()[0].filtersMalformed);
        CMM_EXPECT_FILTER(batch5.LayerOperations()[0].layer.filter_count == 0u);
    }

    std::printf("[PASS] TestLayerFilterPixels\n");
    return 0;
}
