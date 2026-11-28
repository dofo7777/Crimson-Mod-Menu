// 文件用途：验证游戏窗口子类化的安装、摘除与被别的子类压住时的转发行为
// File purpose: verify game-window subclass install, removal, and forwarding when another subclass sits on top
#include "overlay/cmm_overlay_input.h"

#include <windows.h>
#include <objbase.h>

#include <atomic>
#include <cstdio>
#include <thread>

#define WNDPROC_EXPECT(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "WndProc subclass test failed: %s (%d)\n", #condition, __LINE__); return 1; \
} } while (0)

namespace {

constexpr UINT kProbe = WM_USER + 0x77;
int g_gameProbes = 0;
int g_gameKeys = 0;
int g_gamePrivateMessages = 0;
WNDPROC g_foreignNext = nullptr;
int g_foreignCalls = 0;

// 模拟游戏自身的窗口过程
// Stands in for the game's own window procedure
LRESULT CALLBACK GameProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == kProbe) { ++g_gameProbes; return 0x5A; }
    if (msg == WM_KEYDOWN) ++g_gameKeys;
    if (msg >= WM_APP + 0x430 && msg <= WM_APP + 0x43F) ++g_gamePrivateMessages;
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// 模拟后装的第三方子类（ReShade / 其他模组）
// Stands in for a later third-party subclass (ReShade / another mod)
LRESULT CALLBACK ForeignProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    ++g_foreignCalls;
    return CallWindowProcW(g_foreignNext, hwnd, msg, wParam, lParam);
}

void Pump() {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

HWND MakeWindow() {
    static const ATOM atom = [] {
        WNDCLASSW windowClass{};
        windowClass.lpfnWndProc = GameProc;
        windowClass.hInstance = GetModuleHandleW(nullptr);
        windowClass.lpszClassName = L"CmmSubclassTestWindow";
        return RegisterClassW(&windowClass);
    }();
    if (!atom) return nullptr;
    return CreateWindowExW(0, L"CmmSubclassTestWindow", L"CMM subclass test", 0, 0, 0, 1, 1,
                           HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
}

LONG_PTR ProcOf(HWND hwnd) { return GetWindowLongPtrW(hwnd, GWLP_WNDPROC); }

} // namespace

int TestWndProcSubclassChain() {
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    auto& input = cmm::OverlayInput::Instance();
    const auto game = reinterpret_cast<LONG_PTR>(&GameProc);
    HWND a = MakeWindow();
    HWND b = MakeWindow();
    WNDPROC_EXPECT(a && b);

    // 无人压在上面时，摘除会恢复游戏窗口过程
    // With nobody on top, detaching restores the game's window procedure
    input.AttachToWindow(a);
    WNDPROC_EXPECT(input.GetAttachedWindow() == a && ProcOf(a) != game);
    WNDPROC_EXPECT(SendMessageW(a, kProbe, 0, 0) == 0x5A && g_gameProbes == 1);
    input.DetachFromWindow();
    WNDPROC_EXPECT(ProcOf(a) == game);

    // 第三方子类压在上面：摘除后游戏窗口过程仍收到全部消息，且不再吞输入
    // A third-party subclass on top: after detaching, the game's proc still receives every message and nothing is swallowed
    input.AttachToWindow(a);
    const LONG_PTR ours = ProcOf(a);
    g_foreignNext = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(a, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&ForeignProc)));
    WNDPROC_EXPECT(reinterpret_cast<LONG_PTR>(g_foreignNext) == ours);
    input.SetMenuOpen(true);
    SendMessageW(a, WM_KEYDOWN, 'A', 0);
    WNDPROC_EXPECT(g_gameKeys == 0);
    input.DetachFromWindow();
    Pump();
    WNDPROC_EXPECT(ProcOf(a) == reinterpret_cast<LONG_PTR>(&ForeignProc));
    WNDPROC_EXPECT(SendMessageW(a, kProbe, 0, 0) == 0x5A && g_gameProbes == 2);
    SendMessageW(a, WM_KEYDOWN, 'A', 0);
    WNDPROC_EXPECT(g_gameKeys == 1);

    // A -> B -> A：重新附加复用保存的原窗口过程，不会把第三方子类当作原过程而回绕到自身
    // A -> B -> A: re-attaching reuses the stored original instead of chaining onto the foreign proc and recursing
    input.AttachToWindow(b);
    input.AttachToWindow(a);
    WNDPROC_EXPECT(input.GetAttachedWindow() == a);
    WNDPROC_EXPECT(ProcOf(a) == reinterpret_cast<LONG_PTR>(&ForeignProc));
    const int foreignBefore = g_foreignCalls;
    WNDPROC_EXPECT(SendMessageW(a, kProbe, 0, 0) == 0x5A && g_gameProbes == 3 && g_foreignCalls == foreignBefore + 1);
    input.SetMenuOpen(true);
    SendMessageW(a, WM_KEYDOWN, 'A', 0);
    WNDPROC_EXPECT(g_gameKeys == 1);
    input.SetMenuOpen(false);
    Pump();

    // 摘除时同步恢复光标与 IME，私有消息不会在摘除后落到游戏窗口过程
    // Detaching restores cursor and IME synchronously; no private message lands in the game's proc after unhooking
    input.AttachToWindow(b);
    input.SetMenuOpen(true);
    input.SetTextEditing(true);
    Pump();
    g_gamePrivateMessages = 0;
    input.DetachFromWindow();
    Pump();
    WNDPROC_EXPECT(ProcOf(b) == game && g_gamePrivateMessages == 0 && !input.IsTextEditing());

    // 跨线程摘除（渲染线程路径）：恢复通过同步发送完成
    // Cross-thread detach (the render-thread path): the restores complete through synchronous sends
    input.AttachToWindow(b);
    input.SetMenuOpen(true);
    Pump();
    std::atomic<bool> done{false};
    std::thread worker([&] { input.DetachFromWindow(); done.store(true); });
    while (!done.load()) {
        Pump();
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
    }
    worker.join();
    Pump();
    WNDPROC_EXPECT(ProcOf(b) == game && g_gamePrivateMessages == 0 && !input.IsMenuOpen());

    // 第三方子类自行卸载后我们重新位于顶部，仍为纯转发
    // After the foreign subclass unhooks itself we are on top again, still a pure pass-through
    SetWindowLongPtrW(a, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_foreignNext));
    WNDPROC_EXPECT(SendMessageW(a, kProbe, 0, 0) == 0x5A && g_gameProbes == 4);
    DestroyWindow(a);
    DestroyWindow(b);
    input.Reset();
    if (SUCCEEDED(apartment)) CoUninitialize();
    std::printf("[PASS] TestWndProcSubclassChain\n");
    return 0;
}
