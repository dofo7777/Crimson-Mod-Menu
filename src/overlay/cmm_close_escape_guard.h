#pragma once

#include <windows.h>
#include <Xinput.h>

#include <array>
#include <atomic>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace cmm {

// 关闭键隔离以释放为边界；短尾窗只处理已排队事件，绝不限制真实长按的屏蔽时长。
// Closing-key isolation ends at release; the short tail drains queued events and never limits suppression of a held key.
// 默认隔离 Esc；菜单开关键使用另一实例并在 Arm 时传入其虚拟键。
// Isolates Esc by default; the menu toggle key uses another instance whose virtual key is passed to Arm.
class CloseEscapeGuard {
public:
    static constexpr std::uint64_t kQueueTailMs = 80;

    void Arm(std::uint64_t now, bool physicalDown, UINT key = VK_ESCAPE) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_key.store(key, std::memory_order_release);
        m_active = true;
        m_waitRelease = physicalDown;
        m_tailUntil = physicalDown ? 0 : now + kQueueTailMs;
        m_physicalDown = physicalDown;
        m_newPhysicalPress = false;
        m_windowNextPress = false;
        m_windowReleased = false;
        m_rawNextPress = false;
        m_rawReleased = false;
    }

    void Reset() {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_active = false;
    }

    UINT Key() const noexcept { return m_key.load(std::memory_order_acquire); }

    void ObservePhysical(std::uint64_t now, bool down) {
        std::lock_guard<std::mutex> lock(m_mutex);
        ObserveLocked(now, down);
    }

    bool SuppressState(std::uint64_t now, bool physicalDown) {
        std::lock_guard<std::mutex> lock(m_mutex);
        ObserveLocked(now, physicalDown);
        return m_active && !m_newPhysicalPress && !m_windowNextPress && !m_rawNextPress && (m_waitRelease || now<m_tailUntil);
    }

    // 队列状态可能比物理释放晚很多帧；没有新按下证据时，旧 Esc 高位不因超时而放行。
    // Queued state can lag physical release by many frames; old Esc high bits never pass on timeout without evidence of a new press.
    bool SuppressQueuedState(std::uint64_t now, bool physicalDown) {
        std::lock_guard<std::mutex> lock(m_mutex);
        ObserveLocked(now,physicalDown);
        return m_active && !m_newPhysicalPress && !m_windowNextPress && !m_rawNextPress;
    }

    bool SuppressMessage(UINT message, WPARAM key, LPARAM flags,
                         std::uint64_t now, bool physicalDown) {
        if (key != Key()) return false;
        const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
        const bool up = message == WM_KEYUP || message == WM_SYSKEYUP;
        // 只有 Esc 的字符码等于其虚拟键；其他键的 WM_CHAR 参数是字符而不是虚拟键。
        // Only Esc has a character code equal to its virtual key; WM_CHAR of other keys carries a character, not a virtual key.
        const bool character = (message == WM_CHAR || message == WM_SYSCHAR) && key == VK_ESCAPE;
        if (!down && !up && !character) return false;
        std::lock_guard<std::mutex> lock(m_mutex);
        ObserveLocked(now, physicalDown);
        if (!m_active || m_windowNextPress) return false;
        if (up) {
            m_windowReleased = true;
            ReleaseLocked(now);
            return true;
        }
        // 消息 bit30 能区分旧按键自动重复与释放后的新一次按下。
        // Message bit 30 distinguishes repeats of the old key from a fresh press after release.
        if (down && (static_cast<std::uintptr_t>(flags) & (std::uintptr_t{1} << 30)) == 0 && !m_waitRelease &&
            (m_windowReleased || m_newPhysicalPress || m_rawNextPress)) {
            m_windowNextPress = true;
            return false;
        }
        return true;
    }

    void FilterKeyboardState(BYTE* keys, bool suppressAll, std::uint64_t now, bool physicalDown) {
        if (!keys) return;
        const bool escape = SuppressQueuedState(now, physicalDown);
        if (suppressAll) std::memset(keys, 0, 256);
        else if (escape) keys[Key() & 0xFF] = 0;
    }

    void FilterRawPacket(void* data, std::size_t bytes, bool suppressAll,
                         std::uint64_t now, bool physicalDown) {
        std::lock_guard<std::mutex> lock(m_mutex);
        ObserveLocked(now, physicalDown);
        FilterPacketLocked(data, bytes, suppressAll, now);
    }

    UINT FilterRawBuffer(void* data, std::size_t bytes, UINT count, bool suppressAll,
                         std::uint64_t now, bool physicalDown) {
        if (!data || count == static_cast<UINT>(-1)) return count;
        std::lock_guard<std::mutex> lock(m_mutex);
        ObserveLocked(now, physicalDown);
        if (suppressAll) return 0;
        auto* cursor = static_cast<std::uint8_t*>(data);
        for (UINT i = 0; i < count && bytes >= sizeof(RAWINPUTHEADER); ++i) {
            auto* raw = reinterpret_cast<RAWINPUT*>(cursor);
            const std::size_t size = raw->header.dwSize;
            if (size < sizeof(RAWINPUTHEADER) || size > bytes) break;
            FilterPacketLocked(raw, size, false, now);
            // NEXTRAWINPUTBLOCK 使用指针大小对齐；可变长 HID 后的键盘记录也必须逐条检查。
            // NEXTRAWINPUTBLOCK uses pointer-size alignment; keyboard records after variable-length HID must also be inspected.
            const std::size_t step = (size + sizeof(void*) - 1) & ~(sizeof(void*) - 1);
            if (step > bytes) break;
            cursor += step;
            bytes -= step;
        }
        return count;
    }

