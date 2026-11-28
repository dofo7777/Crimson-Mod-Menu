// 验证 XInput 逐模块跳板转发、在途排空、空槽降频轮询、光标裁剪恢复，以及游戏不在前台时手柄不驱动菜单。
// Verify per-module XInput trampoline forwarding, in-flight draining, disconnected-slot polling, cursor-clip restore,
// and that the gamepad does not drive the menu while the game is not foreground.
#include "overlay/cmm_cursor_clip_tracker.h"
#include "overlay/cmm_overlay_input.h"
#include "overlay/cmm_xinput_hook_table.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>

#define XI_EXPECT(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "XInput/cursor test failed: %s (%d)\n", #condition, __LINE__); return 1; \
} } while (0)

namespace {

std::atomic<int> g_calls[4]{};
HANDLE g_blockEvent = nullptr;
std::atomic<WORD> g_fakeButtons{0};

DWORD WINAPI StateA(DWORD, XINPUT_STATE*) { ++g_calls[0]; return ERROR_SUCCESS; }
DWORD WINAPI StateB(DWORD, XINPUT_STATE*) { ++g_calls[1]; return ERROR_SUCCESS; }
DWORD WINAPI StateExB(DWORD, XINPUT_STATE*) { ++g_calls[2]; return ERROR_SUCCESS; }
DWORD WINAPI BlockingState(DWORD, XINPUT_STATE*) {
    ++g_calls[3];
    WaitForSingleObject(g_blockEvent, 5000);
    return ERROR_SUCCESS;
}

// 槽 0 连接，按住 g_fakeButtons；其余槽未连接
// Slot 0 connected holding g_fakeButtons; the other slots are disconnected
DWORD WINAPI FakePadReader(DWORD user, XINPUT_STATE* state) {
    if (user != 0) return ERROR_DEVICE_NOT_CONNECTED;
    *state = {};
    state->Gamepad.wButtons = g_fakeButtons.load();
    return ERROR_SUCCESS;
}

bool HasAction(const std::vector<cmm::OverlayAction>& actions, cmm::OverlayAction action) {
    return std::find(actions.begin(), actions.end(), action) != actions.end();
}

int TestTrampolineTable() {
    cmm::XInputTrampolineTable table;
    XINPUT_STATE state{};
    DWORD result = 0;
    // 槽 0 模块没有序号 100（如 xinput9_1_0），槽 1 有：Ex 调用必须走槽 1 自己的跳板
    // Slot 0's module lacks ordinal 100 (like xinput9_1_0) while slot 1 has it: Ex calls must use slot 1's own trampoline
    table.Publish(0, &StateA, nullptr);
    table.Publish(1, &StateB, &StateExB);
    XI_EXPECT(!table.CallSlot(0, true, 0, &state, &result));
    XI_EXPECT(table.CallSlot(1, true, 0, &state, &result) && result == ERROR_SUCCESS && g_calls[2] == 1);
    XI_EXPECT(table.CallSlot(1, false, 0, &state, &result) && g_calls[1] == 1);
    XI_EXPECT(table.CallSlot(0, false, 0, &state, &result) && g_calls[0] == 1);
    XI_EXPECT(!table.CallSlot(7, false, 0, &state, &result));
    XI_EXPECT(table.CallFirstState(0, &state, &result) && g_calls[0] == 2);
    table.Publish(0, nullptr, nullptr);
    XI_EXPECT(table.CallFirstState(0, &state, &result) && g_calls[1] == 2);
    XI_EXPECT(table.InFlightCalls() == 0);

    // 撤下跳板后仍在执行的调用阻止排空；结束后排空成功，新调用取不到跳板
    // A call still running after withdrawal blocks draining; once it returns draining succeeds and new calls get no trampoline
    g_blockEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    XI_EXPECT(g_blockEvent != nullptr);
    table.Publish(2, &BlockingState, nullptr);
    std::thread caller([&] { XINPUT_STATE s{}; DWORD r = 0; table.CallSlot(2, false, 0, &s, &r); });
    for (int i = 0; i < 2000 && table.InFlightCalls() == 0; ++i) Sleep(1);
    XI_EXPECT(table.InFlightCalls() == 1);
    table.ClearAll();
    XI_EXPECT(!table.WaitForCallsToDrain(30));
    XI_EXPECT(!table.CallSlot(2, false, 0, &state, &result));
    SetEvent(g_blockEvent);
    caller.join();
    XI_EXPECT(table.WaitForCallsToDrain(1000));
    CloseHandle(g_blockEvent);
    g_blockEvent = nullptr;
    return 0;
}

int TestDisconnectedPollGate() {
    cmm::XInputDisconnectedPollGate gate;
    XI_EXPECT(gate.ShouldPoll(0, 5000));
    gate.Record(0, ERROR_DEVICE_NOT_CONNECTED, 5000);
    XI_EXPECT(!gate.ShouldPoll(0, 5001) && !gate.ShouldPoll(0, 5999));
    XI_EXPECT(gate.ShouldPoll(0, 6000));
    XI_EXPECT(gate.ShouldPoll(1, 5001));
    gate.Record(0, ERROR_SUCCESS, 6000);
    XI_EXPECT(gate.ShouldPoll(0, 6001));
    return 0;
}

int TestCursorClipTracker() {
    const RECT screen{ 0, 0, 3840, 1080 };
    const RECT atOpen{ 100, 100, 1380, 820 };
    const RECT requested{ 200, 150, 1480, 870 };
    cmm::CursorClipTracker tracker;
    int forwarded = 0;
    const auto forward = [&](const RECT*) { ++forwarded; return TRUE; };
    std::vector<RECT> applied;
    const auto apply = [&](const RECT& clip) { applied.push_back(clip); };

    // 菜单期间游戏的新裁剪被吞掉，关闭时恢复的是它而不是打开时的旧裁剪
    // The game's new clip during the menu is swallowed, and close restores it rather than the clip from open time
    tracker.BeginMenu(&atOpen, screen);
    XI_EXPECT(tracker.OnGameClip(&requested, true, forward) == TRUE && forwarded == 0);
    XI_EXPECT(tracker.EndMenu(true, apply) && applied.size() == 1 && EqualRect(&applied[0], &requested));
    // 只有打开时的裁剪也会恢复；恢复一次后记录清空
    // The clip from open time alone is restored too; the record is cleared after one restore
    tracker.BeginMenu(&atOpen, screen);
    XI_EXPECT(tracker.EndMenu(true, apply) && applied.size() == 2 && EqualRect(&applied[1], &atOpen));
    XI_EXPECT(!tracker.EndMenu(true, apply));
    // 打开时未裁剪（整个虚拟屏幕）不恢复
    // No clip at open (the whole virtual screen) restores nothing
    tracker.BeginMenu(&screen, screen);
    XI_EXPECT(!tracker.EndMenu(true, apply));
    tracker.BeginMenu(nullptr, screen);
    XI_EXPECT(!tracker.EndMenu(true, apply));
    // 游戏已不在前台时不恢复
    // Nothing is restored when the game is no longer foreground
    tracker.BeginMenu(&atOpen, screen);
    XI_EXPECT(!tracker.EndMenu(false, apply));
    XI_EXPECT(!tracker.EndMenu(true, apply));
    // 菜单期间游戏主动释放裁剪：放行并且关闭时不再恢复
    // The game releases its clip during the menu: passed through and nothing is restored on close
    tracker.BeginMenu(&atOpen, screen);
    XI_EXPECT(tracker.OnGameClip(nullptr, true, forward) == TRUE && forwarded == 1);
    XI_EXPECT(!tracker.EndMenu(true, apply));
    // 菜单关闭时游戏的调用照常放行
    // While the menu is closed the game's calls pass through
    XI_EXPECT(tracker.OnGameClip(&requested, false, forward) == TRUE && forwarded == 2);
    XI_EXPECT(applied.size() == 2);
    return 0;
}

int TestGamepadForegroundGate() {
    auto& input = cmm::OverlayInput::Instance();
    if (input.GetAttachedWindow()) input.DetachFromWindow();
    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = DefWindowProcW;
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.lpszClassName = L"CmmPadForegroundTestWindow";
    RegisterClassW(&windowClass);
    // 不显示的窗口不会成为前台窗口，代表切到别的程序后的游戏
    // A window that is never shown cannot become foreground, standing in for the game after switching to another app
    HWND window = CreateWindowExW(0, windowClass.lpszClassName, L"CMM pad test", WS_OVERLAPPEDWINDOW, 0, 0, 320, 160,
                                  nullptr, nullptr, windowClass.hInstance, nullptr);
    XI_EXPECT(window != nullptr);
    XI_EXPECT(GetForegroundWindow() != window);
    cmm::OverlayInput::SetXInputReaderForTests(&FakePadReader);
    const auto poll = [&](WORD buttons) {
        g_fakeButtons.store(buttons);
        input.UpdateGamepadForTests();
        return input.ConsumePendingActions();
    };

    input.AttachToWindow(window);
    input.SetMenuOpen(true);
    input.ConsumePendingActions();
    XI_EXPECT(poll(0).empty());
    // 游戏不在前台：B / Start 不产生菜单动作
    // Game not foreground: B / Start produce no menu actions
    XI_EXPECT(!HasAction(poll(XINPUT_GAMEPAD_B), cmm::OverlayAction::BackOrClose));
    XI_EXPECT(!HasAction(poll(XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_START), cmm::OverlayAction::SaveSettings));
    XI_EXPECT(input.HeldActionSources(cmm::OverlayAction::SaveSettings) == 0);

    // 解除附加（等同回到前台）时仍按住的键不算新按下；松开再按才生效
    // Buttons still held when detaching (equivalent to regaining focus) are not new presses; release and press again to act
    input.DetachFromWindow();
    input.SetMenuOpen(true);
    input.ConsumePendingActions();
    XI_EXPECT(!HasAction(poll(XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_START), cmm::OverlayAction::BackOrClose));
    XI_EXPECT(poll(0).empty());
    XI_EXPECT(HasAction(poll(XINPUT_GAMEPAD_B), cmm::OverlayAction::BackOrClose));
    poll(0);

    cmm::OverlayInput::SetXInputReaderForTests(nullptr);
    input.SetMenuOpen(false);
    input.Reset();
    DestroyWindow(window);
    UnregisterClassW(windowClass.lpszClassName, windowClass.hInstance);
    return 0;
}

}

int TestXInputHooksAndCursorClip() {
    if (TestTrampolineTable() != 0) return 1;
    if (TestDisconnectedPollGate() != 0) return 1;
    if (TestCursorClipTracker() != 0) return 1;
    if (TestGamepadForegroundGate() != 0) return 1;
    std::printf("[PASS] TestXInputHooksAndCursorClip\n");
    return 0;
}
