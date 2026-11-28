#include "overlay/cmm_close_escape_guard.h"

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
    guard.Arm(100, true);
    for (const auto now : {101ull, 351ull, 10000ull}) {
        ESC_EXPECT(guard.SuppressState(now, true));
        ESC_EXPECT(guard.SuppressMessage(WM_KEYDOWN, VK_ESCAPE, repeat, now, true));
        ESC_EXPECT(guard.SuppressMessage(WM_SYSKEYDOWN, VK_ESCAPE, repeat, now, true));
        ESC_EXPECT(guard.SuppressMessage(WM_CHAR, VK_ESCAPE, 0, now, true));
        ESC_EXPECT(!guard.SuppressMessage(WM_KEYDOWN, 'A', 0, now, true));
        auto packet = Keyboard(VK_ESCAPE);
        guard.FilterRawPacket(&packet, packet.header.dwSize, false, now, true);
        ESC_EXPECT(packet.data.keyboard.VKey == 0 && packet.data.keyboard.MakeCode == 0);
        std::array<BYTE, 256> keys{};
        keys[VK_ESCAPE] = 0x81;
        keys['A'] = 0x80;
        guard.FilterKeyboardState(keys.data(), false, now, true);
        ESC_EXPECT(keys[VK_ESCAPE] == 0 && keys['A'] == 0x80);
    }

    // 不同通道可能晚到：先见窗口释放，随后原始重复与原始释放都应吞掉。
    // Channels can arrive late: after window release, queued raw repeats and raw release must still be swallowed.
    ESC_EXPECT(guard.SuppressMessage(WM_KEYUP, VK_ESCAPE, repeat, 10001, false));
    auto lateRepeat = Keyboard(VK_ESCAPE);
    guard.FilterRawPacket(&lateRepeat, lateRepeat.header.dwSize, false, 10002, false);
    ESC_EXPECT(lateRepeat.data.keyboard.VKey == 0);
    auto release = Keyboard(VK_ESCAPE, true);
    guard.FilterRawPacket(&release, release.header.dwSize, false, 10003, false);
    ESC_EXPECT(release.data.keyboard.VKey == 0);
    ESC_EXPECT(guard.SuppressMessage(WM_SYSCHAR, VK_ESCAPE, 0, 10004, false));

    // 同一尾窗内的新按下无需等计时结束；状态、窗口消息和原始输入一致放行。
    // A new press within the tail need not wait for the timer; state, window messages and raw input all pass.
    ESC_EXPECT(!guard.SuppressState(10005, true));
    ESC_EXPECT(!guard.SuppressMessage(WM_KEYDOWN, VK_ESCAPE, 0, 10005, true));
    auto nextPress = Keyboard(VK_ESCAPE);
    guard.FilterRawPacket(&nextPress, nextPress.header.dwSize, false, 10005, true);
    ESC_EXPECT(nextPress.data.keyboard.VKey == VK_ESCAPE);
    ESC_EXPECT(!guard.SuppressMessage(WM_CHAR, VK_ESCAPE, 0, 10006, true));
    auto nextRelease = Keyboard(VK_ESCAPE, true);
    guard.FilterRawPacket(&nextRelease, nextRelease.header.dwSize, false, 10007, false);
    ESC_EXPECT(nextRelease.data.keyboard.VKey == VK_ESCAPE);
    ESC_EXPECT(!guard.SuppressMessage(WM_KEYUP, VK_ESCAPE, repeat, 10007, false));

    // 没有窗口释放消息也可用物理释放收尾；重复查询不能无限延长尾窗。
    // Physical release finishes isolation even without a window key-up; repeated queries cannot extend the tail forever.
    guard.Arm(20000, true);
    ESC_EXPECT(guard.SuppressState(22000, false));
    ESC_EXPECT(guard.SuppressMessage(WM_KEYDOWN, VK_ESCAPE, repeat, 22001, false));
    ESC_EXPECT(guard.SuppressState(22079, false));
    ESC_EXPECT(!guard.SuppressState(22080, false));
    ESC_EXPECT(guard.SuppressQueuedState(23000,false));
    ESC_EXPECT(guard.SuppressMessage(WM_KEYDOWN,VK_ESCAPE,repeat,23001,false));
    auto delayed=Keyboard(VK_ESCAPE);
    guard.FilterRawPacket(&delayed,delayed.header.dwSize,false,23002,false);
    ESC_EXPECT(delayed.data.keyboard.VKey==0);
    ESC_EXPECT(!guard.SuppressMessage(WM_KEYDOWN, VK_ESCAPE, 0, 23003, true));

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
    guard.Arm(30000, true);
    ESC_EXPECT(guard.FilterRawBuffer(buffer.data(), used, 4, false, 31000, true) == 4);
    ESC_EXPECT(reinterpret_cast<RAWINPUT*>(buffer.data() + escapeOffset)->data.keyboard.VKey == 0);
    ESC_EXPECT(std::memcmp(buffer.data() + hidOffset, before.data() + hidOffset, hid.header.dwSize) == 0);
    ESC_EXPECT(std::memcmp(buffer.data() + mouseOffset, before.data() + mouseOffset, mouse.header.dwSize) == 0);
    ESC_EXPECT(reinterpret_cast<RAWINPUT*>(buffer.data() + otherOffset)->data.keyboard.VKey == 'A');
    ESC_EXPECT(guard.FilterRawBuffer(buffer.data(), used, 4, true, 31001, true) == 0);
    ESC_EXPECT(guard.FilterRawBuffer(nullptr, 0, 12, false, 31001, true) == 12);
    ESC_EXPECT(guard.FilterRawBuffer(buffer.data(), used, static_cast<UINT>(-1), false, 31001, true) == static_cast<UINT>(-1));

    // 一个原始批次里的旧重复、释放、新按下按顺序处理，避免整批丢弃下一次合法 Esc。
    // Process old repeat, release and new press in one raw batch in order, without discarding the next legitimate Esc.
    used = 0;
    const auto oldOffset = append(Keyboard(VK_ESCAPE));
    const auto upOffset = append(Keyboard(VK_ESCAPE, true));
    const auto newOffset = append(Keyboard(VK_ESCAPE));
    guard.Arm(40000, true);
    ESC_EXPECT(guard.FilterRawBuffer(buffer.data(), used, 3, false, 41000, true) == 3);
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
    guard.Arm(42000, true);
    ESC_EXPECT(guard.FilterRawBuffer(buffer.data(), used, 4, false, 43000, false) == 4);
    ESC_EXPECT(reinterpret_cast<RAWINPUT*>(buffer.data() + quickOffset)->data.keyboard.VKey == VK_ESCAPE);
    ESC_EXPECT(reinterpret_cast<RAWINPUT*>(buffer.data() + quickUpOffset)->data.keyboard.VKey == VK_ESCAPE);

    // 只观察到物理释放后，新按下也可先由 raw 入口抵达，不依赖窗口消息顺序。
    // After physical release, the next press may reach raw input first without depending on window-message ordering.
    guard.Arm(44000, true);
    guard.ObservePhysical(45000, false);
    auto rawFirst = Keyboard(VK_ESCAPE);
    guard.FilterRawPacket(&rawFirst, rawFirst.header.dwSize, false, 45001, true);
    ESC_EXPECT(rawFirst.data.keyboard.VKey == VK_ESCAPE);

    // 无按住键关闭时只有有界尾窗；卸载重置必须立即放行。
    // Closing without a held key creates only a bounded tail; teardown reset must immediately pass input.
    guard.Arm(50000, false);
    ESC_EXPECT(guard.SuppressState(50001, false));
    ESC_EXPECT(!guard.SuppressState(50080, false));
    // 轮询已关闭菜单但窗口消息延迟超过尾窗时，原来的首次按下不能被误认作新 Esc。
    // If polling closed the menu before window delivery, the delayed initial down must not become a new Esc after the tail.
    ESC_EXPECT(guard.SuppressMessage(WM_KEYDOWN,VK_ESCAPE,0,50100,false));
    ESC_EXPECT(guard.SuppressMessage(WM_KEYUP,VK_ESCAPE,repeat,50101,false));
    ESC_EXPECT(!guard.SuppressMessage(WM_KEYDOWN,VK_ESCAPE,0,50102,false));
    std::array<BYTE, 256> openKeys;
    openKeys.fill(0x81);
    guard.FilterKeyboardState(openKeys.data(), true, 50103, false);
    for (const auto key : openKeys) ESC_EXPECT(key == 0);
    guard.Arm(60000, true);
    guard.Reset();
    ESC_EXPECT(!guard.SuppressState(60001, true));
    std::printf("[PASS] TestCloseEscapeIsolation\n");
    return 0;
}
