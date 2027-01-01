#include "overlay/cmm_close_escape_guard.h"
#include "overlay/cmm_overlay_input.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#define ESC_EXPECT(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "Esc isolation failed: %s (%d)\n", #condition, __LINE__); return 1; \
} } while (0)

namespace {

RAWINPUT Keyboard(USHORT key, bool up = false) {
    RAWINPUT packet{};
    packet.header.dwType = RIM_TYPEKEYBOARD;
    packet.header.dwSize = sizeof(RAWINPUTHEADER) + sizeof(RAWKEYBOARD);
    packet.data.keyboard.VKey = key;
    packet.data.keyboard.MakeCode = key == VK_ESCAPE ? 1 : 30;
    packet.data.keyboard.Flags = up ? RI_KEY_BREAK : RI_KEY_MAKE;
    packet.data.keyboard.Message = up ? WM_KEYUP : WM_KEYDOWN;
    return packet;
}

}

int TestCloseEscapeIsolation() {
    using cmm::CloseEscapeGuard;
    constexpr LPARAM repeat = static_cast<LPARAM>(std::uintptr_t{1} << 30);
    CloseEscapeGuard guard;

    // 长按超过旧 250ms 窗口仍隔离所有关闭 Esc 入口，同时允许其他键。
    // Holds beyond the old 250ms window remain isolated on every closing-Esc path while other keys remain available.
    guard.Arm(true);
    for (int sample = 0; sample < 3; ++sample) {
        ESC_EXPECT(guard.SuppressState(true));
        ESC_EXPECT(guard.SuppressMessage(WM_KEYDOWN, VK_ESCAPE, repeat, true));
        ESC_EXPECT(guard.SuppressMessage(WM_SYSKEYDOWN, VK_ESCAPE, repeat, true));
        ESC_EXPECT(guard.SuppressMessage(WM_CHAR, VK_ESCAPE, 0, true));
        ESC_EXPECT(!guard.SuppressMessage(WM_KEYDOWN, 'A', 0, true));
        auto packet = Keyboard(VK_ESCAPE);
        guard.FilterRawPacket(&packet, packet.header.dwSize, false, true);
        ESC_EXPECT(packet.data.keyboard.VKey == 0 && packet.data.keyboard.MakeCode == 0);
        std::array<BYTE, 256> keys{};
        keys[VK_ESCAPE] = 0x81;
        keys['A'] = 0x80;
        guard.FilterKeyboardState(keys.data(), false, true);
        ESC_EXPECT(keys[VK_ESCAPE] == 0 && keys['A'] == 0x80);
    }

    // 不同通道可能晚到：先见窗口释放，随后原始重复与原始释放都应吞掉。
    // Channels can arrive late: after window release, queued raw repeats and raw release must still be swallowed.
    ESC_EXPECT(guard.SuppressMessage(WM_KEYUP, VK_ESCAPE, repeat, false));
    auto lateRepeat = Keyboard(VK_ESCAPE);
    guard.FilterRawPacket(&lateRepeat, lateRepeat.header.dwSize, false, false);
    ESC_EXPECT(lateRepeat.data.keyboard.VKey == 0);
    auto release = Keyboard(VK_ESCAPE, true);
    guard.FilterRawPacket(&release, release.header.dwSize, false, false);
    ESC_EXPECT(release.data.keyboard.VKey == 0);
    ESC_EXPECT(guard.SuppressMessage(WM_SYSCHAR, VK_ESCAPE, 0, false));

    // 物理按下立即开启新周期。
    // A fresh physical press immediately starts a new cycle.
    ESC_EXPECT(!guard.SuppressState(true));
    ESC_EXPECT(!guard.SuppressMessage(WM_KEYDOWN, VK_ESCAPE, 0, true));
    auto nextPress = Keyboard(VK_ESCAPE);
    guard.FilterRawPacket(&nextPress, nextPress.header.dwSize, false, true);
    ESC_EXPECT(nextPress.data.keyboard.VKey == VK_ESCAPE);
    ESC_EXPECT(!guard.SuppressMessage(WM_CHAR, VK_ESCAPE, 0, true));
    auto nextRelease = Keyboard(VK_ESCAPE, true);
    guard.FilterRawPacket(&nextRelease, nextRelease.header.dwSize, false, false);
    ESC_EXPECT(nextRelease.data.keyboard.VKey == VK_ESCAPE);
    ESC_EXPECT(!guard.SuppressMessage(WM_KEYUP, VK_ESCAPE, repeat, false));

    // 消息和原始输入可晚于物理释放，直到下一次按下才交还游戏。
    // Messages and raw packets can lag release. Resume on a new press.
    guard.Arm(true);
    ESC_EXPECT(guard.SuppressState(false));
    ESC_EXPECT(guard.SuppressMessage(WM_KEYDOWN, VK_ESCAPE, repeat, false));
    ESC_EXPECT(guard.SuppressState(false));
    auto delayed=Keyboard(VK_ESCAPE);
    guard.FilterRawPacket(&delayed,delayed.header.dwSize,false,false);
    ESC_EXPECT(delayed.data.keyboard.VKey==0);
    ESC_EXPECT(!guard.SuppressMessage(WM_KEYDOWN, VK_ESCAPE, 0, true));

    // 原始缓冲区含非固定长度 HID、Esc、鼠标和其他键；只改 Esc，不改变数量或布局。
    // A raw buffer mixes variable-length HID, Esc, mouse and another key; only Esc changes, with count and layout preserved.
    alignas(RAWINPUT) std::array<std::uint8_t, 512> buffer{};
    std::size_t used = 0;
    auto append = [&](const RAWINPUT& packet) {
        const std::size_t offset = used;
        std::memcpy(buffer.data() + used, &packet, packet.header.dwSize);
        used += (packet.header.dwSize + sizeof(void*) - 1) & ~(sizeof(void*) - 1);
        return offset;
    };
    RAWINPUT hid{};
    hid.header.dwType = RIM_TYPEHID;
    hid.header.dwSize = offsetof(RAWINPUT, data.hid.bRawData) + 3;
    hid.data.hid.dwSizeHid = 3;
    hid.data.hid.dwCount = 1;
    std::memset(hid.data.hid.bRawData, 0x5a, 3);
    const auto hidOffset = append(hid);
    const auto escapeOffset = append(Keyboard(VK_ESCAPE));
    RAWINPUT mouse{};
    mouse.header.dwType = RIM_TYPEMOUSE;
    mouse.header.dwSize = sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE);
    mouse.data.mouse.lLastX = 17;
    const auto mouseOffset = append(mouse);
    const auto otherOffset = append(Keyboard('A'));
    const auto before = buffer;
    guard.Arm(true);
    ESC_EXPECT(guard.FilterRawBuffer(buffer.data(), used, 4, false, true) == 4);
    ESC_EXPECT(reinterpret_cast<RAWINPUT*>(buffer.data() + escapeOffset)->data.keyboard.VKey == 0);
    ESC_EXPECT(std::memcmp(buffer.data() + hidOffset, before.data() + hidOffset, hid.header.dwSize) == 0);
    ESC_EXPECT(std::memcmp(buffer.data() + mouseOffset, before.data() + mouseOffset, mouse.header.dwSize) == 0);
    ESC_EXPECT(reinterpret_cast<RAWINPUT*>(buffer.data() + otherOffset)->data.keyboard.VKey == 'A');
    ESC_EXPECT(guard.FilterRawBuffer(buffer.data(), used, 4, true, true) == 0);
    ESC_EXPECT(guard.FilterRawBuffer(nullptr, 0, 12, false, true) == 12);
    ESC_EXPECT(guard.FilterRawBuffer(buffer.data(), used, static_cast<UINT>(-1), false, true) == static_cast<UINT>(-1));

    // 一个原始批次里的旧重复、释放、新按下按顺序处理，避免整批丢弃下一次合法 Esc。
    // Process old repeat, release and new press in one raw batch in order, without discarding the next legitimate Esc.
    used = 0;
    const auto oldOffset = append(Keyboard(VK_ESCAPE));
    const auto upOffset = append(Keyboard(VK_ESCAPE, true));
    const auto newOffset = append(Keyboard(VK_ESCAPE));
    guard.Arm(true);
    ESC_EXPECT(guard.FilterRawBuffer(buffer.data(), used, 3, false, true) == 3);
    ESC_EXPECT(reinterpret_cast<RAWINPUT*>(buffer.data() + oldOffset)->data.keyboard.VKey == 0);
    ESC_EXPECT(reinterpret_cast<RAWINPUT*>(buffer.data() + upOffset)->data.keyboard.VKey == 0);
    ESC_EXPECT(reinterpret_cast<RAWINPUT*>(buffer.data() + newOffset)->data.keyboard.VKey == VK_ESCAPE);

    // 快速新按键可能已在读取批次前松开；raw break 后的 make 仍属于新周期。
    // A quick new tap may already be released before the batch is read; a make after raw break still starts a new cycle.
    used = 0;
    append(Keyboard(VK_ESCAPE));
    append(Keyboard(VK_ESCAPE, true));
    const auto quickOffset = append(Keyboard(VK_ESCAPE));
    const auto quickUpOffset = append(Keyboard(VK_ESCAPE, true));
    guard.Arm(true);
    ESC_EXPECT(guard.FilterRawBuffer(buffer.data(), used, 4, false, false) == 4);
    ESC_EXPECT(reinterpret_cast<RAWINPUT*>(buffer.data() + quickOffset)->data.keyboard.VKey == VK_ESCAPE);
    ESC_EXPECT(reinterpret_cast<RAWINPUT*>(buffer.data() + quickUpOffset)->data.keyboard.VKey == VK_ESCAPE);

    // 只观察到物理释放后，新按下也可先由 raw 入口抵达，不依赖窗口消息顺序。
    // After physical release, the next press may reach raw input first without depending on window-message ordering.
    guard.Arm(true);
    guard.ObservePhysical(false);
    auto rawFirst = Keyboard(VK_ESCAPE);
    guard.FilterRawPacket(&rawFirst, rawFirst.header.dwSize, false, true);
    ESC_EXPECT(rawFirst.data.keyboard.VKey == VK_ESCAPE);

    // 关闭后两次采样之间完成的新轻按也必须放行，排队的重复仍会被隔离。
    // Pass a new tap completed between samples while still isolating queued repeats.
    guard.Arm(false);
    ESC_EXPECT(guard.SuppressMessage(WM_KEYDOWN, VK_ESCAPE, repeat, false));
    ESC_EXPECT(!guard.SuppressMessage(WM_KEYDOWN, VK_ESCAPE, 0, false));
    ESC_EXPECT(!guard.SuppressMessage(WM_KEYUP, VK_ESCAPE, repeat, false));
    std::array<BYTE, 256> openKeys;
    openKeys.fill(0x81);
    guard.FilterKeyboardState(openKeys.data(), true, false);
    for (const auto key : openKeys) ESC_EXPECT(key == 0);
    guard.Arm(true);
    guard.Reset();
    ESC_EXPECT(!guard.SuppressState(true));

    // 重复按键跨过捕获、编辑和失焦边界也不能产生第二次返回。
    // Repeats across capture, editing and focus transitions must never trigger a second Back.
    auto& input = cmm::OverlayInput::Instance();
    input.Reset();
    input.SetToggleBindings("Escape", "");
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_ESCAPE, 1);
    ESC_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::BackOrClose);
    input.HandleWin32Message(nullptr, WM_KILLFOCUS, 0, 0);
    input.HandleWin32Message(nullptr, WM_SYSKEYDOWN, VK_ESCAPE, repeat);
    ESC_EXPECT(input.ConsumePendingActions().empty());
    input.HandleWin32Message(nullptr, WM_KEYUP, VK_ESCAPE, repeat);
    input.HandleWin32Message(nullptr, WM_SYSKEYDOWN, VK_ESCAPE, 1);
    ESC_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::BackOrClose);
    ESC_EXPECT(input.ConsumePendingActions().empty());
    input.SetToggleBindings("MouseX1", "");
    ESC_EXPECT(input.HandleWin32Message(nullptr, WM_XBUTTONDOWN, MAKEWPARAM(0, XBUTTON1), 0));
    ESC_EXPECT(input.ConsumePendingAction() == cmm::OverlayAction::ToggleOpen);
    input.HandleWin32Message(nullptr, WM_XBUTTONUP, MAKEWPARAM(0, XBUTTON1), 0);
    ESC_EXPECT(input.ConsumePendingActions().empty());
    input.SetToggleBindings("F5", "Back,LeftShoulder");
    input.Reset();

    std::printf("[PASS] TestCloseEscapeIsolation\n");
    return 0;
}

