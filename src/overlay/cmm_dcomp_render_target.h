#pragma once

#include "rendering/cmm_gfx.h"
#include <windows.h>

#include <cstdint>

// 本文件声明 Crimson Route 合成 surface 上的 CMM gfx 绘制目标记录。
// This file declares the CMM gfx drawing-target record for a Crimson Route composition surface.
namespace cmm::cr_output {

// 列表条目记录 DComp 绘制对象与设备代次；接口指针只在绘制窗口内借用。
// A list entry records the DComp draw object and device generation; interface pointers are borrowed only during the draw window.
struct DcompTargetEntry {
    // 临时借用的 gfx 绘制目标（gfx::Surface 记录实例，不再是 Direct2D 渲染目标）。
    // The temporarily borrowed gfx drawing target (gfx::Surface records instances instead of a Direct2D render target).
    gfx::Surface* target = nullptr;
    // 透明宿主窗口。
    // The transparent host window.
    HWND hostWindow = nullptr;
    // 目标所属的图形设备代次。
    // The graphics-device generation that owns the target.
    std::uint64_t generation = 0;
};

// 返回 CMM 列表入口使用的渲染目标信息；快照在锁内完整读取，且目标指针只借给发布线程（跨线程读取返回 false）。
// Return the render-target information used by the CMM list entry point; the snapshot is read completely under a lock, and the
// target pointer is lent only to the publishing thread (cross-thread reads return false).
bool GetDcompTargetEntry(DcompTargetEntry* entry) noexcept;
// 在 Crimson Route surface 绘制期间发布当前 gfx 绘制目标。
// Publish the current gfx drawing target while the Crimson Route surface is drawing.
// 字体栈由绘制目标自身携带，调用方不再传递文本工厂。
// The drawing target carries its own font stack, so callers no longer pass a text factory.
void PublishDcompTarget(gfx::Surface* target, HWND hostWindow, std::uint64_t generation) noexcept;
// 撤销当前绘制目标的发布状态。
// Retract the published state of the current draw target.
void ClearDcompTarget() noexcept;

} // namespace cmm::cr_output
