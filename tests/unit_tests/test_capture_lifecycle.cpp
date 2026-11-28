// 文件用途：交换链捕获表与游戏窗口锁定规则的单元测试（无需 GPU，使用真实 Win32 窗口）
// File purpose: unit tests for the swap-chain capture table and the game-window latch rule (no GPU, real Win32 windows)
#include "overlay/hook/cmm_dxgi_present_hook.h"

#include <cstdio>

#define CAPTURE_EXPECT(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "Capture lifecycle failed: %s (%d)\n", #condition, __LINE__); return 1; \
} } while (0)

namespace {

// 创建屏幕外的弹出窗口；visible 只设置 WS_VISIBLE 样式
// Create an off-screen popup window; `visible` only sets the WS_VISIBLE style
HWND CreateTestWindow(bool visible) {
    return CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"cmm capture test",
                           WS_POPUP | (visible ? WS_VISIBLE : 0), -32000, -32000, 16, 16,
                           nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
}

}

int TestCaptureLifecycle() {
    namespace t = cmm::hook::testing;

    HWND splash = CreateTestWindow(true);
    HWND game = CreateTestWindow(true);
    HWND hidden = CreateTestWindow(false);
    CAPTURE_EXPECT(splash && game && hidden);

    // 锁定规则：未锁定时照旧接受；两个存活可见窗口之间不切换（不会来回抖动）
    // Latch rule: accept as before when nothing is latched; never switch between two live visible windows (no flapping)
    CAPTURE_EXPECT(t::ShouldReplaceOverlayGameWindow(nullptr, hidden, false));
    CAPTURE_EXPECT(!t::ShouldReplaceOverlayGameWindow(splash, game, true));
    CAPTURE_EXPECT(!t::ShouldReplaceOverlayGameWindow(game, splash, true));
    CAPTURE_EXPECT(!t::ShouldReplaceOverlayGameWindow(game, game, true));
    CAPTURE_EXPECT(!t::ShouldReplaceOverlayGameWindow(game, nullptr, true));
    // 旧窗口隐藏：只让位给可见且已捕获的 D3D12 窗口
    // Hidden old window: yield only to a visible captured D3D12 window
    ShowWindow(splash, SW_HIDE);
    CAPTURE_EXPECT(t::ShouldReplaceOverlayGameWindow(splash, game, true));
    CAPTURE_EXPECT(!t::ShouldReplaceOverlayGameWindow(splash, game, false));
    CAPTURE_EXPECT(!t::ShouldReplaceOverlayGameWindow(splash, hidden, true));
    // 旧窗口已销毁：让位给任意可见窗口，但不接受隐藏或已销毁的候选
    // Destroyed old window: yield to any visible window, but not to a hidden or destroyed candidate
    DestroyWindow(splash);
    CAPTURE_EXPECT(t::ShouldReplaceOverlayGameWindow(splash, game, false));
    CAPTURE_EXPECT(!t::ShouldReplaceOverlayGameWindow(splash, hidden, true));
    CAPTURE_EXPECT(!t::ShouldReplaceOverlayGameWindow(game, splash, true));

    // 捕获表：同一窗口的新交换链替换旧记录，不同存活窗口并存
    // Capture table: a new swap chain on the same window replaces the old record; different live windows coexist
    t::ResetCapturedSwapChains();
    t::RegisterCapturedSwapChain(0x1000, game);
    t::RegisterCapturedSwapChain(0x2000, game);
    CAPTURE_EXPECT(t::CountCapturedSwapChainsForWindow(game) == 1);
    CAPTURE_EXPECT(t::CapturedPresentQueueOverride(0x1000) == -1);
    CAPTURE_EXPECT(t::CapturedPresentQueueOverride(0x2000) == 0);
    t::RegisterCapturedSwapChain(0x2000, game);
    CAPTURE_EXPECT(t::CountCapturedSwapChainsForWindow(game) == 1);
    t::RegisterCapturedSwapChain(0x3000, hidden);
    CAPTURE_EXPECT(t::CountCapturedSwapChainsForWindow(game) == 1);
    CAPTURE_EXPECT(t::CountCapturedSwapChainsForWindow(hidden) == 1);

    // 窗口销毁后，下一次捕获淘汰其记录
    // Once its window is destroyed, the next capture evicts the record
    DestroyWindow(hidden);
    HWND recreated = CreateTestWindow(true);
    CAPTURE_EXPECT(recreated);
    t::RegisterCapturedSwapChain(0x4000, recreated);
    CAPTURE_EXPECT(t::CapturedPresentQueueOverride(0x3000) == -1);
    CAPTURE_EXPECT(t::CapturedPresentQueueOverride(0x4000) == 0);
    CAPTURE_EXPECT(t::CapturedPresentQueueOverride(0x2000) == 0);

    // ResizeBuffers1：有效队列集启用逐缓冲覆盖；无效集或空集回退到创建期队列，而不是永远没有队列
    // ResizeBuffers1: a valid queue set enables the per-back-buffer override; an invalid or empty set falls back to the creation queue instead of no queue forever
    t::StoreResizePresentQueues(0x2000, true, 3);
    CAPTURE_EXPECT(t::CapturedPresentQueueOverride(0x2000) == 1);
    t::StoreResizePresentQueues(0x2000, false, 3);
    CAPTURE_EXPECT(t::CapturedPresentQueueOverride(0x2000) == 0);
    t::StoreResizePresentQueues(0x2000, true, 0);
    CAPTURE_EXPECT(t::CapturedPresentQueueOverride(0x2000) == 0);
    t::StoreResizePresentQueues(0x2000, true, 9);
    CAPTURE_EXPECT(t::CapturedPresentQueueOverride(0x2000) == 0);

    t::ResetCapturedSwapChains();
    CAPTURE_EXPECT(t::CountCapturedSwapChainsForWindow(game) == 0);
    DestroyWindow(recreated);
    DestroyWindow(game);
    std::printf("[PASS] TestCaptureLifecycle\n");
    return 0;
}