private:
    void ReleaseLocked(std::uint64_t now) {
        if (m_waitRelease) {
            m_waitRelease = false;
            m_tailUntil = now + kQueueTailMs;
        }
    }

    void ObserveLocked(std::uint64_t now, bool down) {
        if (!m_active) return;
        if (m_waitRelease && !down) ReleaseLocked(now);
        else if (!m_waitRelease && down && !m_physicalDown) m_newPhysicalPress = true;
        m_physicalDown = down;
    }

    void FilterPacketLocked(void* data, std::size_t bytes, bool suppressAll, std::uint64_t now) {
        if (!data || bytes < sizeof(RAWINPUTHEADER)) return;
        auto* raw = static_cast<RAWINPUT*>(data);
        if (raw->header.dwSize < sizeof(RAWINPUTHEADER) || raw->header.dwSize > bytes) return;
        bytes = raw->header.dwSize;
        if (raw->header.dwType == RIM_TYPEKEYBOARD && bytes >= offsetof(RAWINPUT, data.keyboard) + sizeof(RAWKEYBOARD)) {
            bool suppress = suppressAll;
            if (!suppress && raw->data.keyboard.VKey == Key() && m_active && !m_rawNextPress) {
                const bool released = (raw->data.keyboard.Flags & RI_KEY_BREAK) != 0;
                if (released) {
                    m_rawReleased = true;
                    ReleaseLocked(now);
                    suppress = true;
                } else if (m_rawReleased || m_windowNextPress || m_newPhysicalPress) {
                    m_rawNextPress = true;
                } else {
                    suppress = true;
                }
            }
            if (suppress) std::memset(&raw->data.keyboard, 0, sizeof(RAWKEYBOARD));
        } else if (suppressAll && raw->header.dwType == RIM_TYPEMOUSE && bytes >= offsetof(RAWINPUT, data.mouse) + sizeof(RAWMOUSE)) {
            std::memset(&raw->data.mouse, 0, sizeof(RAWMOUSE));
        } else if (suppressAll && raw->header.dwType == RIM_TYPEHID && bytes > offsetof(RAWINPUT, data.hid.bRawData)) {
            std::memset(raw->data.hid.bRawData, 0, bytes - offsetof(RAWINPUT, data.hid.bRawData));
        }
    }

    std::mutex m_mutex;
    bool m_active = false;
    bool m_waitRelease = false;
    bool m_physicalDown = false;
    bool m_newPhysicalPress = false;
    bool m_windowNextPress = false;
    bool m_windowReleased = false;
    bool m_rawNextPress = false;
    bool m_rawReleased = false;
    std::uint64_t m_tailUntil = 0;
    std::atomic<UINT> m_key{VK_ESCAPE};
};

