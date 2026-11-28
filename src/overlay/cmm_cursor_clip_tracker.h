#pragma once

// 本文件：菜单打开期间的光标裁剪记录 —— 打开时保存游戏的裁剪区，记录菜单期间游戏请求的裁剪，关闭时恢复
// This file: cursor-clip bookkeeping while the menu is open — save the game's clip at open, record the clips the game
// requests meanwhile, restore on close

#include <windows.h>

#include <mutex>

namespace cmm {

class CursorClipTracker {
public:
    // 菜单打开：current 为当前裁剪区（GetClipCursor），等于整个虚拟屏幕表示未裁剪
    // Menu opened: current is the active clip (GetClipCursor); one equal to the whole virtual screen means no clip
    void BeginMenu(const RECT* current, const RECT& virtualScreen) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_hasClip = current && !EqualRect(current, &virtualScreen);
        if (m_hasClip) m_clip = *current;
    }

    // 游戏调用 ClipCursor：始终记为游戏最近的请求；菜单打开时吞掉非空请求，其余照常放行。
    // 记录与放行在同一把锁内，关闭恢复不会覆盖游戏之后的新请求。
    // The game called ClipCursor: always record it as the game's latest request; while the menu is open non-null
    // requests are swallowed, everything else passes through. Recording and forwarding share one lock, so the restore on
    // close never overrides a newer request from the game.
    template <class Forward>
    BOOL OnGameClip(const RECT* rect, bool menuOpen, Forward&& forward) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_hasClip = rect != nullptr;
        if (rect) m_clip = *rect;
        if (menuOpen && rect) return TRUE;
        return forward(rect);
    }

    // 菜单关闭：游戏窗口仍在前台时恢复游戏最近要求的裁剪；返回是否调用了 apply
    // Menu closed: restore the game's latest requested clip while its window is still foreground; returns whether apply ran
    template <class Apply>
    bool EndMenu(bool gameForeground, Apply&& apply) {
        std::lock_guard<std::mutex> lock(m_mutex);
        const bool restore = m_hasClip && gameForeground;
        if (restore) apply(m_clip);
        m_hasClip = false;
        return restore;
    }

private:
    std::mutex m_mutex;
    bool m_hasClip = false;
    RECT m_clip{};
};

} // namespace cmm
