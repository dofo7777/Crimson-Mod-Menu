#include "overlay/cmm_overlay_input.h"
#include <windows.h>
#include <algorithm>
#include <cstdio>

namespace cmm { bool TestPendingPlayStationReads(); }
extern "C" decltype(&GetRawInputData) __imp_GetRawInputData;

#define INPUT_CHECK(value) do { if (!(value)) { std::printf("[FAIL] NativeInput:%d: %s\n", __LINE__, #value); return 1; } } while (false)

int TestNativeInputIsolation() {
    const auto user32 = GetModuleHandleW(L"user32.dll");
    const auto readKey = reinterpret_cast<SHORT(WINAPI*)(int)>(GetProcAddress(user32, "GetKeyState"));
    const auto readKeys = reinterpret_cast<BOOL(WINAPI*)(PBYTE)>(GetProcAddress(user32, "GetKeyboardState"));
    INPUT_CHECK(readKey && readKeys);
    const HMODULE fixture = LoadLibraryW(L"cmm_api_query_host.dll");
    INPUT_CHECK(fixture);
    const auto externalKey = reinterpret_cast<SHORT(*)(int)>(GetProcAddress(fixture, "CmmFixture_ReadKeyState"));
    const auto externalKeys = reinterpret_cast<BOOL(*)(PBYTE)>(GetProcAddress(fixture, "CmmFixture_ReadKeyboardState"));
    const HWND window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 1, 1, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    auto& input = cmm::OverlayInput::Instance();
    // 先模拟游戏导入指向另一个 DLL，再验证菜单开关和卸载均保留原调用链。
    // Simulate an import routed through another DLL and verify the chain survives opening, closing and detaching.
    const auto wrapper = reinterpret_cast<decltype(&GetRawInputData)>(GetProcAddress(fixture, "CmmFixture_RawInput"));
    INPUT_CHECK(wrapper);
    struct RawImport {
        decltype(&GetRawInputData) saved = __imp_GetRawInputData;
        bool Set(decltype(&GetRawInputData) fn) {
            DWORD old = 0;
            if (!VirtualProtect(&__imp_GetRawInputData, sizeof(fn), PAGE_READWRITE, &old)) return false;
            __imp_GetRawInputData = fn;
            return VirtualProtect(&__imp_GetRawInputData, sizeof(fn), old, &old) != FALSE;
        }
        ~RawImport() { Set(saved); }
    } rawImport;
    const auto readDelta = [] {
        RAWINPUT packet{};
        UINT size = sizeof(packet);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(42), RID_INPUT, &packet, &size, sizeof(RAWINPUTHEADER))
            != sizeof(packet)) return LONG(-1);
        return packet.data.mouse.lLastX;
    };
    struct Cleanup {
        cmm::OverlayInput& input;
        HWND window;
        HMODULE fixture;
        RawImport& raw;
        ~Cleanup() {
            input.SetMenuOpen(false);
            input.DetachFromWindow();
            DestroyWindow(window);
            raw.Set(raw.saved);
            FreeLibrary(fixture);
        }
    } cleanup{input, window, fixture, rawImport};
    INPUT_CHECK(rawImport.Set(wrapper) && readDelta() == 42);
    INPUT_CHECK(window && externalKey && externalKeys);
    static unsigned cursorRefreshes = 0;
    static WNDPROC nextProc = nullptr;
    const WNDPROC gameProc = [](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
        if (msg == WM_SETCURSOR && LOWORD(lp) == HTCLIENT) {
            ++cursorRefreshes;
            return TRUE;
        }
        return CallWindowProcW(nextProc, hwnd, msg, wp, lp);
    };
    nextProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(gameProc)));
    INPUT_CHECK(nextProc);
    input.AttachToWindow(window);
    INPUT_CHECK(readDelta() == 42);
    // SetKeyboardState 成功后也可能读不到模拟按键。仅在当前测试线程提供可控样本。
    // The F9 read sometimes returned zero even when SetKeyboardState succeeded. Supply a local sample.
    using Input = cmm::OverlayInput;
    Input::QueuedKeyState held{};
    held[VK_F9] = 0x80;
    held[VK_CAPITAL] = 1;
    struct RestoreKeys {
        const Input::QueuedKeyState* previous;
        ~RestoreKeys() { Input::SetQueuedKeyStateForTests(previous); }
    } restore{Input::SetQueuedKeyStateForTests(&held)};

    Input::QueuedKeyState filtered{};
    INPUT_CHECK((externalKey(VK_F9) & 0x8000) != 0);
    INPUT_CHECK(externalKeys(filtered.data()) && filtered == held);
    input.SetMenuOpen(true);
    // 打开菜单投递的是光标消息，不能被卸载输入法的分支截走并返回 1。
    // The posted cursor message must not enter the IME detach branch and return 1.
    MSG message{};
    INPUT_CHECK(PeekMessageW(&message, window, WM_APP, WM_APP + 0x4ff, PM_REMOVE));
    INPUT_CHECK(DispatchMessageW(&message) == 0);
    // 宿主可见按下和切换状态，外部 DLL 在菜单打开时必须读到零。
    // The host sees both the down and toggle bits. The DLL must see zeros while the menu is open.
    INPUT_CHECK(cmm::TestPendingPlayStationReads());
    INPUT_CHECK(readDelta() == 0);
    INPUT_CHECK((readKey(VK_F9) & 0x8000) != 0);
    INPUT_CHECK((readKey(VK_CAPITAL) & 1) != 0);
    INPUT_CHECK(externalKey(VK_F9) == 0);
    INPUT_CHECK(externalKey(VK_CAPITAL) == 0);
    INPUT_CHECK(externalKeys(filtered.data()));
    INPUT_CHECK(std::all_of(std::begin(filtered), std::end(filtered), [](BYTE key) { return key == 0; }));
    INPUT_CHECK(readKeys(filtered.data()) && filtered == held);
    SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, 0);
    INPUT_CHECK(GetCapture() == window);
    SendMessageW(window, WM_LBUTTONUP, 0, 0);
    INPUT_CHECK(!GetCapture());
    // 游戏或系统已在同一窗口取得捕获，菜单松键与延迟恢复都必须保留它。
    // Keep capture acquired by the game or OS on the same window through button-up and deferred restore.
    SetCapture(window);
    SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, 0);
    SendMessageW(window, WM_LBUTTONUP, 0, 0);
    INPUT_CHECK(GetCapture() == window);
    input.SetMenuOpen(false);
    INPUT_CHECK(PeekMessageW(&message, window, WM_APP + 0x433, WM_APP + 0x433, PM_REMOVE));
    INPUT_CHECK(DispatchMessageW(&message) == 0);
    INPUT_CHECK(GetCapture() == window);
    ReleaseCapture();
    INPUT_CHECK((externalKey(VK_F9) & 0x8000) != 0);
    filtered.fill(0);
    INPUT_CHECK(externalKeys(filtered.data()) && filtered == held);
    held[VK_F9] = 0;
    INPUT_CHECK(readKey(VK_F9) == 0 && externalKey(VK_F9) == 0);
    INPUT_CHECK((externalKey(VK_CAPITAL) & 1) != 0);
    INPUT_CHECK(externalKeys(filtered.data()) && filtered == held);

    // 通过独立模块验证真实钩子，宿主直接调用会绕过隔离。
    // Exercise the actual detour through a separate module because host calls bypass filtering.
    const auto externalShowCursor = reinterpret_cast<int(*)(BOOL)>(GetProcAddress(fixture, "CmmFixture_ShowCursor"));
    const auto externalSetCursor = reinterpret_cast<HCURSOR(*)(HCURSOR)>(GetProcAddress(fixture, "CmmFixture_SetCursor"));
    INPUT_CHECK(externalShowCursor && externalSetCursor);
    // 测试程序的导入表模拟游戏，读取真实计数必须从宿主动态解析入口。
    // The test executable's imports emulate the game. Resolve dynamically from the host to sample the real count.
    const auto systemShowCursor = reinterpret_cast<int(WINAPI*)(BOOL)>(GetProcAddress(user32, "ShowCursor"));
    INPUT_CHECK(systemShowCursor);
    const auto readShowCount = [systemShowCursor]() {
        const int c = systemShowCursor(TRUE);
        systemShowCursor(FALSE);
        return c - 1;
    };
    const int baselineShow = readShowCount();
    if (baselineShow >= 0) {
        for (int i = 0; i <= baselineShow; ++i) ShowCursor(FALSE);
    }
    const int hiddenCount = readShowCount();
    INPUT_CHECK(hiddenCount < 0);

    input.SetActiveDevice(cmm::InputDevice::Gamepad);
    input.SetMenuOpen(true);
    while (PeekMessageW(&message, window, WM_APP, WM_APP + 0x4ff, PM_REMOVE)) DispatchMessageW(&message);
    input.SetActiveDevice(cmm::InputDevice::KeyboardMouse);
    INPUT_CHECK(PeekMessageW(&message, window, WM_APP + 0x43c, WM_APP + 0x43c, PM_REMOVE));
    INPUT_CHECK(DispatchMessageW(&message) == 0);

    const int during = readShowCount();
    for (int i = 0; i < 64; ++i) externalShowCursor(FALSE);
    INPUT_CHECK(readShowCount() == during);

    input.SetMenuOpen(false);
    while (PeekMessageW(&message, window, WM_APP, WM_APP + 0x4ff, PM_REMOVE)) DispatchMessageW(&message);
    INPUT_CHECK(readShowCount() == hiddenCount);
    while (readShowCount() < baselineShow) ShowCursor(TRUE);
    while (readShowCount() > baselineShow) ShowCursor(FALSE);

    // 连续开关、延迟恢复与游戏抢先换光标均只能产生一次窗口刷新，显示计数保持原值。
    // Reopening, delayed restores and a fresh game cursor must cause one refresh and preserve the baseline count.
    const auto before = cursorRefreshes;
    const HCURSOR arrow = LoadCursorW(nullptr, IDC_ARROW);
    const HCURSOR hand = LoadCursorW(nullptr, IDC_HAND);
    const HCURSOR saved = SetCursor(arrow);
    input.SetMenuOpen(true);
    while (PeekMessageW(&message, window, WM_APP, WM_APP + 0x4ff, PM_REMOVE)) DispatchMessageW(&message);
    for (int i = 0; i < 32; ++i) externalShowCursor(FALSE);
    input.SetMenuOpen(false);
    input.SetMenuOpen(true);
    while (PeekMessageW(&message, window, WM_APP, WM_APP + 0x4ff, PM_REMOVE)) DispatchMessageW(&message);
    INPUT_CHECK(cursorRefreshes == before);
    input.SetMenuOpen(false);
    externalSetCursor(hand);
    while (PeekMessageW(&message, window, WM_APP, WM_APP + 0x4ff, PM_REMOVE)) DispatchMessageW(&message);
    INPUT_CHECK(cursorRefreshes == before + 1 && GetCursor() == hand && readShowCount() == baselineShow);
    input.SetMenuOpen(true);
    while (PeekMessageW(&message, window, WM_APP, WM_APP + 0x4ff, PM_REMOVE)) DispatchMessageW(&message);
    externalSetCursor(nullptr);
    for (int i = 0; i < 32; ++i) externalShowCursor(FALSE);
    input.SetMenuOpen(false);
    INPUT_CHECK(PeekMessageW(&message, window, WM_APP + 0x433, WM_APP + 0x433, PM_REMOVE));
    SendMessageW(window, WM_SETCURSOR, reinterpret_cast<WPARAM>(window), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
    DispatchMessageW(&message);
    INPUT_CHECK(cursorRefreshes == before + 2 && GetCursor() == hand && readShowCount() == baselineShow);
    input.SetMenuOpen(true);
    while (PeekMessageW(&message, window, WM_APP, WM_APP + 0x4ff, PM_REMOVE)) DispatchMessageW(&message);
    input.SetMenuOpen(false);
    input.DetachFromWindow();
    INPUT_CHECK(__imp_GetRawInputData == wrapper && readDelta() == 42);
    INPUT_CHECK(cursorRefreshes == before + 3 && GetCursor() == hand && readShowCount() == baselineShow);
    SetCursor(saved);

    std::printf("[PASS] TestNativeInputIsolation\n");
    return 0;
}
