#pragma once

#include <windows.h>

#include <cstdint>
#include <mutex>

namespace cmm {

// Alt+F4 退出请求：菜单打开时先吞掉退出序列，菜单彻底关闭后再把同一次序列交还游戏，由游戏弹出自己的标准退出确认。
// Alt+F4 quit request: swallow the quit sequence while the menu is open, then hand the same sequence back once the menu has
// fully closed so the game raises its own standard quit confirmation.
class AltF4QuitGuard {
public:
    // 请求有效期：菜单关闭得太晚时丢弃，避免玩家继续游戏后退出序列突然生效。
    // Request lifetime: dropped when the menu closes too late, so the quit cannot fire long after the player resumed.
    static constexpr std::uint64_t kRequestLifetimeMs = 10000;

    // 是否为 Alt+F4 的系统按键消息：只有带 Alt 上下文的系统键才属于退出序列。
    // Whether this is an Alt+F4 system-key message: only a system key carrying the Alt context belongs to the quit sequence.
    static bool IsAltF4Sequence(UINT msg, WPARAM key, LPARAM flags) {
        return (msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) && key == VK_F4 &&
            (static_cast<std::uintptr_t>(flags) & (std::uintptr_t{1} << 29)) != 0;
    }

    // 记录一次拦截，并刷新有效期起点；菜单关闭前一直保持待补发。
    // Record one interception and refresh the lifetime window; the request stays pending until the menu closes.
    // 请求绑定到拦截时的窗口，附加窗口变化后旧请求不再补发到新窗口。
    // The request is bound to the intercepting window, so an old request is never replayed to a newly attached window.
    void Intercept(std::uint64_t now, HWND hwnd = nullptr) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_interceptedTick = now;
        m_hwnd = hwnd;
        m_pending = true;
    }

    bool Pending() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_pending;
    }

    // 取走待补发请求，只成功一次；过期请求直接丢弃。
    // Take the pending request once; an expired request is dropped instead.
    // 请求所属窗口与当前窗口不一致时直接丢弃，避免退出序列被补发到别的窗口。
    // A request whose window differs from the current one is dropped so the quit sequence is never replayed elsewhere.
    bool Take(std::uint64_t now, HWND hwnd = nullptr) {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_pending) return false;
        m_pending = false;
        if (m_hwnd != hwnd) return false;
        return now - m_interceptedTick <= kRequestLifetimeMs;
    }

    // 卸载或摘除窗口时明确取消请求，并清空窗口绑定。
    // Explicitly cancel the request on uninstall or window detach and clear the window binding.
    void Reset() {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_pending = false;
        m_hwnd = nullptr;
    }

private:
    // Intercept 与 Take 分别来自窗口线程与渲染线程，用互斥锁保证状态事务性。
    // Intercept and Take arrive from different threads; the mutex keeps the state transactional.
    mutable std::mutex m_mutex;
    bool m_pending = false;
    std::uint64_t m_interceptedTick = 0;
    HWND m_hwnd = nullptr;
};

} // namespace cmm