// 菜单打开前游戏已收到按下的键鼠：菜单打开期间只放行它们的释放，避免关闭后游戏认为仍按住。
// Keys and buttons whose press reached the game before the menu opened: only their releases pass while the menu is open,
// so the game never keeps them held after closing.
class HeldGameInput {
public:
    // 记录实际交给游戏的窗口消息。
    // Record a window message that was actually delivered to the game.
    void ObserveMessage(UINT message, WPARAM wParam, LPARAM lParam) {
        bool down = false;
        const int id = MessageId(message, wParam, lParam, down);
        if (id < 0) return;
        std::lock_guard<std::mutex> lock(m_mutex);
        m_messageHeld.set(static_cast<std::size_t>(id), down);
    }

    // 是否为游戏见过按下的键或鼠标键的释放；菜单内按下的键，其释放仍被吞掉。
    // Whether this releases a key or button whose press the game saw; releases of presses made inside the menu stay swallowed.
    bool IsHeldRelease(UINT message, WPARAM wParam, LPARAM lParam) {
        bool down = false;
        const int id = MessageId(message, wParam, lParam, down);
        if (id < 0 || down) return false;
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_messageHeld.test(static_cast<std::size_t>(id));
    }

    // 不修改数据，判断原始记录是否含有待放行的释放。
    // Check without modifying whether a raw record contains a release that must pass.
    bool HasHeldRawRelease(const void* data, std::size_t bytes) {
        std::lock_guard<std::mutex> lock(m_mutex);
        return RawReleasesLocked(data, bytes, false);
    }

    // 菜单打开期间：保留已按住键鼠的释放，清零其余原始输入；返回是否保留了记录。
    // While the menu is open: keep releases of held keys and buttons, zero all other raw input; returns whether anything was kept.
    bool FilterSuppressedRaw(void* data, std::size_t bytes) {
        std::lock_guard<std::mutex> lock(m_mutex);
        return FilterSuppressedLocked(data, bytes);
    }

    // 缓冲读取没有保留任何释放时仍返回 0，与原先整批丢弃一致。
    // A buffered read that keeps no release still returns 0, as the previous drop-everything behaviour did.
    UINT FilterSuppressedRawBuffer(void* data, std::size_t bytes, UINT count) {
        if (!data || count == static_cast<UINT>(-1)) return count;
        std::lock_guard<std::mutex> lock(m_mutex);
        bool kept = false;
        ForEachRecord(data, bytes, count, [&](RAWINPUT* raw, std::size_t size) { kept |= FilterSuppressedLocked(raw, size); });
        return kept ? count : 0;
    }

    // 记录实际交给游戏的原始输入（在关闭键守卫过滤之后调用）。
    // Record raw input actually delivered to the game (called after the closing-key guards filtered it).
    void ObserveRaw(const void* data, std::size_t bytes) {
        std::lock_guard<std::mutex> lock(m_mutex);
        ObserveRawLocked(data, bytes);
    }

    void ObserveRawBuffer(void* data, std::size_t bytes, UINT count) {
        if (!data || count == static_cast<UINT>(-1)) return;
        std::lock_guard<std::mutex> lock(m_mutex);
        ForEachRecord(data, bytes, count, [&](RAWINPUT* raw, std::size_t size) { ObserveRawLocked(raw, size); });
    }

