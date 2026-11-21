#pragma once
// 由游戏 ui/xml/texture/cd_icon_keyguide_01.xml 自动生成：VK -> 图集子图（Keyguide01 图集）
#include <cstdint>
namespace cmm {
struct KeyIconRect { float x, y, w, h; bool valid; };
inline KeyIconRect KeyIconRectForVK(unsigned vk) {
    switch (vk) {
        case 0x01: return { 821.0f, 485.0f, 80.0f, 80.0f, true }; // Mouse_left
        case 0x02: return { 83.0f, 559.0f, 80.0f, 80.0f, true }; // Mouse_right
        case 0x04: return { 1.0f, 559.0f, 80.0f, 80.0f, true }; // Mouse_move
        case 0x05: return { 575.0f, 567.0f, 80.0f, 80.0f, true }; // Mouse_x1
        case 0x06: return { 657.0f, 567.0f, 80.0f, 80.0f, true }; // Mouse_x2
        case 0x08: return { 1.0f, 1.0f, 120.0f, 80.0f, true }; // Backspace
        case 0x09: return { 367.0f, 157.0f, 120.0f, 72.0f, true }; // Tab
        case 0x0D: return { 657.0f, 321.0f, 80.0f, 80.0f, true }; // Enter
        case 0x10: return { 123.0f, 157.0f, 120.0f, 72.0f, true }; // Shift
        case 0x11: return { 245.0f, 83.0f, 120.0f, 72.0f, true }; // Ctrl
        case 0x12: return { 1.0f, 83.0f, 120.0f, 72.0f, true }; // Alt
        case 0x14: return { 123.0f, 1.0f, 120.0f, 80.0f, true }; // Caps
        case 0x1B: return { 367.0f, 83.0f, 120.0f, 72.0f, true }; // Esc
        case 0x20: return { 245.0f, 157.0f, 120.0f, 72.0f, true }; // Spacer
        case 0x21: return { 855.0f, 1.0f, 120.0f, 80.0f, true }; // Pageup
        case 0x22: return { 733.0f, 1.0f, 120.0f, 80.0f, true }; // Pagedown
        case 0x23: return { 367.0f, 1.0f, 120.0f, 80.0f, true }; // End
        case 0x24: return { 489.0f, 1.0f, 120.0f, 80.0f, true }; // Home
        case 0x25: return { 493.0f, 477.0f, 80.0f, 80.0f, true }; // Left
        case 0x26: return { 411.0f, 805.0f, 80.0f, 80.0f, true }; // Up
        case 0x27: return { 903.0f, 731.0f, 80.0f, 80.0f, true }; // Right
        case 0x28: return { 493.0f, 313.0f, 80.0f, 80.0f, true }; // Down
        case 0x2D: return { 611.0f, 1.0f, 120.0f, 80.0f, true }; // Insert
        case 0x2E: return { 245.0f, 1.0f, 120.0f, 80.0f, true }; // Del
        case 0x30: return { 611.0f, 157.0f, 80.0f, 80.0f, true }; // 0
        case 0x31: return { 693.0f, 157.0f, 80.0f, 80.0f, true }; // 1
        case 0x32: return { 775.0f, 157.0f, 80.0f, 80.0f, true }; // 2
        case 0x33: return { 857.0f, 157.0f, 80.0f, 80.0f, true }; // 3
        case 0x34: return { 939.0f, 157.0f, 80.0f, 80.0f, true }; // 4
        case 0x35: return { 1.0f, 231.0f, 80.0f, 80.0f, true }; // 5
        case 0x36: return { 83.0f, 231.0f, 80.0f, 80.0f, true }; // 6
        case 0x37: return { 165.0f, 231.0f, 80.0f, 80.0f, true }; // 7
        case 0x38: return { 247.0f, 231.0f, 80.0f, 80.0f, true }; // 8
        case 0x39: return { 329.0f, 231.0f, 80.0f, 80.0f, true }; // 9
        case 0x41: return { 411.0f, 231.0f, 80.0f, 80.0f, true }; // A
        case 0x42: return { 575.0f, 239.0f, 80.0f, 80.0f, true }; // B
        case 0x43: return { 903.0f, 239.0f, 80.0f, 80.0f, true }; // C
        case 0x44: return { 165.0f, 313.0f, 80.0f, 80.0f, true }; // D
        case 0x45: return { 575.0f, 321.0f, 80.0f, 80.0f, true }; // E
        case 0x46: return { 739.0f, 321.0f, 80.0f, 80.0f, true }; // F
        case 0x47: return { 821.0f, 403.0f, 80.0f, 80.0f, true }; // G
        case 0x48: return { 903.0f, 403.0f, 80.0f, 80.0f, true }; // H
        case 0x49: return { 83.0f, 477.0f, 80.0f, 80.0f, true }; // I
        case 0x4A: return { 165.0f, 477.0f, 80.0f, 80.0f, true }; // J
        case 0x4B: return { 247.0f, 477.0f, 80.0f, 80.0f, true }; // K
        case 0x4C: return { 329.0f, 477.0f, 80.0f, 80.0f, true }; // L
        case 0x4D: return { 657.0f, 485.0f, 80.0f, 80.0f, true }; // M
        case 0x4E: return { 739.0f, 567.0f, 80.0f, 80.0f, true }; // N
        case 0x4F: return { 83.0f, 723.0f, 80.0f, 80.0f, true }; // O
        case 0x50: return { 247.0f, 723.0f, 80.0f, 80.0f, true }; // P
        case 0x51: return { 575.0f, 731.0f, 80.0f, 80.0f, true }; // Q
        case 0x52: return { 739.0f, 731.0f, 80.0f, 80.0f, true }; // R
        case 0x53: return { 1.0f, 805.0f, 80.0f, 80.0f, true }; // S
        case 0x54: return { 247.0f, 805.0f, 80.0f, 80.0f, true }; // T
        case 0x55: return { 329.0f, 805.0f, 80.0f, 80.0f, true }; // U
        case 0x56: return { 575.0f, 813.0f, 80.0f, 80.0f, true }; // V
        case 0x57: return { 657.0f, 813.0f, 80.0f, 80.0f, true }; // W
        case 0x58: return { 821.0f, 813.0f, 80.0f, 80.0f, true }; // X
        case 0x59: return { 903.0f, 813.0f, 80.0f, 80.0f, true }; // Y
        case 0x5A: return { 1.0f, 887.0f, 80.0f, 80.0f, true }; // Z
        case 0x60: return { 821.0f, 567.0f, 80.0f, 80.0f, true }; // num0
        case 0x61: return { 903.0f, 567.0f, 80.0f, 80.0f, true }; // num1
        case 0x62: return { 1.0f, 641.0f, 80.0f, 80.0f, true }; // num2
        case 0x63: return { 83.0f, 641.0f, 80.0f, 80.0f, true }; // num3
        case 0x64: return { 165.0f, 641.0f, 80.0f, 80.0f, true }; // num4
        case 0x65: return { 247.0f, 641.0f, 80.0f, 80.0f, true }; // num5
        case 0x66: return { 329.0f, 641.0f, 80.0f, 80.0f, true }; // num6
        case 0x67: return { 411.0f, 641.0f, 80.0f, 80.0f, true }; // num7
        case 0x68: return { 493.0f, 641.0f, 80.0f, 80.0f, true }; // num8
        case 0x69: return { 575.0f, 649.0f, 80.0f, 80.0f, true }; // num9
        case 0x6A: return { 657.0f, 649.0f, 80.0f, 80.0f, true }; // num_Asterisk
        case 0x6B: return { 903.0f, 649.0f, 80.0f, 80.0f, true }; // num_Plus
        case 0x6D: return { 821.0f, 649.0f, 80.0f, 80.0f, true }; // num_Minus
        case 0x6E: return { 739.0f, 649.0f, 80.0f, 80.0f, true }; // num_Dot
        case 0x6F: return { 1.0f, 723.0f, 80.0f, 80.0f, true }; // num_Slash
        case 0x70: return { 821.0f, 321.0f, 80.0f, 80.0f, true }; // F1
        case 0x71: return { 165.0f, 395.0f, 80.0f, 80.0f, true }; // F2
        case 0x72: return { 247.0f, 395.0f, 80.0f, 80.0f, true }; // F3
        case 0x73: return { 329.0f, 395.0f, 80.0f, 80.0f, true }; // F4
        case 0x74: return { 411.0f, 395.0f, 80.0f, 80.0f, true }; // F5
        case 0x75: return { 493.0f, 395.0f, 80.0f, 80.0f, true }; // F6
        case 0x76: return { 575.0f, 403.0f, 80.0f, 80.0f, true }; // F7
        case 0x77: return { 657.0f, 403.0f, 80.0f, 80.0f, true }; // F8
        case 0x78: return { 739.0f, 403.0f, 80.0f, 80.0f, true }; // F9
        case 0x79: return { 903.0f, 321.0f, 80.0f, 80.0f, true }; // F10
        case 0x7A: return { 1.0f, 395.0f, 80.0f, 80.0f, true }; // F11
        case 0x7B: return { 83.0f, 395.0f, 80.0f, 80.0f, true }; // F12
        case 0xBA: return { 83.0f, 805.0f, 80.0f, 80.0f, true }; // Semicolon
        case 0xBB: return { 329.0f, 723.0f, 80.0f, 80.0f, true }; // Plus
        case 0xBC: return { 1.0f, 313.0f, 80.0f, 80.0f, true }; // Comma
        case 0xBD: return { 1.0f, 477.0f, 80.0f, 80.0f, true }; // Hyphen
        case 0xBE: return { 329.0f, 313.0f, 80.0f, 80.0f, true }; // Dot
        case 0xBF: return { 165.0f, 805.0f, 80.0f, 80.0f, true }; // Slash
        case 0xC0: return { 739.0f, 239.0f, 80.0f, 80.0f, true }; // Backquote
        case 0xDB: return { 411.0f, 477.0f, 80.0f, 80.0f, true }; // Lbracket
        case 0xDC: return { 821.0f, 239.0f, 80.0f, 80.0f, true }; // Backslash
        case 0xDD: return { 821.0f, 731.0f, 80.0f, 80.0f, true }; // Rbracket
        case 0xDE: return { 411.0f, 313.0f, 80.0f, 80.0f, true }; // Doublequotes
        default: return { 0, 0, 0, 0, false };
    }
}

// 手柄 XInput 掩码位 -> 图集子图（Keyguide00 图集）
inline KeyIconRect PadIconRectForBit(unsigned bit) {
    switch (bit) {
        case 0: return { 329.0f, 821.0f, 80.0f, 80.0f, true }; // XB_Padu
        case 1: return { 903.0f, 247.0f, 80.0f, 80.0f, true }; // XB_Padd
        case 2: return { 329.0f, 411.0f, 80.0f, 80.0f, true }; // XB_Padl
        case 3: return { 329.0f, 657.0f, 80.0f, 80.0f, true }; // XB_Padr
        case 4: return { 493.0f, 821.0f, 80.0f, 80.0f, true }; // XB_Start
        case 5: return { 493.0f, 739.0f, 80.0f, 80.0f, true }; // XB_Select
        case 6: return { 821.0f, 329.0f, 80.0f, 80.0f, true }; // XB_Buttonls
        case 7: return { 575.0f, 411.0f, 80.0f, 80.0f, true }; // XB_Buttonrs
        case 8: return { 493.0f, 329.0f, 80.0f, 80.0f, true }; // XB_Buttonlb
        case 9: return { 411.0f, 739.0f, 80.0f, 80.0f, true }; // XB_Buttonrb
        case 12: return { 493.0f, 247.0f, 80.0f, 80.0f, true }; // XB_Buttona
        case 13: return { 657.0f, 247.0f, 80.0f, 80.0f, true }; // XB_Buttonb
        case 14: return { 493.0f, 903.0f, 80.0f, 80.0f, true }; // XB_Buttonx
        case 15: return { 657.0f, 493.0f, 80.0f, 80.0f, true }; // XB_Buttony
        case 16: return { 411.0f, 575.0f, 80.0f, 80.0f, true }; // XB_Buttonlt
        case 17: return { 493.0f, 575.0f, 80.0f, 80.0f, true }; // XB_Buttonrt
        default: return { 0, 0, 0, 0, false };
    }
}
} // namespace cmm
