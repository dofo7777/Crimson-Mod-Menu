#include "overlay/hook/cmm_frame_capture.h"

#include "core/cmm_log.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#include <wrl/client.h>

// 本文件：异步截图（GPU->Readback 队列 + 后台线程）与 GPU-only 帧流（显存环形纹理 + Fence + 可选 NT 共享句柄）实现
// This file: implements async screenshots (GPU->readback queue + worker) and GPU-only frame streams (VRAM ring textures + fence + optional NT shared handles).

namespace cmm::hook {
namespace {

constexpr std::size_t kCaptureSlots = 4;
constexpr std::size_t kMaxPendingScreenshots = 16;
constexpr std::size_t kStreamRingSize = 3;

enum class SlotState {
    Idle,
    Recorded,
    PendingGpu,
};

struct CaptureSlot {
    SlotState state = SlotState::Idle;
    ID3D12CommandList* list = nullptr;
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    Microsoft::WRL::ComPtr<ID3D12Resource> readback;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    UINT64 fenceValue = 0;
    UINT64 readbackBytes = 0;
    UINT rowPitch = 0;
    UINT width = 0;
    UINT height = 0;
    DXGI_FORMAT dxgiFormat = DXGI_FORMAT_UNKNOWN;
    CrimsonCaptureSource source = CRIMSON_CAPTURE_SOURCE_ALL_UI;
    std::uint32_t hdrMode = 0;
    float paperWhiteNits = 200.0f;
    std::uint64_t frameIndex = 0;
    std::uint64_t timestampQpc = 0;
};

struct GpuStreamSlot {
    SlotState state = SlotState::Idle;
    ID3D12CommandList* list = nullptr;
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    Microsoft::WRL::ComPtr<ID3D12Resource> texture;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    HANDLE sharedHandle = nullptr;
    HANDLE fenceSharedHandle = nullptr;
    bool hasSharedHandles = false;
    UINT64 fenceValue = 0;
    UINT width = 0;
    UINT height = 0;
    DXGI_FORMAT dxgiFormat = DXGI_FORMAT_UNKNOWN;
    CrimsonCaptureSource source = CRIMSON_CAPTURE_SOURCE_ALL_UI;
    std::uint32_t hdrMode = 0;
    float paperWhiteNits = 200.0f;
    std::uint64_t frameIndex = 0;
    std::uint64_t timestampQpc = 0;
};

struct PendingScreenshot {
    std::string modId;
    CrimsonScreenshotRequest request{};
};

struct ActiveFrameStream {
    std::string modId;
    std::string streamId;
    CrimsonFrameStreamConfig config{};
    std::uint64_t lastDeliveredQpc = 0;
    std::uint64_t generation = 0;
};

std::mutex g_captureMutex;
std::condition_variable g_captureCv;
std::array<CaptureSlot, kCaptureSlots> g_slots{};
std::array<std::array<GpuStreamSlot, kStreamRingSize>, 3> g_streamRings{};
std::array<std::size_t, 3> g_streamCursors{};
std::vector<PendingScreenshot> g_screenshots;
std::vector<ActiveFrameStream> g_streams;
std::uint64_t g_generation = 0;
std::atomic<std::uint32_t> g_demandMask{0};
HANDLE g_workerThread = nullptr;
DWORD g_workerThreadId = 0;
bool g_stopWorker = false;
std::string g_inFlightScreenshotMod;
std::string g_inFlightStreamMod;
std::string g_inFlightStreamId;
DWORD g_inFlightStreamThreadId = 0;

void ReleaseSlotResources(CaptureSlot& slot) noexcept {
    slot.state = SlotState::Idle;
    slot.list = nullptr;
    slot.readback.Reset();
    slot.fence.Reset();
    slot.device.Reset();
    slot.fenceValue = 0;
    slot.readbackBytes = 0;
    slot.rowPitch = 0;
    slot.width = 0;
    slot.height = 0;
    slot.dxgiFormat = DXGI_FORMAT_UNKNOWN;
}

void ReleaseStreamSlotResources(GpuStreamSlot& slot) noexcept {
    slot.state = SlotState::Idle;
    slot.list = nullptr;
    if (slot.sharedHandle) {
        CloseHandle(slot.sharedHandle);
        slot.sharedHandle = nullptr;
    }
    if (slot.fenceSharedHandle) {
        CloseHandle(slot.fenceSharedHandle);
        slot.fenceSharedHandle = nullptr;
    }
    slot.hasSharedHandles = false;
    slot.texture.Reset();
    slot.fence.Reset();
    slot.device.Reset();
    slot.fenceValue = 0;
    slot.width = 0;
    slot.height = 0;
    slot.dxgiFormat = DXGI_FORMAT_UNKNOWN;
}

// 去除 typeless 家族差异，使硬编与跨 API 共享句柄获得兼容格式
// Normalize typeless formats so hardware encoders and shared handles receive a typed format
DXGI_FORMAT NormalizeStreamFormat(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default:
        return fmt;
    }
}

} // namespace

