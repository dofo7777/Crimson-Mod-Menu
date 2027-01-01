#pragma once
// 由游戏 ui/xml/texture/cd_icon_keyguide_01.xml 自动生成：VK -> 图集子图（Keyguide01 图集）
// Auto-generated from the game's ui/xml/texture/cd_icon_keyguide_01.xml: virtual-key code -> atlas sub-rect (Keyguide01 atlas)
// 本文件：按键图标子图映射表 —— 提供 VK 虚拟键码 / XInput 手柄掩码位到 Keyguide 图集子矩形的查询
// This file: key-icon sub-rect mapping table — looks up Keyguide atlas sub-rects for VK codes and XInput gamepad mask bits.
#include <cstdint>
#include "core/cmm_config.h"

namespace cmm {

inline constexpr unsigned kAbntSlashVk = 0xC1;
inline constexpr unsigned kAbntDecimalVk = 0xC2;

constexpr bool IsKeyboardPunctuationKey(unsigned vk) noexcept {
    return (vk >= VK_OEM_1 && vk <= VK_OEM_3) ||
           (vk >= VK_OEM_4 && vk <= VK_OEM_8) ||
           vk == VK_OEM_102 || vk == kAbntSlashVk || vk == kAbntDecimalVk;
}

// 图集子矩形（图集内像素坐标与宽高；valid=false 表示无对应图标）
// Atlas sub-rect (pixel coordinates and size inside the atlas; valid=false means no matching icon)
struct KeyIconRect { float x, y, w, h; bool valid; };

// 查询虚拟键码对应的 Keyguide01 图集子图
// Look up the Keyguide01 atlas sub-rect for a virtual-key code
inline KeyIconRect KeyIconRectForVK(unsigned vk) {

    switch (vk) {

        // 鼠标左键
        // Mouse left button
        case 0x01: return { 821.0f, 485.0f, 80.0f, 80.0f, true };
        // 鼠标右键
        // Mouse right button
        case 0x02: return { 83.0f, 559.0f, 80.0f, 80.0f, true };
        // 鼠标移动
        // Mouse move
        case 0x04: return { 1.0f, 559.0f, 80.0f, 80.0f, true };
        // 鼠标侧键 X1
        // Mouse side button X1
        case 0x05: return { 575.0f, 567.0f, 80.0f, 80.0f, true };
        // 鼠标侧键 X2
        // Mouse side button X2
        case 0x06: return { 657.0f, 567.0f, 80.0f, 80.0f, true };
        // 退格键
        // Backspace
        case 0x08: return { 1.0f, 1.0f, 120.0f, 80.0f, true };
        // Tab 键
        // Tab key
        case 0x09: return { 367.0f, 157.0f, 120.0f, 72.0f, true };
        // 回车键
        // Enter key
        case 0x0D: return { 657.0f, 321.0f, 80.0f, 80.0f, true };
        // Shift 键
        // Shift key
        case 0x10: return { 123.0f, 157.0f, 120.0f, 72.0f, true };
        // Ctrl 键
        // Ctrl key
        case 0x11: return { 245.0f, 83.0f, 120.0f, 72.0f, true };
        // Alt 键
        // Alt key
        case 0x12: return { 1.0f, 83.0f, 120.0f, 72.0f, true };
        // 大写锁定键
        // Caps Lock
        case 0x14: return { 123.0f, 1.0f, 120.0f, 80.0f, true };
        // Esc 键
        // Esc key
        case 0x1B: return { 367.0f, 83.0f, 120.0f, 72.0f, true };
        // 空格键
        // Space bar
        case 0x20: return { 245.0f, 157.0f, 120.0f, 72.0f, true };
        // 上翻页键
        // Page Up
        case 0x21: return { 855.0f, 1.0f, 120.0f, 80.0f, true };
        // 下翻页键
        // Page Down
        case 0x22: return { 733.0f, 1.0f, 120.0f, 80.0f, true };
        // End 键
        // End key
        case 0x23: return { 367.0f, 1.0f, 120.0f, 80.0f, true };
        // Home 键
        // Home key
        case 0x24: return { 489.0f, 1.0f, 120.0f, 80.0f, true };
        // 左方向键
        // Left arrow
        case 0x25: return { 493.0f, 477.0f, 80.0f, 80.0f, true };
        // 上方向键
        // Up arrow
        case 0x26: return { 411.0f, 805.0f, 80.0f, 80.0f, true };
        // 右方向键
        // Right arrow
        case 0x27: return { 903.0f, 731.0f, 80.0f, 80.0f, true };
        // 下方向键
        // Down arrow
        case 0x28: return { 493.0f, 313.0f, 80.0f, 80.0f, true };
        // Insert 键
        // Insert key
        case 0x2D: return { 611.0f, 1.0f, 120.0f, 80.0f, true };
        // Delete 键
        // Delete key
        case 0x2E: return { 245.0f, 1.0f, 120.0f, 80.0f, true };
        // 数字键 0
        // Digit 0
        case 0x30: return { 611.0f, 157.0f, 80.0f, 80.0f, true };
        // 数字键 1
        // Digit 1
        case 0x31: return { 693.0f, 157.0f, 80.0f, 80.0f, true };
        // 数字键 2
        // Digit 2
        case 0x32: return { 775.0f, 157.0f, 80.0f, 80.0f, true };
        // 数字键 3
        // Digit 3
        case 0x33: return { 857.0f, 157.0f, 80.0f, 80.0f, true };
        // 数字键 4
        // Digit 4
        case 0x34: return { 939.0f, 157.0f, 80.0f, 80.0f, true };
        // 数字键 5
        // Digit 5
        case 0x35: return { 1.0f, 231.0f, 80.0f, 80.0f, true };
        // 数字键 6
        // Digit 6
        case 0x36: return { 83.0f, 231.0f, 80.0f, 80.0f, true };
        // 数字键 7
        // Digit 7
        case 0x37: return { 165.0f, 231.0f, 80.0f, 80.0f, true };
        // 数字键 8
        // Digit 8
        case 0x38: return { 247.0f, 231.0f, 80.0f, 80.0f, true };
        // 数字键 9
        // Digit 9
        case 0x39: return { 329.0f, 231.0f, 80.0f, 80.0f, true };
        // 字母键 A
        // Letter A
        case 0x41: return { 411.0f, 231.0f, 80.0f, 80.0f, true };
        // 字母键 B
        // Letter B
        case 0x42: return { 575.0f, 239.0f, 80.0f, 80.0f, true };
        // 字母键 C
        // Letter C
        case 0x43: return { 903.0f, 239.0f, 80.0f, 80.0f, true };
        // 字母键 D
        // Letter D
        case 0x44: return { 165.0f, 313.0f, 80.0f, 80.0f, true };
        // 字母键 E
        // Letter E
        case 0x45: return { 575.0f, 321.0f, 80.0f, 80.0f, true };
        // 字母键 F
        // Letter F
        case 0x46: return { 739.0f, 321.0f, 80.0f, 80.0f, true };
        // 字母键 G
        // Letter G
        case 0x47: return { 821.0f, 403.0f, 80.0f, 80.0f, true };
        // 字母键 H
        // Letter H
        case 0x48: return { 903.0f, 403.0f, 80.0f, 80.0f, true };
        // 字母键 I
        // Letter I
        case 0x49: return { 83.0f, 477.0f, 80.0f, 80.0f, true };
        // 字母键 J
        // Letter J
        case 0x4A: return { 165.0f, 477.0f, 80.0f, 80.0f, true };
        // 字母键 K
        // Letter K
        case 0x4B: return { 247.0f, 477.0f, 80.0f, 80.0f, true };
        // 字母键 L
        // Letter L
        case 0x4C: return { 329.0f, 477.0f, 80.0f, 80.0f, true };
        // 字母键 M
        // Letter M
        case 0x4D: return { 657.0f, 485.0f, 80.0f, 80.0f, true };
        // 字母键 N
        // Letter N
        case 0x4E: return { 739.0f, 567.0f, 80.0f, 80.0f, true };
        // 字母键 O
        // Letter O
        case 0x4F: return { 83.0f, 723.0f, 80.0f, 80.0f, true };
        // 字母键 P
        // Letter P
        case 0x50: return { 247.0f, 723.0f, 80.0f, 80.0f, true };
        // 字母键 Q
        // Letter Q
        case 0x51: return { 575.0f, 731.0f, 80.0f, 80.0f, true };
        // 字母键 R
        // Letter R
        case 0x52: return { 739.0f, 731.0f, 80.0f, 80.0f, true };
        // 字母键 S
        // Letter S
        case 0x53: return { 1.0f, 805.0f, 80.0f, 80.0f, true };
        // 字母键 T
        // Letter T
        case 0x54: return { 247.0f, 805.0f, 80.0f, 80.0f, true };
        // 字母键 U
        // Letter U
        case 0x55: return { 329.0f, 805.0f, 80.0f, 80.0f, true };
        // 字母键 V
        // Letter V
        case 0x56: return { 575.0f, 813.0f, 80.0f, 80.0f, true };
        // 字母键 W
        // Letter W
        case 0x57: return { 657.0f, 813.0f, 80.0f, 80.0f, true };
        // 字母键 X
        // Letter X
        case 0x58: return { 821.0f, 813.0f, 80.0f, 80.0f, true };
        // 字母键 Y
        // Letter Y
        case 0x59: return { 903.0f, 813.0f, 80.0f, 80.0f, true };
        // 字母键 Z
        // Letter Z
        case 0x5A: return { 1.0f, 887.0f, 80.0f, 80.0f, true };
        // 小键盘数字 0
        // Numpad 0
        case 0x60: return { 821.0f, 567.0f, 80.0f, 80.0f, true };
        // 小键盘数字 1
        // Numpad 1
        case 0x61: return { 903.0f, 567.0f, 80.0f, 80.0f, true };
        // 小键盘数字 2
        // Numpad 2
        case 0x62: return { 1.0f, 641.0f, 80.0f, 80.0f, true };
        // 小键盘数字 3
        // Numpad 3
        case 0x63: return { 83.0f, 641.0f, 80.0f, 80.0f, true };
        // 小键盘数字 4
        // Numpad 4
        case 0x64: return { 165.0f, 641.0f, 80.0f, 80.0f, true };
        // 小键盘数字 5
        // Numpad 5
        case 0x65: return { 247.0f, 641.0f, 80.0f, 80.0f, true };
        // 小键盘数字 6
        // Numpad 6
        case 0x66: return { 329.0f, 641.0f, 80.0f, 80.0f, true };
        // 小键盘数字 7
        // Numpad 7
        case 0x67: return { 411.0f, 641.0f, 80.0f, 80.0f, true };
        // 小键盘数字 8
        // Numpad 8
        case 0x68: return { 493.0f, 641.0f, 80.0f, 80.0f, true };
        // 小键盘数字 9
        // Numpad 9
        case 0x69: return { 575.0f, 649.0f, 80.0f, 80.0f, true };
        // 小键盘 *
        // Numpad asterisk
        case 0x6A: return { 657.0f, 649.0f, 80.0f, 80.0f, true };
        // 小键盘 +
        // Numpad plus
        case 0x6B: return { 903.0f, 649.0f, 80.0f, 80.0f, true };
        // 小键盘 -
        // Numpad minus
        case 0x6D: return { 821.0f, 649.0f, 80.0f, 80.0f, true };
        // 小键盘 .
        // Numpad dot
        case 0x6E: return { 739.0f, 649.0f, 80.0f, 80.0f, true };
        // 小键盘 /
        // Numpad slash
        case 0x6F: return { 1.0f, 723.0f, 80.0f, 80.0f, true };
        // 功能键 F1
        // Function key F1
        case 0x70: return { 821.0f, 321.0f, 80.0f, 80.0f, true };
        // 功能键 F2
        // Function key F2
        case 0x71: return { 165.0f, 395.0f, 80.0f, 80.0f, true };
        // 功能键 F3
        // Function key F3
        case 0x72: return { 247.0f, 395.0f, 80.0f, 80.0f, true };
        // 功能键 F4
        // Function key F4
        case 0x73: return { 329.0f, 395.0f, 80.0f, 80.0f, true };
        // 功能键 F5
        // Function key F5
        case 0x74: return { 411.0f, 395.0f, 80.0f, 80.0f, true };
        // 功能键 F6
        // Function key F6
        case 0x75: return { 493.0f, 395.0f, 80.0f, 80.0f, true };
        // 功能键 F7
        // Function key F7
        case 0x76: return { 575.0f, 403.0f, 80.0f, 80.0f, true };
        // 功能键 F8
        // Function key F8
        case 0x77: return { 657.0f, 403.0f, 80.0f, 80.0f, true };
        // 功能键 F9
        // Function key F9
        case 0x78: return { 739.0f, 403.0f, 80.0f, 80.0f, true };
        // 功能键 F10
        // Function key F10
        case 0x79: return { 903.0f, 321.0f, 80.0f, 80.0f, true };
        // 功能键 F11
        // Function key F11
        case 0x7A: return { 1.0f, 395.0f, 80.0f, 80.0f, true };
        // 功能键 F12
        // Function key F12
        case 0x7B: return { 83.0f, 395.0f, 80.0f, 80.0f, true };
        // 分号键 ;
        // Semicolon
        case 0xBA: return { 83.0f, 805.0f, 80.0f, 80.0f, true };
        // 加号键 =
        // Plus (equals)
        case 0xBB: return { 329.0f, 723.0f, 80.0f, 80.0f, true };
        // 逗号键 ,
        // Comma
        case 0xBC: return { 1.0f, 313.0f, 80.0f, 80.0f, true };
        // 减号键 -
        // Hyphen (minus)
        case 0xBD: return { 1.0f, 477.0f, 80.0f, 80.0f, true };
        // 句点键 .
        // Dot (period)
        case 0xBE: return { 329.0f, 313.0f, 80.0f, 80.0f, true };
        // 斜杠键 /
        // Slash
        case 0xBF: return { 165.0f, 805.0f, 80.0f, 80.0f, true };
        // 反引号键 `
        // Backquote
        case 0xC0: return { 739.0f, 239.0f, 80.0f, 80.0f, true };
        // 左方括号键 [
        // Left bracket
        case 0xDB: return { 411.0f, 477.0f, 80.0f, 80.0f, true };
        // 反斜杠键 \
        // Backslash
        case 0xDC: return { 821.0f, 239.0f, 80.0f, 80.0f, true };
        // 右方括号键 ]
        // Right bracket
        case 0xDD: return { 821.0f, 731.0f, 80.0f, 80.0f, true };
        // 双引号键 '
        // Double-quote (single-quote)
        case 0xDE: return { 411.0f, 313.0f, 80.0f, 80.0f, true };
        // 无对应图标
        // No matching icon
        default: return { 0, 0, 0, 0, false };
    }
}

inline KeyIconRect PadIconRectForBit(unsigned bit,
    GamepadIconStyle style = HostConfigStore::Instance().GetGamepadIconStyle()) {
    // [GameXML] cd_icon_keyguide_00.xml:63 PS_Select；[GameCSS] templatecommon.css:484 .keyguide-ps5-select.cpp-checked 使用中央按键特效。
    // [GameXML] cd_icon_keyguide_00.xml:63 PS_Select and [GameCSS] templatecommon.css:484 .keyguide-ps5-select.cpp-checked use the center press effect.
    if (bit == 18) return {329, 165, 80, 80, true};
    // [GameCSS] cdcommon.css:262-296 .keyguide-ps5-*；[GameXML] cd_icon_keyguide_00.xml:50-75 GetRect：两种风格共用原生图集。
    // [GameCSS] cdcommon.css:262-296 .keyguide-ps5-*; [GameXML] cd_icon_keyguide_00.xml:50-75 GetRect: both styles share the native atlas.
    if (style == GamepadIconStyle::PlayStation) {
        switch (bit) {
            // [GameXML] cd_icon_keyguide_00.xml:50-53 PS_Padu、Padd、Padl、Padr：方向键。
            // [GameXML] cd_icon_keyguide_00.xml:50-53 PS_Padu, Padd, Padl, Padr: directional buttons.
            case 0: return {821, 83, 80, 80, true};
            case 1: return {247, 83, 80, 80, true};
            case 2: return {411, 83, 80, 80, true};
            case 3: return {657, 83, 80, 80, true};
            // [GameXML] cd_icon_keyguide_00.xml:62 PS_Start；[GameCSS] cdcommon.css:250 .keyguide-ps5-start 采用 40px 方框。
            // [GameXML] cd_icon_keyguide_00.xml:62 PS_Start and [GameCSS] cdcommon.css:250 .keyguide-ps5-start use a 40px box.
            case 4: return {247, 165, 80, 80, true};
            // [GameCSS] cdcommon.css:250-251 同规格按键。cd_icon_keyguide_00.dds 的创建键位于 (247,575)，图集有图案但 XML 未单独命名。
            // [GameCSS] cdcommon.css:250-251 use equal key sizes. The Create glyph at (247,575) in cd_icon_keyguide_00.dds has no separate XML name.
            case 5: return {247, 575, 80, 80, true};
            // [GameXML] cd_icon_keyguide_00.xml:58-61 PS_Buttonls、Buttonrs、Buttonlb、Buttonrb：摇杆按下与肩键。
            // [GameXML] cd_icon_keyguide_00.xml:58-61 PS_Buttonls, Buttonrs, Buttonlb, Buttonrb: stick presses and shoulders.
            case 6: return {165, 493, 80, 80, true};
            case 7: return {657, 165, 80, 80, true};
            case 8: return {165, 247, 80, 80, true};
            case 9: return {411, 165, 80, 80, true};
            // [GameXML] cd_icon_keyguide_00.xml:54-57 PS_Buttona、Buttonb、Buttonx、Buttony：叉、圆、方、三角。
            // [GameXML] cd_icon_keyguide_00.xml:54-57 PS_Buttona, Buttonb, Buttonx, Buttony: cross, circle, square and triangle.
            case 12: return {83, 657, 80, 80, true};
            case 13: return {83, 821, 80, 80, true};
            case 14: return {247, 657, 80, 80, true};
            case 15: return {247, 821, 80, 80, true};
            // [GameXML] cd_icon_keyguide_00.xml:74-75 PS_Buttonlt、Buttonrt：L2 与 R2。
            // [GameXML] cd_icon_keyguide_00.xml:74-75 PS_Buttonlt, Buttonrt: L2 and R2.
            case 16: return {165, 821, 80, 80, true};
            case 17: return {247, 411, 80, 80, true};
            default: return {0, 0, 0, 0, false};
        }
    }

    switch (bit) {

        // 手柄方向键上
        // D-pad up
        case 0: return { 329.0f, 821.0f, 80.0f, 80.0f, true };
        // 手柄方向键下
        // D-pad down
        case 1: return { 903.0f, 247.0f, 80.0f, 80.0f, true };
        // 手柄方向键左
        // D-pad left
        case 2: return { 329.0f, 411.0f, 80.0f, 80.0f, true };
        // 手柄方向键右
        // D-pad right
        case 3: return { 329.0f, 657.0f, 80.0f, 80.0f, true };
        // Start 键
        // Start button
        case 4: return { 493.0f, 821.0f, 80.0f, 80.0f, true };
        // Select（View）键
        // Select (View) button
        case 5: return { 493.0f, 739.0f, 80.0f, 80.0f, true };
        // 左摇杆按下
        // Left stick press
        case 6: return { 821.0f, 329.0f, 80.0f, 80.0f, true };
        // 右摇杆按下
        // Right stick press
        case 7: return { 575.0f, 411.0f, 80.0f, 80.0f, true };
        // 左肩键 LB
        // Left bumper LB
        case 8: return { 493.0f, 329.0f, 80.0f, 80.0f, true };
        // 右肩键 RB
        // Right bumper RB
        case 9: return { 411.0f, 739.0f, 80.0f, 80.0f, true };
        // A 键
        // A button
        case 12: return { 493.0f, 247.0f, 80.0f, 80.0f, true };
        // B 键
        // B button
        case 13: return { 657.0f, 247.0f, 80.0f, 80.0f, true };
        // X 键
        // X button
        case 14: return { 493.0f, 903.0f, 80.0f, 80.0f, true };
        // Y 键
        // Y button
        case 15: return { 657.0f, 493.0f, 80.0f, 80.0f, true };
        // 左扳机 LT
        // Left trigger LT
        case 16: return { 411.0f, 575.0f, 80.0f, 80.0f, true };
        // 右扳机 RT
        // Right trigger RT
        case 17: return { 493.0f, 575.0f, 80.0f, 80.0f, true };
        // 无对应图标
        // No matching icon
        default: return { 0, 0, 0, 0, false };
    }
}
} // namespace cmm