    void Reset() {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_messageHeld.reset();
        m_rawKeys.reset();
        m_rawButtons = 0;
    }

private:
    // 鼠标键在消息集合中位于键盘身份空间之后：左、右、中、X1、X2。
    // Mouse buttons follow the keyboard identity space in the message set: left, right, middle, X1, X2.
    // 键盘身份 = 虚拟键码 | 扩展位<<8 | 扫描码<<9，最大 0x1FFFF，按钮基址须超过它。
    // Keyboard identity = vk | extended<<8 | scan<<9, max 0x1FFFF, so the button base must exceed it.
    static constexpr std::size_t kButtonBase = 0x20000;
    static constexpr USHORT kRawDown[5] = {RI_MOUSE_LEFT_BUTTON_DOWN, RI_MOUSE_RIGHT_BUTTON_DOWN, RI_MOUSE_MIDDLE_BUTTON_DOWN,
                                           RI_MOUSE_BUTTON_4_DOWN, RI_MOUSE_BUTTON_5_DOWN};
    static constexpr USHORT kRawUp[5] = {RI_MOUSE_LEFT_BUTTON_UP, RI_MOUSE_RIGHT_BUTTON_UP, RI_MOUSE_MIDDLE_BUTTON_UP,
                                         RI_MOUSE_BUTTON_4_UP, RI_MOUSE_BUTTON_5_UP};

    static int MessageId(UINT message, WPARAM wParam, LPARAM lParam, bool& down) {
        switch (message) {
            case WM_KEYDOWN: case WM_SYSKEYDOWN: down = true; break;
            case WM_KEYUP: case WM_SYSKEYUP: down = false; break;
            case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: down = true; return static_cast<int>(kButtonBase);
            case WM_LBUTTONUP: down = false; return static_cast<int>(kButtonBase);
            case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK: down = true; return static_cast<int>(kButtonBase + 1);
            case WM_RBUTTONUP: down = false; return static_cast<int>(kButtonBase + 1);
            case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: down = true; return static_cast<int>(kButtonBase + 2);
            case WM_MBUTTONUP: down = false; return static_cast<int>(kButtonBase + 2);
            case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK: case WM_XBUTTONUP: {
                down = message != WM_XBUTTONUP;
                const WORD button = GET_XBUTTON_WPARAM(wParam);
                if (button == XBUTTON1) return static_cast<int>(kButtonBase + 3);
                if (button == XBUTTON2) return static_cast<int>(kButtonBase + 4);
                return -1;
            }
            default: return -1;
        }
        // 键身份同时纳入虚拟键码、扫描码与扩展位，左右 Shift 等键靠扫描码区分。
        // Key identity includes the VK code, scan code and extended bit, so left/right Shift are told apart.
        // 避免共享虚拟键码的键被映射成同一个按住条目，放错释放或造成游戏卡键。
        // Keys sharing a virtual key code can no longer collapse into one held entry and misroute releases.
        const bool extended = (static_cast<std::uintptr_t>(lParam) & (std::uintptr_t{1} << 24)) != 0;
        const std::uintptr_t scan = (static_cast<std::uintptr_t>(lParam) >> 16) & 0xFF;
        return static_cast<int>((wParam & 0xFF) | (extended ? 0x100 : 0) | (scan << 9));
    }

    static const RAWINPUT* ValidRaw(const void* data, std::size_t& bytes) {
        if (!data || bytes < sizeof(RAWINPUTHEADER)) return nullptr;
        const auto* raw = static_cast<const RAWINPUT*>(data);
        if (raw->header.dwSize < sizeof(RAWINPUTHEADER) || raw->header.dwSize > bytes) return nullptr;
        bytes = raw->header.dwSize;
        return raw;
    }

    static bool RawKeyboard(const RAWINPUT* raw, std::size_t bytes) {
        return raw->header.dwType == RIM_TYPEKEYBOARD && bytes >= offsetof(RAWINPUT, data.keyboard) + sizeof(RAWKEYBOARD);
    }

    static bool RawMouse(const RAWINPUT* raw, std::size_t bytes) {
        return raw->header.dwType == RIM_TYPEMOUSE && bytes >= offsetof(RAWINPUT, data.mouse) + sizeof(RAWMOUSE);
    }