FrameCaptureService& FrameCaptureService::Instance() {
    static FrameCaptureService instance;
    return instance;
}

void FrameCaptureService::UpdateDemandMaskLocked() {
    std::uint32_t mask = 0;
    for (const auto& req : g_screenshots) {
        mask |= (1u << req.request.source);
    }
    for (const auto& stream : g_streams) {
        mask |= (1u << stream.config.source);
    }
    g_demandMask.store(mask, std::memory_order_release);
}

void FrameCaptureService::EnsureWorkerStartedLocked() {
    if (g_workerThread)
        return;
    g_stopWorker = false;
    g_workerThread = CreateThread(nullptr, 0, &FrameCaptureService::WorkerThreadEntry, this, 0, &g_workerThreadId);
}

bool FrameCaptureService::RequestScreenshot(const char* modId, const CrimsonScreenshotRequest& request) {
    if (!modId || !*modId)
        return false;
    if (request.struct_size < sizeof(CrimsonScreenshotRequest) || !request.on_complete)
        return false;
    if (request.source > CRIMSON_CAPTURE_SOURCE_ALL_UI)
        return false;

    std::lock_guard<std::mutex> lock(g_captureMutex);
    if (g_screenshots.size() >= kMaxPendingScreenshots)
        return false;
    EnsureWorkerStartedLocked();
    if (!g_workerThread)
        return false;
    g_screenshots.push_back({modId, request});
    UpdateDemandMaskLocked();
    g_captureCv.notify_all();
    return true;
}

bool FrameCaptureService::SetFrameStream(const char* modId, const char* streamId,
                                         const CrimsonFrameStreamConfig* config) {
    if (!modId || !*modId || !streamId || !*streamId)
        return false;

    if (!config) {
        std::unique_lock<std::mutex> lock(g_captureMutex);
        const auto prevCount = g_streams.size();
        g_streams.erase(
            std::remove_if(g_streams.begin(), g_streams.end(),
                           [&](const ActiveFrameStream& s) { return s.modId == modId && s.streamId == streamId; }),
            g_streams.end());
        const bool removed = g_streams.size() != prevCount;
        UpdateDemandMaskLocked();
        if (GetCurrentThreadId() != g_inFlightStreamThreadId) {
            g_captureCv.wait(lock, [&] { return g_inFlightStreamMod != modId || g_inFlightStreamId != streamId; });
        }
        return removed;
    }

    if (config->struct_size < sizeof(CrimsonFrameStreamConfig) || !config->on_frame)
        return false;
    if (config->source > CRIMSON_CAPTURE_SOURCE_ALL_UI)
        return false;

    std::unique_lock lock(g_captureMutex);
    for (auto& existing : g_streams) {
        if (existing.modId == modId && existing.streamId == streamId) {
            existing.config = *config;
            existing.generation = ++g_generation;
            existing.lastDeliveredQpc = 0;
            UpdateDemandMaskLocked();
            if (GetCurrentThreadId() != g_inFlightStreamThreadId) {
                g_captureCv.wait(lock,
                                 [&] { return g_inFlightStreamMod != modId || g_inFlightStreamId != streamId; });
            }
            return true;
        }
    }
    g_streams.push_back({modId, streamId, *config, 0, ++g_generation});
    UpdateDemandMaskLocked();
    return true;
}

