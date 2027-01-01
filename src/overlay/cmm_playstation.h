#pragma once

#include <windows.h>
#include <Xinput.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <cstring>
#include <miniz.h>
#include <span>

namespace cmm {

// 判断供应商与设备 ID 是否属于受支持的 PlayStation 手柄（DualShock 4 或 DualSense）
// Report whether the vendor and product IDs identify a supported PlayStation controller (DualShock 4 or DualSense).
inline bool IsPlayStationGamepadProduct(DWORD vendor, DWORD product) noexcept {
    if (vendor != 0x054c) return false;
    return product == 0x05c4 || product == 0x09cc || product == 0x0ba0 ||
           product == 0x0ce6 || product == 0x0df2;
}

inline constexpr ULONGLONG kPlayStationTimeoutMs = 1500;

// 解析一次布局后，解码、屏蔽与松键保护使用同一组报告偏移。
// Decoding, suppression and release tracking use the same validated field offsets.
struct PlayStationLayout {
    std::size_t payload = 0;
    std::size_t buttons = 0;
    std::size_t triggers = 0;
    bool fullSense = false;
    std::uint8_t specialMask = 0;
    unsigned historyLimit = 0;
};

// 校验并解析 PlayStation 输入报告的负载偏移与布局；两代手柄均使用相同的 0x01 报告识别规则。
// Validate and resolve the payload offset and field layout of a PlayStation input report.
inline bool ResolvePlayStationReportLayout(DWORD vendor, DWORD product, std::span<const std::uint8_t> report,
                                           PlayStationLayout& layout) noexcept {
    if (!IsPlayStationGamepadProduct(vendor, product) || report.empty()) return false;
    const bool dualShock4 = product != 0x0ce6 && product != 0x0df2;

    const auto id = report.front();
    const auto size = report.size();
    const bool simple = id == 1 && (size == 10 || size == 78);
    const bool usb = id == 1 && size == 64;
    std::size_t offset = 1;
    if (dualShock4) {
        // 蓝牙增强报告有两个额外头字节。第二代也会通过蓝牙发送补齐到 128 字节的基础报告。
        // Enhanced Bluetooth reports have two extra header bytes. Revision 2 can also pad basic reports to 128 bytes.
        if (id >= 0x11 && id <= 0x19 && size >= 78 && (report[1] & 0x80)) offset = 3;
        else if (!simple && !usb && !(id == 1 && size == 128)) return false;
        // 无线适配器在手柄断开后仍会发送报告。
        // The wireless adapter keeps sending reports after the controller disconnects.
        if (product == 0x0ba0 && (!usb || (report[31] & 0x04))) return false;
    } else if (id == 0x31 && size == 78) {
        offset = 2;
    } else if (!simple && !usb) {
        return false;
    }
    const bool buttonsFirst = dualShock4 || simple;
    const std::size_t minPayload = buttonsFirst ? 9 : 10;
    if (offset + minPayload > size) return false;
    layout.payload = offset;
    layout.buttons = offset + (buttonsFirst ? 4 : 7);
    layout.triggers = offset + (buttonsFirst ? 7 : 4);
    layout.fullSense = !buttonsFirst;
    // DS4 的高六位是计数器。完整 DualSense 报告另有静音键，Edge 还包含功能键与背键。
    // The DS4 high bits are a counter. Full DualSense reports include mute, plus function keys and paddles on Edge.
    layout.specialMask = buttonsFirst ? 0x03 : product == 0x0df2 ? 0xf7 : 0x07;
    layout.historyLimit = !dualShock4 ? 0 : usb ? 3 : offset == 3 && size == 78 ? 4 : 0;
    return true;
}

// 增强蓝牙报告的校验包含 HID 输入前缀。基础报告的补齐字节保持不变。
// Enhanced Bluetooth reports include the HID input prefix in their checksum. Leave basic report padding intact.
inline void UpdatePlayStationChecksum(std::span<std::uint8_t> report, std::size_t offset) noexcept {
    if (offset == 1 || report.size() != 78) return;
    const unsigned char prefix = 0xa1;
    const auto seed = mz_crc32(MZ_CRC32_INIT, &prefix, 1);
    const std::uint32_t crc = mz_crc32(seed, report.data(), 74);
    std::memcpy(report.data() + 74, &crc, sizeof(crc));
}

// 每条输入流单独跟踪关闭时按住的键。松开后新按键、摇杆和其他设备不受影响。
// Track held controls independently per input stream. Fresh presses, sticks and other devices remain available.
struct PlayStationHeld {
    std::uint8_t hat = 8, face = 0, keys = 0, special = 0;
    bool left = false, right = false;
    bool Active() const { return hat < 8 || face || keys || special || left || right; }