    // 原始输入键身份同时纳入虚拟键码、MakeCode 与 E0/E1 标志，左右修饰键不再共用条目。
    // Raw key identity includes the VKey, MakeCode and E0/E1 flags, so left/right modifiers no longer share an entry.
    static std::size_t RawKeyId(const RAWKEYBOARD& keyboard) {
        return (keyboard.VKey & 0xFF) |
            ((keyboard.Flags & RI_KEY_E0) ? 0x100 : 0) |
            ((keyboard.Flags & RI_KEY_E1) ? 0x200 : 0) |
            (static_cast<std::size_t>(keyboard.MakeCode & 0xFF) << 10);
    }

    // 被清零的记录 VKey 为 0，不参与跟踪。
    // Zeroed records have VKey 0 and are not tracked.
    static bool TrackedKey(const RAWKEYBOARD& keyboard) { return keyboard.VKey != 0 && keyboard.VKey != 0xFF; }

    // 与 CloseEscapeGuard::FilterRawBuffer 相同的 NEXTRAWINPUTBLOCK 指针对齐遍历。
    // Same pointer-aligned NEXTRAWINPUTBLOCK walk as CloseEscapeGuard::FilterRawBuffer.
    template <typename Fn>
    static void ForEachRecord(void* data, std::size_t bytes, UINT count, Fn&& fn) {
        auto* cursor = static_cast<std::uint8_t*>(data);
        for (UINT i = 0; i < count && bytes >= sizeof(RAWINPUTHEADER); ++i) {
            auto* raw = reinterpret_cast<RAWINPUT*>(cursor);
            const std::size_t size = raw->header.dwSize;
            if (size < sizeof(RAWINPUTHEADER) || size > bytes) break;
            fn(raw, size);
            const std::size_t step = (size + sizeof(void*) - 1) & ~(sizeof(void*) - 1);
            if (step > bytes) break;
            cursor += step;
            bytes -= step;
        }
    }

    // 查找记录中已按住键鼠的释放；consume 时同时清除按住状态。
    // Find releases of held keys/buttons in a record; with consume, also clear their held state.
    bool RawReleasesLocked(const void* data, std::size_t bytes, bool consume, USHORT* buttonUps = nullptr) {
        const RAWINPUT* raw = ValidRaw(data, bytes);
        if (!raw) return false;
        if (RawKeyboard(raw, bytes)) {
            const RAWKEYBOARD& keyboard = raw->data.keyboard;
            if (!TrackedKey(keyboard) || (keyboard.Flags & RI_KEY_BREAK) == 0 || !m_rawKeys.test(RawKeyId(keyboard))) return false;
            if (consume) m_rawKeys.reset(RawKeyId(keyboard));
            return true;
        }
        if (!RawMouse(raw, bytes)) return false;
        USHORT ups = 0;
        for (unsigned i = 0; i < 5; ++i) {
            if ((raw->data.mouse.usButtonFlags & kRawUp[i]) && (m_rawButtons & (1u << i))) {
                ups = static_cast<USHORT>(ups | kRawUp[i]);
                if (consume) m_rawButtons = static_cast<std::uint8_t>(m_rawButtons & ~(1u << i));
            }
        }
        if (buttonUps) *buttonUps = ups;
        return ups != 0;
    }

    bool FilterSuppressedLocked(void* data, std::size_t bytes) {
        if (!ValidRaw(data, bytes)) return false;
        auto* raw = static_cast<RAWINPUT*>(data);
        USHORT ups = 0;
        const bool kept = RawReleasesLocked(raw, bytes, true, &ups);
        if (RawKeyboard(raw, bytes)) {
            if (!kept) std::memset(&raw->data.keyboard, 0, sizeof(RAWKEYBOARD));
        } else if (RawMouse(raw, bytes)) {
            // 鼠标记录只保留释放标志，移动、滚轮和新的按下全部清零。
            // A mouse record keeps only the release flags; movement, wheel and new presses are zeroed.
            std::memset(&raw->data.mouse, 0, sizeof(RAWMOUSE));
            raw->data.mouse.usButtonFlags = ups;
        } else if (raw->header.dwType == RIM_TYPEHID && bytes > offsetof(RAWINPUT, data.hid.bRawData)) {
            std::memset(raw->data.hid.bRawData, 0, bytes - offsetof(RAWINPUT, data.hid.bRawData));
        }
        return kept;
    }