void FrameCaptureService::CancelForMod(const char* modId) {
    if (!modId || !*modId)
        return;
    std::vector<PendingScreenshot> cancelled;
    {
        std::unique_lock<std::mutex> lock(g_captureMutex);
        g_streams.erase(std::remove_if(g_streams.begin(), g_streams.end(),
                                       [&](const ActiveFrameStream& s) { return s.modId == modId; }),
                        g_streams.end());

        auto it = g_screenshots.begin();
        while (it != g_screenshots.end()) {
            if (it->modId == modId) {
                cancelled.push_back(std::move(*it));
                it = g_screenshots.erase(it);
            } else {
                ++it;
            }
        }
        UpdateDemandMaskLocked();
        const DWORD tid = GetCurrentThreadId();
        if (tid != g_workerThreadId && tid != g_inFlightStreamThreadId) {
            g_captureCv.wait(lock,
                             [&] { return g_inFlightScreenshotMod != modId && g_inFlightStreamMod != modId; });
        }
    }
    for (const auto& item : cancelled) {
        if (item.request.on_complete) {
            item.request.on_complete(CRIMSON_CAPTURE_STATUS_CANCELLED, nullptr, item.request.user_data);
        }
    }
}

void FrameCaptureService::Shutdown() {
    HANDLE thread = nullptr;
    std::vector<PendingScreenshot> cancelled;
    {
        std::lock_guard<std::mutex> lock(g_captureMutex);
        g_stopWorker = true;
        g_streams.clear();
        cancelled.swap(g_screenshots);
        UpdateDemandMaskLocked();
        thread = g_workerThread;
        g_workerThread = nullptr;
        g_workerThreadId = 0;
    }
    g_captureCv.notify_all();
    if (thread) {
        WaitForSingleObject(thread, 3000);
        CloseHandle(thread);
    }
    for (const auto& item : cancelled) {
        if (item.request.on_complete) {
            item.request.on_complete(CRIMSON_CAPTURE_STATUS_CANCELLED, nullptr, item.request.user_data);
        }
    }
    ReleaseGpuResources();
}

void FrameCaptureService::ReleaseGpuResources() {
    std::lock_guard<std::mutex> lock(g_captureMutex);
    for (auto& slot : g_slots) {
        ReleaseSlotResources(slot);
    }
    for (auto& ring : g_streamRings) {
        for (auto& slot : ring) {
            ReleaseStreamSlotResources(slot);
        }
    }
}

bool FrameCaptureService::HasPendingDemand(CrimsonCaptureSource source) const noexcept {
    if (source > CRIMSON_CAPTURE_SOURCE_ALL_UI)
        return false;
    return (g_demandMask.load(std::memory_order_acquire) & (1u << static_cast<std::uint32_t>(source))) != 0;
}

