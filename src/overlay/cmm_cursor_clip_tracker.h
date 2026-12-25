#pragma once

// 本文件：菜单打开期间的光标裁剪记录 —— 打开时保存游戏的裁剪区，记录菜单期间游戏请求的裁剪，关闭时恢复
// This file: cursor-clip bookkeeping while the menu is open — save the game's clip at open, record the clips the game
// requests meanwhile, restore on close

#include <windows.h>

#include <mutex>

namespace cmm {

class CursorClipTracker {
public:
    // 菜单打开：current 为当前裁剪区（GetClipCursor），等于整个虚拟屏幕表示未裁剪。
    // Menu opened: current is the active clip (GetClipCursor); one equal to the whole virtual screen means no clip.
    // 新的菜单会话作废上一会话后台关闭时保留的待恢复裁剪。
    // A new menu session discards the pending clip deferred by a previous background close.
    void BeginMenu(const RECT* current, const RECT& virtualScreen) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_hasClip = current && !EqualRect(current, &virtualScreen);
        if (m_hasClip) m_clip = *current;
        m_hasDeferred = false;
    }

    // 游戏调用 ClipCursor：始终记为游戏最近的请求；菜单打开时吞掉非空请求，其余照常放行。
    // 记录与放行在同一把锁内，关闭恢复不会覆盖游戏之后的新请求。
    // The game called ClipCursor: always record it as the game's latest request; while the menu is open non-null
    // requests are swallowed, everything else passes through. Recording and forwarding share one lock, so the restore on
    // close never overrides a newer request from the game.
    // 菜单关闭后游戏自己管理裁剪，此时清掉后台关闭保留的待恢复裁剪。
    // Once the menu is closed the game manages the clip itself, so any deferred background-close clip is dropped.
    template <class Forward>
    BOOL OnGameClip(const RECT* rect, bool menuOpen, Forward&& forward) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_hasClip = rect != nullptr;
        if (rect) m_clip = *rect;
        if (!menuOpen) m_hasDeferred = false;
        if (menuOpen && rect) return TRUE;
        return forward(rect);
    }

    // 菜单关闭：游戏窗口仍在前台时恢复游戏最近要求的裁剪；返回是否调用了 apply。
    // Menu closed: restore the game's latest requested clip while its window is still foreground; returns whether apply ran.
    // 后台关闭时不恢复也不丢失：裁剪转入待恢复槽，等游戏窗口重新激活后由 ApplyDeferred 补恢。
    // A background close moves the clip to the deferred slot for ApplyDeferred to reapply on the next activation.
    template <class Apply>
    bool EndMenu(bool gameForeground, Apply&& apply) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_hasClip) return false;
        if (!gameForeground) {
            m_deferredClip = m_clip;
            m_hasDeferred = true;
            m_hasClip = false;
            return false;
        }
        apply(m_clip);
        m_hasClip = false;
        return true;
    }

    // 游戏窗口重新激活时补恢后台关闭时保留的裁剪；返回是否调用了 apply。
    // Reapply the clip deferred by a background close when the game window is activated again; returns whether apply ran.
    template <class Apply>
    bool ApplyDeferred(Apply&& apply) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_hasDeferred) return false;
        apply(m_deferredClip);
        m_hasDeferred = false;
        return true;
    }

private:
    std::mutex m_mutex;
    bool m_hasClip = false;
    RECT m_clip{};
    bool m_hasDeferred = false;
    RECT m_deferredClip{};
};

} // namespace cmm
