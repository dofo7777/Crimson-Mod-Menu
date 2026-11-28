#pragma once

// 本文件：XInput 内联 Hook 的逐模块跳板表、在途调用计数，以及未连接手柄槽的降频轮询门
// This file: per-module trampoline table and in-flight call counting for the inline XInput hooks, plus the poll gate for disconnected pad slots

#include <windows.h>
#include <xinput.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>

namespace cmm {

using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

// 每个被 Hook 的 xinput 模块占一个槽，Detour 只调用自己模块的跳板；跳板指针在锁内取出并计入在途调用，在锁外调用。
// Each hooked xinput module owns one slot and its detour calls only that module's trampoline; the pointer is taken and
// counted as in flight under the lock, then called outside it.
class XInputTrampolineTable {
public:
    static constexpr std::size_t kSlots = 4;

    // 发布某槽的原函数跳板（空指针表示该模块没有这个导出）
    // Publish a slot's original-function trampolines (null means the module lacks that export)
    void Publish(std::size_t slot, XInputGetStateFn state, XInputGetStateFn stateEx) {
        if (slot >= kSlots) return;
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state[slot] = state;
        m_stateEx[slot] = stateEx;
    }

    // 撤下全部跳板；之后新调用不会再取到它们，已取到的调用仍计入在途计数
    // Withdraw every trampoline; later calls can no longer obtain them, calls that already did stay counted as in flight
    void ClearAll() {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_state = {};
        m_stateEx = {};
    }

    // 调用指定槽的跳板；该槽无跳板时返回 false，不写 result
    // Call the given slot's trampoline; returns false without touching result when the slot has none
    bool CallSlot(std::size_t slot, bool ex, DWORD userIndex, XINPUT_STATE* state, DWORD* result) {
        XInputGetStateFn fn = nullptr;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (slot < kSlots) fn = ex ? m_stateEx[slot] : m_state[slot];
            if (fn) m_inFlight.fetch_add(1, std::memory_order_acq_rel);
        }
        return Invoke(fn, userIndex, state, result);
    }

    // 按槽顺序调用第一个可用的 XInputGetState 跳板（菜单自身读取真实手柄状态）
    // Call the first available XInputGetState trampoline in slot order (the menu reads the real pad state)
    bool CallFirstState(DWORD userIndex, XINPUT_STATE* state, DWORD* result) {
        XInputGetStateFn fn = nullptr;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            for (XInputGetStateFn candidate : m_state) {
                if (candidate) { fn = candidate; break; }
            }
            if (fn) m_inFlight.fetch_add(1, std::memory_order_acq_rel);
        }
        return Invoke(fn, userIndex, state, result);
    }

    std::uint32_t InFlightCalls() const noexcept { return m_inFlight.load(std::memory_order_acquire); }

    // 等待在途跳板调用排空；连续 3 次读到 0 才算稳定，超时返回 false
    // Wait for in-flight trampoline calls to drain; 3 consecutive zero reads count as stable, returns false on timeout
    bool WaitForCallsToDrain(DWORD timeoutMilliseconds) const {
        const ULONGLONG start = GetTickCount64();
        unsigned stableZeroSamples = 0;
        for (;;) {
            if (m_inFlight.load(std::memory_order_acquire) == 0) {
                if (++stableZeroSamples >= 3) return true;
            } else {
                stableZeroSamples = 0;
            }
            if (GetTickCount64() - start >= timeoutMilliseconds) return false;
            Sleep(1);
        }
    }

private:
    bool Invoke(XInputGetStateFn fn, DWORD userIndex, XINPUT_STATE* state, DWORD* result) {
        if (!fn) return false;
        const DWORD value = fn(userIndex, state);
        m_inFlight.fetch_sub(1, std::memory_order_acq_rel);
        if (result) *result = value;
        return true;
    }

    std::mutex m_mutex;
    std::array<XInputGetStateFn, kSlots> m_state{};
    std::array<XInputGetStateFn, kSlots> m_stateEx{};
    std::atomic<std::uint32_t> m_inFlight{0};
};

// 未连接的手柄槽每秒只重试一次（XInput 常规做法）；对空槽调用 XInputGetState 很慢，每帧轮询会拖慢渲染线程。
// Disconnected pad slots are retried once per second (common XInput practice); XInputGetState on an empty slot is slow,
// and polling it every frame stalls the render thread.
class XInputDisconnectedPollGate {
public:
    static constexpr DWORD kUsers = 4;
    static constexpr ULONGLONG kRetryMilliseconds = 1000;

    bool ShouldPoll(DWORD userIndex, ULONGLONG now) const noexcept {
        if (userIndex >= kUsers) return true;
        const ULONGLONG since = m_disconnectedAt[userIndex].load(std::memory_order_acquire);
        return since == 0 || now - since >= kRetryMilliseconds;
    }

    void Record(DWORD userIndex, DWORD result, ULONGLONG now) noexcept {
        if (userIndex >= kUsers) return;
        m_disconnectedAt[userIndex].store(result == ERROR_DEVICE_NOT_CONNECTED ? (now ? now : 1) : 0,
                                          std::memory_order_release);
    }

private:
    std::array<std::atomic<ULONGLONG>, kUsers> m_disconnectedAt{};
};

} // namespace cmm