namespace {

RAWINPUT Mouse(USHORT buttons, LONG dx = 0) {
    RAWINPUT packet{};
    packet.header.dwType = RIM_TYPEMOUSE;
    packet.header.dwSize = sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE);
    packet.data.mouse.usButtonFlags = buttons;
    packet.data.mouse.lLastX = dx;
    return packet;
}

}

int TestHeldReleaseAndCloseGuards() {
    using cmm::CloseEscapeGuard;
    using cmm::ClosePadGuard;
    using cmm::HeldGameInput;
    constexpr LPARAM repeat = static_cast<LPARAM>(std::uintptr_t{1} << 30);
    constexpr LPARAM extended = static_cast<LPARAM>(std::uintptr_t{1} << 24);

    // 打开菜单前按住 W 与鼠标键：打开期间它们的释放消息仍交给游戏，菜单内新按的键不放行释放。
    // W and mouse buttons held before the menu opened: their release messages still reach the game while it is open;
    // keys pressed inside the menu get no release.
    HeldGameInput held;
    held.ObserveMessage(WM_KEYDOWN, 'W', 0);
    held.ObserveMessage(WM_KEYDOWN, VK_CONTROL, extended);
    held.ObserveMessage(WM_LBUTTONDOWN, MK_LBUTTON, 0);
    held.ObserveMessage(WM_XBUTTONDOWN, MAKEWPARAM(0, XBUTTON2), 0);
    ESC_EXPECT(held.IsHeldRelease(WM_KEYUP, 'W', 0));
    ESC_EXPECT(held.IsHeldRelease(WM_SYSKEYUP, 'W', 0));
    ESC_EXPECT(!held.IsHeldRelease(WM_KEYDOWN, 'W', repeat));
    ESC_EXPECT(!held.IsHeldRelease(WM_KEYUP, 'A', 0));
    ESC_EXPECT(held.IsHeldRelease(WM_KEYUP, VK_CONTROL, extended));
    ESC_EXPECT(!held.IsHeldRelease(WM_KEYUP, VK_CONTROL, 0));
    ESC_EXPECT(held.IsHeldRelease(WM_LBUTTONUP, 0, 0));
    ESC_EXPECT(!held.IsHeldRelease(WM_RBUTTONUP, 0, 0));
    ESC_EXPECT(held.IsHeldRelease(WM_XBUTTONUP, MAKEWPARAM(0, XBUTTON2), 0));
    ESC_EXPECT(!held.IsHeldRelease(WM_XBUTTONUP, MAKEWPARAM(0, XBUTTON1), 0));
    ESC_EXPECT(!held.IsHeldRelease(WM_MOUSEMOVE, 0, 0));
    // 转发给游戏后即解除；之后菜单内的同一键再次释放不再放行。
    // Once forwarded it is cleared; a later release of the same key inside the menu no longer passes.
    held.ObserveMessage(WM_KEYUP, 'W', 0);
    held.ObserveMessage(WM_LBUTTONUP, 0, 0);
    ESC_EXPECT(!held.IsHeldRelease(WM_KEYUP, 'W', 0));
    ESC_EXPECT(!held.IsHeldRelease(WM_LBUTTONUP, 0, 0));

    // 原始输入：只保留游戏见过按下的 break 与鼠标键释放标志，其余清零。
    // Raw input: only breaks and mouse button-up flags of presses the game saw survive; everything else is zeroed.
    auto down = Keyboard('W');
    held.ObserveRaw(&down, down.header.dwSize);
    auto leftDown = Mouse(RI_MOUSE_LEFT_BUTTON_DOWN, 3);
    held.ObserveRaw(&leftDown, leftDown.header.dwSize);
    auto rawRepeat = Keyboard('W');
    ESC_EXPECT(!held.FilterSuppressedRaw(&rawRepeat, rawRepeat.header.dwSize));
    ESC_EXPECT(rawRepeat.data.keyboard.VKey == 0);
    auto menuKeyUp = Keyboard('A', true);
    ESC_EXPECT(!held.HasHeldRawRelease(&menuKeyUp, menuKeyUp.header.dwSize));
    ESC_EXPECT(!held.FilterSuppressedRaw(&menuKeyUp, menuKeyUp.header.dwSize));
    ESC_EXPECT(menuKeyUp.data.keyboard.VKey == 0);
    auto rawUp = Keyboard('W', true);
    ESC_EXPECT(held.HasHeldRawRelease(&rawUp, rawUp.header.dwSize));
    ESC_EXPECT(rawUp.data.keyboard.VKey == 'W');
    ESC_EXPECT(held.FilterSuppressedRaw(&rawUp, rawUp.header.dwSize));
    ESC_EXPECT(rawUp.data.keyboard.VKey == 'W' && (rawUp.data.keyboard.Flags & RI_KEY_BREAK) != 0);
    auto secondUp = Keyboard('W', true);
    ESC_EXPECT(!held.FilterSuppressedRaw(&secondUp, secondUp.header.dwSize));
    ESC_EXPECT(secondUp.data.keyboard.VKey == 0);
    auto mouseUp = Mouse(RI_MOUSE_LEFT_BUTTON_UP | RI_MOUSE_RIGHT_BUTTON_UP | RI_MOUSE_WHEEL, 9);
    ESC_EXPECT(held.FilterSuppressedRaw(&mouseUp, mouseUp.header.dwSize));
    ESC_EXPECT(mouseUp.data.mouse.usButtonFlags == RI_MOUSE_LEFT_BUTTON_UP && mouseUp.data.mouse.lLastX == 0);
    auto moveOnly = Mouse(0, 12);
    ESC_EXPECT(!held.FilterSuppressedRaw(&moveOnly, moveOnly.header.dwSize));
    ESC_EXPECT(moveOnly.data.mouse.lLastX == 0);

    // 缓冲读取：有待放行的释放时保持数量与布局，其余记录清零；没有时仍整批返回 0。
    // Buffered reads: with a pending release, count and layout are kept and other records zeroed; otherwise 0 as before.
    alignas(RAWINPUT) std::array<std::uint8_t, 512> buffer{};
    std::size_t used = 0;
    auto append = [&](const RAWINPUT& packet) {
        const std::size_t offset = used;
        std::memcpy(buffer.data() + used, &packet, packet.header.dwSize);
        used += (packet.header.dwSize + sizeof(void*) - 1) & ~(sizeof(void*) - 1);
        return offset;
    };
    auto sDown = Keyboard('S');
    held.ObserveRaw(&sDown, sDown.header.dwSize);
    const auto moveOffset = append(Mouse(0, 7));
    const auto otherOffset = append(Keyboard('A'));
    const auto releaseOffset = append(Keyboard('S', true));
    ESC_EXPECT(held.FilterSuppressedRawBuffer(buffer.data(), used, 3) == 3);
    ESC_EXPECT(reinterpret_cast<RAWINPUT*>(buffer.data() + moveOffset)->data.mouse.lLastX == 0);
    ESC_EXPECT(reinterpret_cast<RAWINPUT*>(buffer.data() + otherOffset)->data.keyboard.VKey == 0);
    ESC_EXPECT(reinterpret_cast<RAWINPUT*>(buffer.data() + releaseOffset)->data.keyboard.VKey == 'S');
    used = 0;
    append(Keyboard('S', true));
    append(Mouse(0, 4));
    ESC_EXPECT(held.FilterSuppressedRawBuffer(buffer.data(), used, 2) == 0);
    // 角色操作模式保留键盘，丢弃同一批中的鼠标移动和按下。
    // Character control preserves keyboard packets while filtering mouse movement and presses in the same batch.
    used = 0;
    const auto walk = append(Keyboard('W'));
    const auto click = append(Mouse(RI_MOUSE_LEFT_BUTTON_DOWN, 7));
    ESC_EXPECT(held.FilterSuppressedRawBuffer(buffer.data(), used, 2, true) == 2);
    ESC_EXPECT(reinterpret_cast<RAWINPUT*>(buffer.data() + walk)->data.keyboard.VKey == 'W');
    ESC_EXPECT(reinterpret_cast<RAWINPUT*>(buffer.data() + click)->data.mouse.usButtonFlags == 0);
    ESC_EXPECT(reinterpret_cast<RAWINPUT*>(buffer.data() + click)->data.mouse.lLastX == 0);
    auto walkUp = Keyboard('W', true);
    ESC_EXPECT(held.FilterSuppressedRaw(&walkUp, walkUp.header.dwSize));
    // 关闭后的缓冲读取记录按下与释放。
    // Buffered reads after closing record presses and releases.
    used = 0;
    append(Keyboard('D'));
    append(Mouse(RI_MOUSE_RIGHT_BUTTON_DOWN));
    held.ObserveRawBuffer(buffer.data(), used, 2);
    auto dUp = Keyboard('D', true);
    ESC_EXPECT(held.HasHeldRawRelease(&dUp, dUp.header.dwSize));
    auto rightUp = Mouse(RI_MOUSE_RIGHT_BUTTON_UP);
    ESC_EXPECT(held.HasHeldRawRelease(&rightUp, rightUp.header.dwSize));
    held.Reset();
    ESC_EXPECT(!held.HasHeldRawRelease(&dUp, dUp.header.dwSize));

    // 用开关键（F5）关闭后持续按住：重复与释放都被隔离，其他键、Esc 和同码字符不受影响；松开后的新按下放行。
    // Holding the toggle key (F5) after closing: repeats and the release are isolated while other keys, Esc and a character
    // with the same code are untouched; a fresh press after release passes.
    CloseEscapeGuard toggle;
    toggle.Arm(true, VK_F5);
    ESC_EXPECT(toggle.Key() == VK_F5);
    for (int sample = 0; sample < 3; ++sample) {
        ESC_EXPECT(toggle.SuppressState(true));
        ESC_EXPECT(toggle.SuppressMessage(WM_KEYDOWN, VK_F5, repeat, true));
        ESC_EXPECT(!toggle.SuppressMessage(WM_KEYDOWN, VK_ESCAPE, 0, true));
        ESC_EXPECT(!toggle.SuppressMessage(WM_CHAR, VK_F5, 0, true));
        auto f5 = Keyboard(VK_F5);
        toggle.FilterRawPacket(&f5, f5.header.dwSize, false, true);
        ESC_EXPECT(f5.data.keyboard.VKey == 0);
        auto esc = Keyboard(VK_ESCAPE);
        toggle.FilterRawPacket(&esc, esc.header.dwSize, false, true);
        ESC_EXPECT(esc.data.keyboard.VKey == VK_ESCAPE);
        std::array<BYTE, 256> keys{};
        keys[VK_F5] = 0x80;
        keys[VK_ESCAPE] = 0x80;
        toggle.FilterKeyboardState(keys.data(), false, true);
        ESC_EXPECT(keys[VK_F5] == 0 && keys[VK_ESCAPE] == 0x80);
    }
    ESC_EXPECT(toggle.SuppressMessage(WM_KEYUP, VK_F5, repeat, false));
    auto f5Up = Keyboard(VK_F5, true);
    toggle.FilterRawPacket(&f5Up, f5Up.header.dwSize, false, false);
    ESC_EXPECT(f5Up.data.keyboard.VKey == 0);
    ESC_EXPECT(!toggle.SuppressState(true));
    ESC_EXPECT(!toggle.SuppressMessage(WM_KEYDOWN, VK_F5, 0, true));
    toggle.Reset();
    ESC_EXPECT(!toggle.SuppressMessage(WM_KEYDOWN, VK_F5, repeat, true));

    // 手柄 B 或 LB+Back 关闭后仍按住：游戏看不到这些键直到各自松开，其他键与其他手柄照常。
    // Gamepad B or LB+Back still held after closing: the game sees none of them until each is released; other buttons
    // and other controllers are unaffected.
    ClosePadGuard pad;
    XINPUT_GAMEPAD closing{};
    closing.wButtons = XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_BACK;
    closing.bLeftTrigger = 255;
    pad.Arm(0, closing);
    pad.Arm(1, XINPUT_GAMEPAD{});
    ESC_EXPECT(pad.Active());
    XINPUT_GAMEPAD frame = closing;
    frame.wButtons |= XINPUT_GAMEPAD_A;
    frame.sThumbLX = 1234;
    pad.Filter(0, frame);
    ESC_EXPECT(frame.wButtons == XINPUT_GAMEPAD_A && frame.bLeftTrigger == 0 && frame.sThumbLX == 1234);
    XINPUT_GAMEPAD other = closing;
    pad.Filter(1, other);
    ESC_EXPECT(other.wButtons == closing.wButtons && other.bLeftTrigger == 255);
    // 先松开 B：B 再次按下即放行，仍按住的 LB+Back 继续隔离。
    // Release B first: pressing B again passes while LB+Back, still held, stay isolated.
    XINPUT_GAMEPAD releasedB = closing;
    releasedB.wButtons = XINPUT_GAMEPAD_LEFT_SHOULDER | XINPUT_GAMEPAD_BACK;
    pad.Observe(0, releasedB);
    frame = closing;
    pad.Filter(0, frame);
    ESC_EXPECT(frame.wButtons == XINPUT_GAMEPAD_B && frame.bLeftTrigger == 0);
    XINPUT_GAMEPAD idle{};
    pad.Filter(0, idle);
    ESC_EXPECT(!pad.Active());
    frame = closing;
    pad.Filter(0, frame);
    ESC_EXPECT(frame.wButtons == closing.wButtons && frame.bLeftTrigger == 255);
    pad.Arm(2, closing);
    pad.Reset();
    ESC_EXPECT(!pad.Active());
    pad.Filter(4, frame);

    std::printf("[PASS] TestHeldReleaseAndCloseGuards\n");
    return 0;
}