bool FrameCaptureService::RecordCapture(ID3D12Device* device, ID3D12GraphicsCommandList* list,
                                        ID3D12Resource* resource, D3D12_RESOURCE_STATES currentState,
                                        CrimsonCaptureSource source, std::uint32_t hdrMode, float paperWhiteNits,
                                        std::uint64_t frameIndex, std::uint64_t qpcTimestamp) {
    if (!device || !list || !resource || !HasPendingDemand(source))
        return false;
    const D3D12_RESOURCE_DESC desc = resource->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1 || desc.Width == 0 ||
        desc.Height == 0) {
        return false;
    }

    std::lock_guard<std::mutex> lock(g_captureMutex);
    bool wantScreenshot = false;
    bool wantStream = false;
    bool wantSharedHandles = false;
    for (const auto& req : g_screenshots) {
        if (req.request.source == source) {
            wantScreenshot = true;
            break;
        }
    }
    for (const auto& st : g_streams) {
        if (st.config.source == source) {
            wantStream = true;
            if ((st.config.flags & CRIMSON_STREAM_FLAG_SHARED_HANDLE) != 0)
                wantSharedHandles = true;
        }
    }
    if (!wantScreenshot && !wantStream)
        return false;

    bool recordedAny = false;

    // 1. 若存在截图请求，录制异步 Readback 拷贝（保留原始 DXGI 格式，不做格式转换）
    // 1. Record an async readback copy when a screenshot request is pending (keep raw DXGI format without conversion)
    if (wantScreenshot && desc.Format != DXGI_FORMAT_UNKNOWN) {
        bool alreadyRecorded = false;
        for (const auto& slot : g_slots) {
            if (slot.state != SlotState::Idle && slot.list == list && slot.source == source) {
                alreadyRecorded = true;
                break;
            }
        }
        if (!alreadyRecorded) {
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
            UINT64 totalBytes = 0;
            device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &totalBytes);
            CaptureSlot* targetSlot = nullptr;
            for (auto& slot : g_slots) {
                if (slot.state == SlotState::Idle) {
                    targetSlot = &slot;
                    break;
                }
            }
            if (targetSlot && totalBytes > 0 && footprint.Footprint.RowPitch > 0) {
                if (targetSlot->device.Get() != device) {
                    ReleaseSlotResources(*targetSlot);
                    if (SUCCEEDED(
                            device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&targetSlot->fence)))) {
                        targetSlot->device = device;
                    }
                }
                if (targetSlot->fence && (!targetSlot->readback || targetSlot->readbackBytes < totalBytes)) {
                    targetSlot->readback.Reset();
                    D3D12_HEAP_PROPERTIES readHeap{};
                    readHeap.Type = D3D12_HEAP_TYPE_READBACK;
                    D3D12_RESOURCE_DESC bufDesc{};
                    bufDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
                    bufDesc.Width = totalBytes;
                    bufDesc.Height = 1;
                    bufDesc.DepthOrArraySize = 1;
                    bufDesc.MipLevels = 1;
                    bufDesc.SampleDesc.Count = 1;
                    bufDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                    if (SUCCEEDED(device->CreateCommittedResource(&readHeap, D3D12_HEAP_FLAG_NONE, &bufDesc,
                                                                  D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                                  IID_PPV_ARGS(&targetSlot->readback))) &&
                        targetSlot->readback) {
                        targetSlot->readbackBytes = totalBytes;
                    }
                }
                if (targetSlot->fence && targetSlot->readback) {
                    if (currentState != D3D12_RESOURCE_STATE_COPY_SOURCE) {
                        D3D12_RESOURCE_BARRIER toCopy{};
                        toCopy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        toCopy.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, currentState,
                                             D3D12_RESOURCE_STATE_COPY_SOURCE};
                        list->ResourceBarrier(1, &toCopy);
                    }
                    D3D12_TEXTURE_COPY_LOCATION srcLoc{};
                    srcLoc.pResource = resource;
                    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                    D3D12_TEXTURE_COPY_LOCATION dstLoc{};
                    dstLoc.pResource = targetSlot->readback.Get();
                    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                    dstLoc.PlacedFootprint = footprint;
                    list->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
                    if (currentState != D3D12_RESOURCE_STATE_COPY_SOURCE) {
                        D3D12_RESOURCE_BARRIER restore{};
                        restore.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        restore.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                              D3D12_RESOURCE_STATE_COPY_SOURCE, currentState};
                        list->ResourceBarrier(1, &restore);
                    }
                    targetSlot->state = SlotState::Recorded;
                    targetSlot->list = list;
                    targetSlot->rowPitch = footprint.Footprint.RowPitch;
                    targetSlot->width = static_cast<UINT>(desc.Width);
                    targetSlot->height = desc.Height;
                    targetSlot->dxgiFormat = desc.Format;
                    targetSlot->source = source;
                    targetSlot->hdrMode = hdrMode;
                    targetSlot->paperWhiteNits = paperWhiteNits;
                    targetSlot->frameIndex = frameIndex;
                    targetSlot->timestampQpc = qpcTimestamp;
                    recordedAny = true;
                }
            }
        }
    }

    // 2. 若存在 GPU-only 帧流，录制显存内 DEFAULT 堆纹理拷贝并保持在 COMMON 状态（供硬编/共享访问）
    // 2. Record a VRAM-only DEFAULT heap texture copy for GPU-only streams and leave it in COMMON (ready for video encode / shared access)
    if (wantStream) {
        const std::size_t ringIdx = static_cast<std::size_t>(source);
        auto& ring = g_streamRings[ringIdx];
        bool alreadyRecorded = false;
        for (const auto& slot : ring) {
            if (slot.state == SlotState::Recorded && slot.list == list) {
                alreadyRecorded = true;
                break;
            }
        }
        if (!alreadyRecorded) {
            const DXGI_FORMAT streamFmt = NormalizeStreamFormat(desc.Format);
            // 录制、回调和已有拷贝均占用槽位。忙时丢帧，绝不等待游戏队列。
            // Recording, delivery and unfinished copies reserve slots. Drop a frame without stalling the game queue.
            GpuStreamSlot* available = nullptr;
            for (std::size_t i = 0; i < ring.size(); ++i) {
                auto& candidate = ring[g_streamCursors[ringIdx]++ % ring.size()];
                if (candidate.state != SlotState::Idle)
                    continue;
                if (candidate.fence && candidate.fenceValue) {
                    const auto done = candidate.fence->GetCompletedValue();
                    if (done == UINT64_MAX || done < candidate.fenceValue)
                        continue;
                }
                available = &candidate;
                break;
            }
            if (!available)
                return recordedAny;
            auto& slot = *available;
            const bool needRebuild = (slot.device.Get() != device) || !slot.texture || !slot.fence ||
                                     slot.width != static_cast<UINT>(desc.Width) || slot.height != desc.Height ||
                                     slot.dxgiFormat != streamFmt || (wantSharedHandles && !slot.hasSharedHandles);
            if (needRebuild) {
                ReleaseStreamSlotResources(slot);
                const D3D12_FENCE_FLAGS fenceFlags =
                    wantSharedHandles ? D3D12_FENCE_FLAG_SHARED : D3D12_FENCE_FLAG_NONE;
                if (SUCCEEDED(device->CreateFence(0, fenceFlags, IID_PPV_ARGS(&slot.fence))) && slot.fence) {
                    D3D12_HEAP_PROPERTIES defHeap{};
                    defHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
                    D3D12_RESOURCE_DESC texDesc{};
                    texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
                    texDesc.Width = desc.Width;
                    texDesc.Height = desc.Height;
                    texDesc.DepthOrArraySize = 1;
                    texDesc.MipLevels = 1;
                    texDesc.Format = streamFmt;
                    texDesc.SampleDesc.Count = 1;
                    texDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
                    texDesc.Flags = wantSharedHandles ? D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS
                                                      : D3D12_RESOURCE_FLAG_NONE;
                    const D3D12_HEAP_FLAGS heapFlags =
                        wantSharedHandles ? D3D12_HEAP_FLAG_SHARED : D3D12_HEAP_FLAG_NONE;
                    if (SUCCEEDED(device->CreateCommittedResource(&defHeap, heapFlags, &texDesc,
                                                                  D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                                  IID_PPV_ARGS(&slot.texture))) &&
                        slot.texture) {
                        slot.device = device;
                        slot.width = static_cast<UINT>(desc.Width);
                        slot.height = desc.Height;
                        slot.dxgiFormat = streamFmt;
                        if (wantSharedHandles) {
                            const bool okTex = SUCCEEDED(device->CreateSharedHandle(
                                slot.texture.Get(), nullptr, GENERIC_ALL, nullptr, &slot.sharedHandle));
                            const bool okFence = SUCCEEDED(device->CreateSharedHandle(
                                slot.fence.Get(), nullptr, GENERIC_ALL, nullptr, &slot.fenceSharedHandle));
                            if (okTex && okFence) {
                                slot.hasSharedHandles = true;
                            } else {
                                if (slot.sharedHandle) {
                                    CloseHandle(slot.sharedHandle);
                                    slot.sharedHandle = nullptr;
                                }
                                if (slot.fenceSharedHandle) {
                                    CloseHandle(slot.fenceSharedHandle);
                                    slot.fenceSharedHandle = nullptr;
                                }
                            }
                        }
                    } else {
                        ReleaseStreamSlotResources(slot);
                    }
                }
            }
            if (slot.texture && slot.fence) {
                std::array<D3D12_RESOURCE_BARRIER, 2> pre{};
                UINT preCount = 0;
                if (currentState != D3D12_RESOURCE_STATE_COPY_SOURCE) {
                    pre[preCount].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    pre[preCount].Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, currentState,
                                                D3D12_RESOURCE_STATE_COPY_SOURCE};
                    ++preCount;
                }
                pre[preCount].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                pre[preCount].Transition = {slot.texture.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                            D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST};
                ++preCount;
                list->ResourceBarrier(preCount, pre.data());

                D3D12_TEXTURE_COPY_LOCATION srcLoc{};
                srcLoc.pResource = resource;
                srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                D3D12_TEXTURE_COPY_LOCATION dstLoc{};
                dstLoc.pResource = slot.texture.Get();
                dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                list->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

                std::array<D3D12_RESOURCE_BARRIER, 2> post{};
                UINT postCount = 0;
                post[postCount].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                post[postCount].Transition = {slot.texture.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                              D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON};
                ++postCount;
                if (currentState != D3D12_RESOURCE_STATE_COPY_SOURCE) {
                    post[postCount].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    post[postCount].Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                                  D3D12_RESOURCE_STATE_COPY_SOURCE, currentState};
                    ++postCount;
                }
                list->ResourceBarrier(postCount, post.data());

                slot.state = SlotState::Recorded;
                slot.list = list;
                slot.source = source;
                slot.hdrMode = hdrMode;
                slot.paperWhiteNits = paperWhiteNits;
                slot.frameIndex = frameIndex;
                slot.timestampQpc = qpcTimestamp;
                recordedAny = true;
            }
        }
    }

    return recordedAny;
}