    void ObserveRawLocked(const void* data, std::size_t bytes) {
        const RAWINPUT* raw = ValidRaw(data, bytes);
        if (!raw) return;
        if (RawKeyboard(raw, bytes)) {
            const RAWKEYBOARD& keyboard = raw->data.keyboard;
            if (TrackedKey(keyboard)) m_rawKeys.set(RawKeyId(keyboard), (keyboard.Flags & RI_KEY_BREAK) == 0);
        } else if (RawMouse(raw, bytes)) {
            const USHORT flags = raw->data.mouse.usButtonFlags;
            for (unsigned i = 0; i < 5; ++i) {
                if (flags & kRawDown[i]) m_rawButtons = static_cast<std::uint8_t>(m_rawButtons | (1u << i));
                if (flags & kRawUp[i]) m_rawButtons = static_cast<std::uint8_t>(m_rawButtons & ~(1u << i));
            }
        }
    }

    std::mutex m_mutex;
    // 消息身份最大 0x1FFFF，按钮占 kButtonBase 起 5 位；原始键身份最大 0x3FFFF。
    // Message identities reach 0x1FFFF with buttons in 5 slots at kButtonBase; raw key identities reach 0x3FFFF.
    std::bitset<kButtonBase + 5> m_messageHeld;
    std::bitset<0x40000> m_rawKeys;
    std::uint8_t m_rawButtons = 0;
};

// 关闭菜单时仍按住的手柄键（含开关组合与 B）在松开前不交给游戏；扳机越过阈值视为按键。
// Gamepad buttons still held when the menu closes (the toggle combo and B included) stay hidden from the game until
// released; triggers past the threshold count as buttons.
class ClosePadGuard {
public:
    static constexpr unsigned kLeftTrigger = 65536u;
    static constexpr unsigned kRightTrigger = 131072u;

    // 与 crimson::PadButtons 相同的位布局。
    // Same bit layout as crimson::PadButtons.
    static unsigned Held(const XINPUT_GAMEPAD& pad) {
        return (pad.wButtons & 0xf3ffu) | (pad.bLeftTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD ? kLeftTrigger : 0u) |
               (pad.bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD ? kRightTrigger : 0u);
    }

    void Arm(DWORD user, const XINPUT_GAMEPAD& pad) {
        if (user < m_held.size()) m_held[user].store(Held(pad), std::memory_order_release);
    }

    void Reset() {
        for (auto& held : m_held) held.store(0u, std::memory_order_release);
    }

    bool Active() const {
        for (const auto& held : m_held) if (held.load(std::memory_order_acquire)) return true;
        return false;
    }

    // 已松开的位永久解除，之后的新按下照常交给游戏。
    // Released bits are cleared for good, so later fresh presses reach the game as usual.
    void Observe(DWORD user, const XINPUT_GAMEPAD& pad) {
        if (user < m_held.size()) m_held[user].fetch_and(Held(pad), std::memory_order_acq_rel);
    }

    void Filter(DWORD user, XINPUT_GAMEPAD& pad) {
        if (user >= m_held.size()) return;
        const unsigned held = Held(pad);
        const unsigned mask = m_held[user].fetch_and(held, std::memory_order_acq_rel) & held;
        if (!mask) return;
        pad.wButtons = static_cast<WORD>(pad.wButtons & ~(mask & 0xffffu));
        if (mask & kLeftTrigger) pad.bLeftTrigger = 0;
        if (mask & kRightTrigger) pad.bRightTrigger = 0;
    }

private:
    std::array<std::atomic<unsigned>, XUSER_MAX_COUNT> m_held{};
};

}
