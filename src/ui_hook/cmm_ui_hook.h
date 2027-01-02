#pragma once

#include "overlay/hook/cmm_function_hooks.h"

#include <bit>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <span>

namespace cmm::hook::native_ui {

// 仅在 Close 回调期间将记录的地址与存活资源地址比对
// Only compare the recorded addresses with live resources during the Close callback.
struct Handoff {
    ID3D12Resource* releases[8]{};
    unsigned cursor{};
    ID3D12Resource* source{};

    void Forget(ID3D12Resource* resource) noexcept {
        if (!cursor) return;
        for (auto& item : releases) if (!resource || item == resource) item = nullptr;
    }
    void Transition(ID3D12Resource* resource, bool terminal) noexcept {
        Forget(resource);
        if (resource && terminal) releases[cursor++ % 8] = resource;
    }
    bool Released(ID3D12Resource* resource) const noexcept {
        if (resource) for (auto* item : releases) if (item == resource) return true;
        return false;
    }
};

// 资源只在当前列表关闭前借用。优先取仍可绘制的目标，同类按本列表最后一次写入倒序选择。
// Borrow resources only until this list closes. Prefer live render targets, then the latest write on this list.
struct Candidate {
    ID3D12Resource* color;
    std::uint64_t scope;
    D3D12_RESOURCE_STATES state;
    const Handoff* handoff = nullptr;

    bool operator<(const Candidate& other) const noexcept {
        const bool live = state == D3D12_RESOURCE_STATE_RENDER_TARGET;
        const bool otherLive = other.state == D3D12_RESOURCE_STATE_RENDER_TARGET;
        return live != otherLive ? live : scope > other.scope;
    }
    ID3D12Resource* Acquire() const noexcept;
};

using Submit = void (*)(ID3D12GraphicsCommandList*, std::span<const Candidate>) noexcept;
using BeforeExecute = void (*)(ID3D12CommandList*, ID3D12CommandQueue*) noexcept;
using Finish = void (*)(ID3D12CommandList*, ID3D12CommandQueue*) noexcept;

// 每位对应一个游戏 UI 颜色附件。最后一次完整转换决定插入后的恢复状态。
// Each bit represents one game UI color. Restore the state of the last complete transition.
struct Pass {
    UINT touched = 0;
    UINT finished = 0;
    D3D12_RESOURCE_STATES states[16]{};
    UINT written = 0;
    UINT invalid = 0;
    UINT discarded = 0;

    void Barrier(UINT bit, const D3D12_RESOURCE_BARRIER& barrier) noexcept {
        // 再次绑定、别名或分段转换后，先前的界面绘制不再授权写入。
        // A rebind, alias or split transition invalidates the preceding UI write.
        if (barrier.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION ||
            barrier.Flags != D3D12_RESOURCE_BARRIER_FLAG_NONE ||
            barrier.Transition.StateBefore != D3D12_RESOURCE_STATE_RENDER_TARGET ||
            (touched & bit && !(written & bit))) {
            discarded |= bit;
            written &= ~bit;
        }
        touched |= bit;
        finished &= ~bit;
        invalid |= bit;
        if (barrier.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION ||
            barrier.Flags != D3D12_RESOURCE_BARRIER_FLAG_NONE) return;
        const auto& t = barrier.Transition;
        if (t.StateBefore != D3D12_RESOURCE_STATE_RENDER_TARGET ||
            (t.Subresource != 0 && t.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)) return;
        if ((unsigned(t.StateAfter) & ~unsigned(D3D12_RESOURCE_STATE_GENERIC_READ)) != 0) return;
        states[std::countr_zero(bit)] = t.StateAfter;
        finished |= bit;
        invalid &= ~bit;
    }
    void Append(const Pass& next) noexcept {
        finished = (finished & ~next.touched) | next.finished;
        for (UINT bits = next.finished; bits; bits &= bits - 1) {
            const auto i = std::countr_zero(bits);
            states[i] = next.states[i];
        }
        written = (written & ~next.discarded) | next.written;
        discarded |= next.discarded;
        invalid = (invalid & ~next.touched) | next.invalid;
        touched |= next.touched;
    }
    D3D12_RESOURCE_STATES State() const noexcept {
        return Unique() ? states[std::countr_zero(finished)] : D3D12_RESOURCE_STATE_COMMON;
    }
    bool Unique() const noexcept { return finished && !(finished & (finished - 1)); }
};

// 原生 UI 诊断周期日志的输出间隔；与 diag_window 的 60 秒周期保持一致，避免每 10 秒刷屏
// Report interval for the periodic native UI diagnostic logs; aligned with the 60 second diag_window period to avoid log spam
inline constexpr ULONGLONG kReportIntervalMs = 60000;

void Start(bool enabled, Submit submit, Finish finish, BeforeExecute beforeExecute = nullptr) noexcept;
void Install(ID3D12CommandQueue* queue) noexcept;
void ResetTargets() noexcept;
void Tag(unsigned type, ID3D12Resource* resource) noexcept;
void AppendHooks(std::vector<FunctionHook*>& hooks);
void Stop() noexcept;
bool Active() noexcept;
void PollDiagnostics() noexcept;
unsigned ObserveTag(ID3D12CommandList* list, ID3D12Resource* resource) noexcept;

#ifdef CMM_UNIT_TESTS
bool TestRecorderRewind() noexcept;
void StartFixture(void* renderer, void* playback, Submit submit, Finish finish) noexcept;
#endif

}
