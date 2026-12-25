#include "cmm_dcomp_render_target.h"

#include <mutex>

// 本文件实现 Crimson Route surface 绘制期的 CMM gfx 绘制目标发布。
// This file implements CMM gfx drawing-target publication during Crimson Route surface drawing.
namespace cmm::cr_output {
namespace {

// 发布与读取共用同一把锁，保证 target、hostWindow、generation 是同一代的完整快照，不出现三次独立原子存取的撕裂读。
// Publication and reads share one lock so target, hostWindow and generation always form a complete same-generation snapshot,
// instead of three independent atomic loads that can tear across generations.
std::mutex g_targetMutex;

// 目标槽位只在持锁时读写；列表入口读取已发布的完整快照。
// The target slot is only read and written under the lock; the list entry reads a published complete snapshot.
struct TargetSlot {
    // 当前 gfx 绘制目标。
    // The current gfx drawing target.
    gfx::Surface* target = nullptr;
    // 当前透明宿主窗口。
    // The current transparent host window.
    HWND hostWindow = nullptr;
    // 当前图形设备代次。
    // The current graphics-device generation.
    std::uint64_t generation = 0;
    // 发布线程 ID：目标指针只借给发布线程，跨线程读取无法保证绘制窗口仍然有效。
    // Publishing thread ID: the target pointer is lent only to the publishing thread, because a cross-thread read cannot
    // guarantee the draw window is still open.
    DWORD threadId = 0;
};

TargetSlot g_targetSlot;

} // namespace

bool GetDcompTargetEntry(DcompTargetEntry* entry) noexcept {
    if (!entry) return false;
    std::lock_guard lock(g_targetMutex);
    // 目标指针只在发布线程的绘制窗口内借用；其他线程拿到的只是失效指针，直接拒绝读取。
    // The target pointer is borrowed only within the publishing thread's draw window; other threads would only obtain a
    // dangling pointer, so the read is refused.
    if (g_targetSlot.target && g_targetSlot.threadId != GetCurrentThreadId()) return false;
    entry->target = g_targetSlot.target;
    entry->hostWindow = g_targetSlot.hostWindow;
    entry->generation = g_targetSlot.generation;
    return entry->target != nullptr;
}

void PublishDcompTarget(gfx::Surface* target, HWND hostWindow, std::uint64_t generation) noexcept {
    std::lock_guard lock(g_targetMutex);
    g_targetSlot.target = target;
    g_targetSlot.hostWindow = hostWindow;
    g_targetSlot.generation = generation;
    g_targetSlot.threadId = GetCurrentThreadId();
}

void ClearDcompTarget() noexcept {
    std::lock_guard lock(g_targetMutex);
    g_targetSlot.target = nullptr;
    g_targetSlot.hostWindow = nullptr;
    g_targetSlot.generation = 0;
    g_targetSlot.threadId = 0;
}

} // namespace cmm::cr_output