void FrameCaptureService::OnListExecuted(ID3D12CommandList* list, ID3D12CommandQueue* queue) {
    if (!list || !queue)
        return;

    struct StreamDelivery {
        ActiveFrameStream stream;
        CrimsonGpuFrame frame{};
        Microsoft::WRL::ComPtr<ID3D12Device> keepDevice;
        Microsoft::WRL::ComPtr<ID3D12Resource> keepResource;
        Microsoft::WRL::ComPtr<ID3D12Fence> keepFence;
    };
    std::vector<StreamDelivery> deliveries;
    bool wokeWorker = false;

    LARGE_INTEGER qpcFreq{};
    QueryPerformanceFrequency(&qpcFreq);
    const double freq = qpcFreq.QuadPart > 0 ? static_cast<double>(qpcFreq.QuadPart) : 10000000.0;

    {
        std::lock_guard<std::mutex> lock(g_captureMutex);
        for (auto& slot : g_slots) {
            if (slot.state == SlotState::Recorded && slot.list == list) {
                if (slot.fence && SUCCEEDED(queue->Signal(slot.fence.Get(), ++slot.fenceValue))) {
                    slot.state = SlotState::PendingGpu;
                    slot.list = nullptr;
                    wokeWorker = true;
                } else {
                    slot.state = SlotState::Idle;
                    slot.list = nullptr;
                }
            }
        }

        for (auto& ring : g_streamRings) {
            for (auto& slot : ring) {
                if (slot.state != SlotState::Recorded || slot.list != list)
                    continue;
                slot.list = nullptr;
                if (!slot.fence || !slot.texture || FAILED(queue->Signal(slot.fence.Get(), ++slot.fenceValue))) {
                    slot.state = SlotState::Idle;
                    continue;
                }
                const auto firstDelivery = deliveries.size();
                for (auto& st : g_streams) {
                    if (st.config.source != slot.source || !st.config.on_frame)
                        continue;
                    if (st.config.max_fps > 0 && st.lastDeliveredQpc != 0) {
                        const double elapsed = static_cast<double>(slot.timestampQpc - st.lastDeliveredQpc) / freq;
                        if (elapsed + 1e-4 < (1.0 / static_cast<double>(st.config.max_fps)))
                            continue;
                    }
                    st.lastDeliveredQpc = slot.timestampQpc;
                    StreamDelivery item{};
                    item.stream = st;
                    item.keepDevice = slot.device;
                    item.keepResource = slot.texture;
                    item.keepFence = slot.fence;
                    item.frame.struct_size = sizeof(CrimsonGpuFrame);
                    item.frame.source = slot.source;
                    item.frame.dxgi_format = static_cast<uint32_t>(slot.dxgiFormat);
                    item.frame.width = slot.width;
                    item.frame.height = slot.height;
                    item.frame.hdr_mode = slot.hdrMode;
                    item.frame.paper_white_nits = slot.paperWhiteNits;
                    item.frame.frame_index = slot.frameIndex;
                    item.frame.timestamp_qpc = slot.timestampQpc;
                    item.frame.d3d12_device = slot.device.Get();
                    item.frame.d3d12_command_queue = queue;
                    item.frame.d3d12_resource = slot.texture.Get();
                    item.frame.d3d12_fence = slot.fence.Get();
                    item.frame.fence_value = slot.fenceValue;
                    item.frame.shared_handle =
                        (st.config.flags & CRIMSON_STREAM_FLAG_SHARED_HANDLE) ? slot.sharedHandle : nullptr;
                    item.frame.fence_shared_handle =
                        (st.config.flags & CRIMSON_STREAM_FLAG_SHARED_HANDLE) ? slot.fenceSharedHandle : nullptr;
                    deliveries.push_back(std::move(item));
                }
                slot.state = deliveries.size() == firstDelivery ? SlotState::Idle : SlotState::PendingGpu;
            }
        }
    }

    if (wokeWorker)
        g_captureCv.notify_all();

    for (const auto& d : deliveries) {
        {
            std::lock_guard<std::mutex> lock(g_captureMutex);
            const bool stillActive =
                std::any_of(g_streams.begin(), g_streams.end(),
                            [&](const ActiveFrameStream& cur) { return cur.generation == d.stream.generation; });
            // 不让重入或并发队列覆盖正在注销的回调身份，繁忙时丢帧。
            // Drop frames on reentry or concurrent queues to preserve the callback identity during teardown.
            if (!stillActive || g_inFlightStreamThreadId)
                continue;
            g_inFlightStreamMod = d.stream.modId;
            g_inFlightStreamId = d.stream.streamId;
            g_inFlightStreamThreadId = GetCurrentThreadId();
        }
        d.stream.config.on_frame(&d.frame, d.stream.config.user_data);
        {
            std::lock_guard<std::mutex> lock(g_captureMutex);
            g_inFlightStreamMod.clear();
            g_inFlightStreamId.clear();
            g_inFlightStreamThreadId = 0;
            g_captureCv.notify_all();
        }
    }
    if (!deliveries.empty()) {
        std::lock_guard lock(g_captureMutex);
        for (const auto& d : deliveries) {
            for (auto& slot : g_streamRings[d.frame.source]) {
                if (slot.state == SlotState::PendingGpu && slot.fence.Get() == d.keepFence.Get() &&
                    slot.fenceValue == d.frame.fence_value)
                    slot.state = SlotState::Idle;
            }
        }
    }
}