    bool Filter(DWORD vendor, DWORD product, std::span<std::uint8_t> report, bool capture) noexcept {
        PlayStationLayout layout;
        if (!ResolvePlayStationReportLayout(vendor, product, report, layout)) return false;
        auto* buttons = report.data() + layout.buttons;
        auto* triggers = report.data() + layout.triggers;
        const auto direction = buttons[0] & 15;
        if (capture) {
            hat = static_cast<std::uint8_t>(direction);
            face = buttons[0] & 0xf0;
            keys = buttons[1];
            special = buttons[2] & layout.specialMask;
            left = triggers[0] > XINPUT_GAMEPAD_TRIGGER_THRESHOLD;
            right = triggers[1] > XINPUT_GAMEPAD_TRIGGER_THRESHOLD;
            return true;
        }
        if (direction != hat) hat = 8;
        face &= buttons[0];
        keys &= buttons[1];
        special &= buttons[2];
        left &= triggers[0] > XINPUT_GAMEPAD_TRIGGER_THRESHOLD;
        right &= triggers[1] > XINPUT_GAMEPAD_TRIGGER_THRESHOLD;
        if (!Active()) return true;
        if (hat < 8) buttons[0] = (buttons[0] & 0xf0) | 8;
        buttons[0] &= ~face;
        buttons[1] &= ~keys;
        buttons[2] &= ~special;
        if (left) triggers[0] = 0;
        if (right) triggers[1] = 0;
        UpdatePlayStationChecksum(report, layout.payload);
        return true;
    }
};

// Raw Input 和文件句柄属于不同命名空间。仅屏蔽该流最后一份菜单报告中仍按住的键。
// Raw Input and file handles use separate namespaces. Only hold back keys down in that stream's last menu report.
class PlayStationGuards {
    struct Entry {
        HANDLE handle{};
        DWORD product{};
        ULONGLONG tick{};
        PlayStationHeld held{};
    };
    std::mutex mutex;
    std::array<Entry, 8> entries{};
    std::atomic<ULONGLONG> deadline{};
public:
    bool Active() const { return GetTickCount64() < deadline.load(); }
    void Reset() {
        std::lock_guard lock(mutex);
        entries = {};
        deadline = 0;
    }
    void Track(HANDLE device, DWORD product, std::span<std::uint8_t> report, bool capture) {
        if (!device || (!capture && !Active())) return;
        std::lock_guard lock(mutex);
        const auto now = GetTickCount64();
        auto* oldest = &entries.front();
        for (auto& entry : entries) {
            if (entry.handle == device) { oldest = &entry; break; }
            if (entry.tick < oldest->tick) oldest = &entry;
        }
        auto& slot = *oldest;
        if (!capture && (slot.handle != device || slot.product != product || now - slot.tick > kPlayStationTimeoutMs)) return;
        if (capture) slot = {device, product, now};
        if (!slot.held.Filter(0x054c, product, report, capture) || !slot.held.Active()) {
            slot = {};
            return;
        }
        slot.tick = now;
        deadline = now + kPlayStationTimeoutMs;
    }
};
// 菜单打开期间将原生 PlayStation HID 输入报告归中并清零按键，防止直读 hidraw 或 ReadFile 的游戏继续响应。
// Neutralize a native PlayStation HID input report while the menu is open so direct hidraw or ReadFile game readers receive idle state.
inline bool NeutralizePlayStationReport(DWORD vendor, DWORD product, std::span<std::uint8_t> report) noexcept {
    PlayStationLayout layout;
    if (!ResolvePlayStationReportLayout(vendor, product, report, layout)) return false;
    auto* data = report.data() + layout.payload;
    auto* buttons = report.data() + layout.buttons;
    // 摇杆归中为 0x80，方向键帽设为 0x08（无方向），功能键与扳机清零
    // Center sticks to 0x80, set D-pad hat to 0x08 (neutral), and zero face, shoulder and trigger inputs
    data[0] = 0x80;
    data[1] = 0x80;
    data[2] = 0x80;
    data[3] = 0x80;
    buttons[0] = 0x08;
    buttons[1] = 0x00;
    buttons[2] &= ~layout.specialMask;
    report[layout.triggers] = 0x00;
    report[layout.triggers + 1] = 0x00;
    // 标记触点抬起，保留序号、坐标及时间戳。DS4 历史帧数量受实际负载上限约束。
    // Mark contacts inactive without changing IDs, coordinates or timestamps. Bound DS4 history by payload capacity.
    if (layout.fullSense) {
        data[32] |= 0x80;
        data[36] |= 0x80;
    } else if (layout.historyLimit) {
        for (unsigned i = 0; i < data[32] && i < layout.historyLimit; ++i) {
            data[34 + i * 9] |= 0x80;
            data[38 + i * 9] |= 0x80;
        }
    }
    UpdatePlayStationChecksum(report, layout.payload);
    return true;
}

// 一个原始输入包可能包含多次采样。先校验长度，再逐个归中，调用方负责丢弃无法识别的整包。
// A raw packet may contain multiple samples. Validate lengths before centering each report. Callers discard unknown packets.
inline bool NeutralizePlayStationPacket(DWORD vendor, DWORD product, std::span<std::uint8_t> payload,
                                       DWORD stride, DWORD count) noexcept {
    if (!stride || !count || count > payload.size() / stride) return false;
    for (DWORD i = 0; i < count; ++i) {
        if (!NeutralizePlayStationReport(vendor, product, payload.first(stride))) return false;
        payload = payload.subspan(stride);
    }
    return true;
}

// 两代手柄都使用 0x01 报告，必须先按设备型号区分按键和扳机的位置。
// Both generations use report 0x01. Select the button and trigger layout by device first.
inline bool DecodePlayStationReport(DWORD vendor, DWORD product, std::span<const std::uint8_t> report,
                                    XINPUT_GAMEPAD& pad, bool* touchpadClick = nullptr) noexcept {
    if (touchpadClick) *touchpadClick = false;
    PlayStationLayout layout;
    if (!ResolvePlayStationReportLayout(vendor, product, report, layout)) return false;
    const auto* data = report.data() + layout.payload;
    const auto* buttons = report.data() + layout.buttons;
    // 第三个按键字节的位 1 是实体按下。触摸坐标、系统键及 Share 均不触发它。
    // Bit 1 of the third button byte is the mechanical click. Contacts, the system key and Share do not set it.
    if (touchpadClick) *touchpadClick = (buttons[2] & 0x02u) != 0;
    constexpr WORD hat[] = {1, 9, 8, 10, 2, 6, 4, 5};
    constexpr WORD face[] = {XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_Y};
    constexpr WORD extra[] = {XINPUT_GAMEPAD_LEFT_SHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER,
        0, 0, XINPUT_GAMEPAD_BACK, XINPUT_GAMEPAD_START, XINPUT_GAMEPAD_LEFT_THUMB, XINPUT_GAMEPAD_RIGHT_THUMB};
    pad = {};
    const unsigned direction = buttons[0] & 15;
    if (direction < 8) pad.wButtons = hat[direction];
    for (unsigned i = 0; i < 4; ++i)
        if (buttons[0] & (0x10u << i)) pad.wButtons |= face[i];
    for (unsigned i = 0; i < 8; ++i)
        if (buttons[1] & (1u << i)) pad.wButtons |= extra[i];
    const auto axis = [](int value, bool invert) -> SHORT {
        const int centered = value - 128;
        const int scaled = centered < 0 ? centered * 256 : centered * 32767 / 127;
        return static_cast<SHORT>(invert ? (scaled == -32768 ? 32767 : -scaled) : scaled);
    };
    pad.sThumbLX = axis(data[0], false);
    pad.sThumbLY = axis(data[1], true);
    pad.sThumbRX = axis(data[2], false);
    pad.sThumbRY = axis(data[3], true);
    pad.bLeftTrigger = report[layout.triggers];
    pad.bRightTrigger = report[layout.triggers + 1];
    return true;
}

}
