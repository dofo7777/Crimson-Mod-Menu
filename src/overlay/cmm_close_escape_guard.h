#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace cmm {

// 关闭键隔离以释放为边界；短尾窗只处理已排队事件，绝不限制真实长按的屏蔽时长。
// Closing-key isolation ends at release; the short tail drains queued events and never limits suppression of a held key.
class CloseEscapeGuard {
public:
    static constexpr std::uint64_t kQueueTailMs = 80;

    void Arm(std::uint64_t now, bool physicalDown) {
        std::lock_guard<std::mutex> lock(m_mutex);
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
        if (key != VK_ESCAPE) return false;
        const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
        const bool up = message == WM_KEYUP || message == WM_SYSKEYUP;
        const bool character = message == WM_CHAR || message == WM_SYSCHAR;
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
        else if (escape) keys[VK_ESCAPE] = 0;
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
            if (!suppress && raw->data.keyboard.VKey == VK_ESCAPE && m_active && !m_rawNextPress) {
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
};

}