void FrameCaptureService::OnListReset(ID3D12CommandList* list) {
    if (!list)
        return;
    std::lock_guard<std::mutex> lock(g_captureMutex);
    for (auto& slot : g_slots) {
        if (slot.state == SlotState::Recorded && slot.list == list) {
            slot.state = SlotState::Idle;
            slot.list = nullptr;
        }
    }
    for (auto& ring : g_streamRings) {
        for (auto& slot : ring) {
            if (slot.state == SlotState::Recorded && slot.list == list) {
                slot.state = SlotState::Idle;
                slot.list = nullptr;
            }
        }
    }
}

DWORD WINAPI FrameCaptureService::WorkerThreadEntry(LPVOID param) {
    if (auto* self = static_cast<FrameCaptureService*>(param)) {
        self->WorkerLoop();
    }
    return 0;
}

void FrameCaptureService::WorkerLoop() {
    for (;;) {
        std::size_t pendingIndex = kCaptureSlots;
        Microsoft::WRL::ComPtr<ID3D12Fence> fence;
        UINT64 fenceValue = 0;
        {
            std::unique_lock<std::mutex> lock(g_captureMutex);
            g_captureCv.wait(lock, [&] {
                if (g_stopWorker)
                    return true;
                for (const auto& s : g_slots) {
                    if (s.state == SlotState::PendingGpu)
                        return true;
                }
                return false;
            });
            if (g_stopWorker)
                break;
            for (std::size_t i = 0; i < kCaptureSlots; ++i) {
                if (g_slots[i].state == SlotState::PendingGpu) {
                    pendingIndex = i;
                    fence = g_slots[i].fence;
                    fenceValue = g_slots[i].fenceValue;
                    break;
                }
            }
        }
        if (pendingIndex >= kCaptureSlots || !fence)
            continue;

        if (fence->GetCompletedValue() < fenceValue) {
            fence->SetEventOnCompletion(fenceValue, nullptr);
        }

        CrimsonCaptureSource source = CRIMSON_CAPTURE_SOURCE_ALL_UI;
        DXGI_FORMAT dxgiFormat = DXGI_FORMAT_UNKNOWN;
        UINT srcW = 0, srcH = 0, rowPitch = 0;
        std::uint32_t hdrMode = 0;
        float paperWhiteNits = 200.0f;
        std::uint64_t frameIndex = 0, timestampQpc = 0;
        std::vector<std::uint8_t> rawPixels;
        bool mappedOk = false;

        {
            std::lock_guard<std::mutex> lock(g_captureMutex);
            auto& slot = g_slots[pendingIndex];
            if (slot.state == SlotState::PendingGpu && slot.readback) {
                source = slot.source;
                dxgiFormat = slot.dxgiFormat;
                srcW = slot.width;
                srcH = slot.height;
                rowPitch = slot.rowPitch;
                hdrMode = slot.hdrMode;
                paperWhiteNits = slot.paperWhiteNits;
                frameIndex = slot.frameIndex;
                timestampQpc = slot.timestampQpc;
                void* mapped = nullptr;
                const std::size_t totalBytes = static_cast<std::size_t>(rowPitch) * srcH;
                const D3D12_RANGE range{0, totalBytes};
                if (SUCCEEDED(slot.readback->Map(0, &range, &mapped)) && mapped && totalBytes > 0) {
                    rawPixels.resize(totalBytes);
                    std::memcpy(rawPixels.data(), mapped, totalBytes);
                    const D3D12_RANGE emptyRange{0, 0};
                    slot.readback->Unmap(0, &emptyRange);
                    mappedOk = true;
                }
                slot.state = SlotState::Idle;
            }
        }

        std::vector<PendingScreenshot> dueScreenshots;
        {
            std::lock_guard<std::mutex> lock(g_captureMutex);
            auto it = g_screenshots.begin();
            while (it != g_screenshots.end()) {
                if (it->request.source == source) {
                    dueScreenshots.push_back(std::move(*it));
                    it = g_screenshots.erase(it);
                } else {
                    ++it;
                }
            }
            UpdateDemandMaskLocked();
        }

        CrimsonCapturedFrame frame{};
        if (mappedOk && !rawPixels.empty()) {
            frame.struct_size = sizeof(CrimsonCapturedFrame);
            frame.source = source;
            frame.dxgi_format = static_cast<uint32_t>(dxgiFormat);
            frame.width = srcW;
            frame.height = srcH;
            frame.stride = rowPitch;
            frame.byte_count = static_cast<uint32_t>(rawPixels.size());
            frame.hdr_mode = hdrMode;
            frame.paper_white_nits = paperWhiteNits;
            frame.frame_index = frameIndex;
            frame.timestamp_qpc = timestampQpc;
            frame.pixels = rawPixels.data();
        }

        for (const auto& item : dueScreenshots) {
            {
                std::lock_guard<std::mutex> lock(g_captureMutex);
                g_inFlightScreenshotMod = item.modId;
            }
            if (mappedOk && !rawPixels.empty()) {
                item.request.on_complete(CRIMSON_CAPTURE_STATUS_OK, &frame, item.request.user_data);
            } else {
                item.request.on_complete(CRIMSON_CAPTURE_STATUS_FAILED, nullptr, item.request.user_data);
            }
            {
                std::lock_guard<std::mutex> lock(g_captureMutex);
                g_inFlightScreenshotMod.clear();
                g_captureCv.notify_all();
            }
        }
    }
}

} // namespace cmm::hook
