#pragma once

#include "crimson_mod_menu_api.h"

#include <d3d12.h>
#include <windows.h>

#include <cstdint>
#include <memory>
#include <wrl/client.h>

// 本文件：异步截图（CPU 回读队列）与 GPU-only 帧流服务（显存内环形纹理 + Fence + 可选 NT 共享句柄）
// This file: asynchronous screenshot (CPU readback queue) and GPU-only frame-stream service (VRAM ring textures + fence + optional NT shared handles).

namespace cmm::hook {
struct StreamPreview {
    Microsoft::WRL::ComPtr<ID3D12Resource> texture;
    Microsoft::WRL::ComPtr<ID3D12Fence> release;
    uint64_t value = 0;
    ~StreamPreview() {
        if (release)
            release->Signal(value);
    }
};

class FrameCaptureService {
  public:
    // 单例访问器
    // Singleton accessor
    static FrameCaptureService& Instance();

    // 提交一次异步截图请求（参数无效或队列已满时返回 false）
    // Queue a one-shot asynchronous screenshot request (returns false on invalid arguments or full queue)
    bool RequestScreenshot(const char* modId, const CrimsonScreenshotRequest& request);

    // 注册、更新或停止命名 GPU-only 帧流（config 为 nullptr 时停止并排空回调）
    // Register, update, or stop a named GPU-only frame stream (pass nullptr config to stop and drain callbacks)
    bool SetFrameStream(const char* modId, const char* streamId, const CrimsonFrameStreamConfig* config);

    // 模组注销时取消其全部待处理截图与帧流，并等待在途回调退出
    // Cancel all pending screenshots and streams for an unregistering mod and wait for in-flight callbacks to finish
    void CancelForMod(const char* modId);

    // 宿主停止时关闭工作线程并释放全部 GPU/CPU 资源
    // Shut down the worker thread and release all GPU and CPU resources on host stop
    void Shutdown();

    // 无锁检查当前是否存在指定捕获源的活跃请求（用于渲染热路径快速跳过）
    // Lock-free check for whether any active request needs the given capture source (fast skip on render hot path)
    bool HasPendingDemand(CrimsonCaptureSource source) const noexcept;

    // 在游戏命令列表上录制一次非阻塞 GPU 拷贝（截图进 Readback 槽，帧流进显存 DEFAULT 纹理）；成功返回 true
    // Record a non-blocking GPU copy on the game command list (readback slot for screenshots, VRAM DEFAULT texture for streams); returns true on success
    bool RecordCapture(ID3D12Device* device, ID3D12GraphicsCommandList* list, ID3D12Resource* resource,
                       D3D12_RESOURCE_STATES currentState, CrimsonCaptureSource source, std::uint32_t hdrMode,
                       float paperWhiteNits, std::uint64_t frameIndex, std::uint64_t qpcTimestamp);

    // 命令列表已提交到队列后打上 Fence，唤醒截图回读线程并交付 GPU-only 帧流回调
    // Signal fences after command list submission, wake screenshot readback thread, and deliver GPU-only stream callbacks
    void OnListExecuted(ID3D12CommandList* list, ID3D12CommandQueue* queue);

    // 命令列表在未执行前被 Reset 时回收其已录制但未提交的槽位
    // Reclaim any recorded-but-unsubmitted slots when a command list is Reset before execution
    void OnListReset(ID3D12CommandList* list);

    // 释放所有已分配的 D3D12 捕获与帧流资源（例如设备重置或停止时）
    // Release all allocated D3D12 capture and stream resources (for example on device reset or shutdown)
    void ReleaseGpuResources();

  private:
    FrameCaptureService() = default;
    ~FrameCaptureService() {
        Shutdown();
    }
    FrameCaptureService(const FrameCaptureService&) = delete;
    FrameCaptureService& operator=(const FrameCaptureService&) = delete;

    void EnsureWorkerStartedLocked();
    void UpdateDemandMaskLocked();
    static DWORD WINAPI WorkerThreadEntry(LPVOID param);
    void WorkerLoop();
};

} // namespace cmm::hook
