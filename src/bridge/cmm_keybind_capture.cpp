#include "bridge/cmm_keybind_capture.h"
#include "crimson_mod_menu.hpp"

#include <windows.h>
#include <xinput.h>

#include <atomic>
#include <mutex>

namespace cmm {
namespace {

struct CaptureContext {
    std::mutex               mutex;
    std::atomic<bool>        active{false};
    std::atomic<bool>        shutting_down{false};
    Address                  page = 0;
    std::size_t              row_idx = SIZE_MAX;
    DWORD                    owner_tid = 0;
    HHOOK                    msg_hook = nullptr;
    UINT_PTR                 timer_id = 0;
    DWORD                    pad_index = XUSER_MAX_COUNT;
    unsigned                 pad_buttons = 0;
    bool                     pad_released = false;
    KeybindCapture::CommitFn on_commit;
    KeybindCapture::CancelFn on_cancel;
};

CaptureContext g_ctx;

void FinishCapture(bool commit, const std::string& binding_str, bool refresh) {
    Address page = 0;
    std::size_t row_idx = SIZE_MAX;
    KeybindCapture::CommitFn commit_cb;
    KeybindCapture::CancelFn cancel_cb;
    const DWORD current_tid = GetCurrentThreadId();

    {
        std::lock_guard<std::mutex> lock(g_ctx.mutex);
        if (!g_ctx.active.load(std::memory_order_acquire) && !g_ctx.msg_hook && !g_ctx.timer_id) {
            return;
        }
        g_ctx.active.store(false, std::memory_order_release);
        if (g_ctx.timer_id && current_tid == g_ctx.owner_tid) {
            KillTimer(nullptr, g_ctx.timer_id);
            g_ctx.timer_id = 0;
        }
        if (g_ctx.msg_hook) {
            UnhookWindowsHookEx(g_ctx.msg_hook);
            g_ctx.msg_hook = nullptr;
        }
        page = g_ctx.page;
        row_idx = g_ctx.row_idx;
        g_ctx.page = 0;
        g_ctx.row_idx = SIZE_MAX;
        g_ctx.pad_index = XUSER_MAX_COUNT;
        g_ctx.pad_buttons = 0;
        g_ctx.pad_released = false;
        commit_cb = std::move(g_ctx.on_commit);
        cancel_cb = std::move(g_ctx.on_cancel);
    }

    if (g_ctx.shutting_down.load(std::memory_order_acquire)) return;
    if (commit && commit_cb) {
        commit_cb(page, row_idx, binding_str);
    } else if (!commit && cancel_cb) {
        cancel_cb(page, row_idx, refresh);
    }
}

VOID CALLBACK PadTimerProc(HWND, UINT, UINT_PTR timer_id, DWORD) {
    if (!g_ctx.active.load(std::memory_order_acquire) || g_ctx.shutting_down.load(std::memory_order_acquire)) {
        // 若由非宿主线程发起了取消/关闭，则在游戏线程自身安全销毁定时器
        std::lock_guard<std::mutex> lock(g_ctx.mutex);
        if (g_ctx.timer_id == timer_id) {
            KillTimer(nullptr, timer_id);
            g_ctx.timer_id = 0;
        }
        return;
    }

    unsigned all = 0;
    bool connected = false;
    std::string committed;
    {
        std::lock_guard<std::mutex> lock(g_ctx.mutex);
        if (!g_ctx.active.load(std::memory_order_relaxed)) return;
        for (DWORD port = 0; port < XUSER_MAX_COUNT; ++port) {
            XINPUT_STATE st{};
            if (XInputGetState(port, &st) != ERROR_SUCCESS) {
                if (port == g_ctx.pad_index) {
                    g_ctx.pad_buttons = 0;
                    g_ctx.pad_released = false;
                    g_ctx.pad_index = XUSER_MAX_COUNT;
                }
                continue;
            }
            connected = true;
            const unsigned mask = crimson::PadButtons(st.Gamepad);
            all |= mask;
            if (!g_ctx.pad_released) continue;
            if (mask && g_ctx.pad_index == XUSER_MAX_COUNT) g_ctx.pad_index = port;
            if (port != g_ctx.pad_index) continue;
            if (mask) {
                g_ctx.pad_buttons |= mask;
            } else if (g_ctx.pad_buttons) {
                committed = "Pad:" + std::to_string(g_ctx.pad_buttons);
                break;
            }
        }
        if (connected && all == 0) g_ctx.pad_released = true;
    }

    if (!committed.empty()) {
        FinishCapture(true, committed, true);
    }
}

LRESULT CALLBACK GetMsgProc(int code, WPARAM wp, LPARAM lp) {
    if (code >= 0 && wp == PM_REMOVE && lp && g_ctx.active.load(std::memory_order_acquire)) {
        auto* msg = reinterpret_cast<MSG*>(lp);
        if (msg->message == WM_KEYDOWN || msg->message == WM_SYSKEYDOWN) {
            const unsigned vk = static_cast<unsigned>(msg->wParam);
            if (vk == VK_ESCAPE) {
                msg->message = WM_NULL;
                FinishCapture(false, {}, true);
                return 0;
            }
            if (vk == VK_DELETE || vk == VK_BACK) {
                msg->message = WM_NULL;
                FinishCapture(true, "", true);
                return 0;
            }
            if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN) {
                return CallNextHookEx(nullptr, code, wp, lp);
            }
            if ((msg->lParam & (1u << 30)) == 0) {
                const unsigned mods = (GetKeyState(VK_CONTROL) < 0 ? 1u : 0u) |
                                      (GetKeyState(VK_MENU) < 0 ? 2u : 0u) |
                                      (GetKeyState(VK_SHIFT) < 0 ? 4u : 0u);
                msg->message = WM_NULL;
                FinishCapture(true, "Key:" + std::to_string(mods) + "+" + std::to_string(vk), true);
                return 0;
            }
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

} // namespace

KeybindCapture& KeybindCapture::Instance() {
    static KeybindCapture inst;
    return inst;
}

bool KeybindCapture::Start(Address page, std::size_t row_idx, CommitFn on_commit, CancelFn on_cancel) {
    if (g_ctx.shutting_down.load(std::memory_order_acquire)) return false;
    Stop(false);

    std::lock_guard<std::mutex> lock(g_ctx.mutex);
    const DWORD tid = GetCurrentThreadId();
    HHOOK hook = SetWindowsHookExW(WH_GETMESSAGE, GetMsgProc, nullptr, tid);
    if (!hook) return false;

    g_ctx.page = page;
    g_ctx.row_idx = row_idx;
    g_ctx.owner_tid = tid;
    g_ctx.msg_hook = hook;
    g_ctx.timer_id = SetTimer(nullptr, 0, 20, PadTimerProc);
    g_ctx.pad_index = XUSER_MAX_COUNT;
    g_ctx.pad_buttons = 0;
    g_ctx.pad_released = false;
    g_ctx.on_commit = std::move(on_commit);
    g_ctx.on_cancel = std::move(on_cancel);
    g_ctx.active.store(true, std::memory_order_release);
    return true;
}

void KeybindCapture::Stop(bool refresh) {
    FinishCapture(false, {}, refresh);
}

void KeybindCapture::StopIfPage(Address page) {
    if (!page) return;
    bool matches = false;
    {
        std::lock_guard<std::mutex> lock(g_ctx.mutex);
        matches = (g_ctx.page == page);
    }
    if (matches) {
        FinishCapture(false, {}, false);
    }
}

void KeybindCapture::Shutdown() {
    g_ctx.shutting_down.store(true, std::memory_order_release);
    FinishCapture(false, {}, false);
}

bool KeybindCapture::IsCapturing() const noexcept {
    return g_ctx.active.load(std::memory_order_acquire);
}

bool KeybindCapture::IsCapturingPage(Address page) const noexcept {
    if (!page || !g_ctx.active.load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> lock(g_ctx.mutex);
    return g_ctx.page == page;
}

} // namespace cmm
