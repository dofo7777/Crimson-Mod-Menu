#pragma once

#include <d2d1.h>
#include <cstdint>

namespace cmm {

// 图集枚举（顺序必须与 OverlayAssets::LoadResources 的 resIds 一一对应）
enum class AtlasId : std::uint8_t {
    CommonBg00 = 0,
    Keyguide00,
    Keyguide01,
    IconCommon00,
    ItemSlot00,
    Pattern00,
    MainMenuDimmed,
    CursorDefault,
    Common00,

    // 预乘（CPU multiply 提前算好的平铺块）：与 CSS background-blend-mode multiply 等价
    NoisePremultDark,      // noise_01 × #171717（设置页背景）
    NoisePremultGaugeBack, // noise_01 × #626262（gauge 背）
    DiagPremultBand,       // diagonal_03_1 × #3f3b36（滑条行右带）
    InkRowPremult,         // cd_ink_bg_setting_list_mask × #252423 + 左渐隐（设置行背景，一次一张整行）
    Count
};

// 精灵图标定义
enum class SpriteId : std::uint16_t {
    None = 0,

    // cd_common_bg_00
    CommonBg_Dimmed,
    CommonBg_SlotListMask,
    CommonBg_DecoGradientRight01,
    CommonBg_DecoGradientRight02,
    CommonBg_CircleHalf01,
    CommonBg_CircleHalfUnderline,
    CommonBg_Shine00,
    CommonBg_LineMask,

    // cd_icon_common_00
    OptionButton_Left,
    OptionButton_Right,
    Checkbox_Check,
    Quest_Complete,
    Dropdown_Arrow,

    // cd_icon_keyguide_00 (手柄按键)
    Pad_A,
    Pad_B,
    Pad_X,
    Pad_Y,
    Pad_LB,
    Pad_RB,
    Pad_LT,
    Pad_RT,
    Pad_Dpad_Left,
    Pad_Dpad_Right,
    Pad_Dpad_Up,
    Pad_Dpad_Down,
    Pad_LeftStick,
    Pad_RightStick,
    Pad_Start,
    Pad_Select,
    Pad_Plus,

    // cd_icon_keyguide_01 (键鼠按键)
    Key_F5,
    Key_Esc,
    Key_Enter,
    Key_Q,
    Key_E,
    Key_R,
    Key_S,
    Key_Up,
    Key_Down,
    Key_Left,
    Key_Right,
    Mouse_Left,
    Mouse_Right,
    Mouse_Wheel,

    // cd_itemslot_00（设置列表水墨遮罩）
    ItemSlot_InkSettingListMask,

    // cd_common_pattern_00（噪点 / 斜纹平铺纹理）
    Pattern_Noise01,
    Pattern_Diagonal01,
    Pattern_Diagonal01Alpha,
    Pattern_Diagonal02,
    Pattern_Hor01,
    Pattern_Ver01,
    Pattern_SquareDot,

    // cd_commonimage_mainmenu_dimmed（主菜单暗角遮罩，整图拉伸）
    Dimmed_MainMenu,

    // cd_common_mouse_cursor_normal（游戏原生光标 32x32，热点 0,0）
    Cursor_Default,

    // cd_common_00（滑条光标等通用件）
    Common00_SliderCursor,

    // 平铺 tile 新开（DrawTiled 专用，整图平铺）
    Tile_Noise_Dark,
    Tile_Noise_GaugeBack,
    Tile_Band_Diag,

    // 预乘水墨行背景（整行一张，一次性绘制）
    InkRow_Sheet
};

struct SpriteInfo {
    AtlasId atlas = AtlasId::CommonBg00;
    D2D1_RECT_F rect{0, 0, 0, 0};
};

inline SpriteInfo GetSpriteInfo(SpriteId id) {
    switch (id) {
        // cd_common_bg_00
        case SpriteId::CommonBg_Dimmed:
            return { AtlasId::CommonBg00, { 606.0f, 695.0f, 606.0f + 192.0f, 695.0f + 108.0f } };
        case SpriteId::CommonBg_SlotListMask:
            return { AtlasId::CommonBg00, { 606.0f, 805.0f, 606.0f + 150.0f, 805.0f + 40.0f } };
        case SpriteId::CommonBg_DecoGradientRight01:
            return { AtlasId::CommonBg00, { 257.0f, 1006.0f, 257.0f + 700.0f, 1006.0f + 5.0f } };
        case SpriteId::CommonBg_DecoGradientRight02:
            return { AtlasId::CommonBg00, { 257.0f, 1013.0f, 257.0f + 700.0f, 1013.0f + 5.0f } };
        case SpriteId::CommonBg_CircleHalf01:
            return { AtlasId::CommonBg00, { 257.0f, 877.0f, 257.0f + 254.0f, 877.0f + 127.0f } };
        case SpriteId::CommonBg_CircleHalfUnderline:
            return { AtlasId::CommonBg00, { 513.0f, 914.0f, 513.0f + 128.0f, 914.0f + 64.0f } };
        case SpriteId::CommonBg_Shine00:
            return { AtlasId::CommonBg00, { 769.0f, 914.0f, 769.0f + 159.0f, 914.0f + 50.0f } };
        case SpriteId::CommonBg_LineMask:
            return { AtlasId::CommonBg00, { 513.0f, 862.0f, 513.0f + 456.0f, 862.0f + 50.0f } };

        // cd_icon_common_00（严格按 SettingsView.css：ArrowLeft 用 button_r，ArrowRight 用 button_l）
        case SpriteId::OptionButton_Left:
            return { AtlasId::IconCommon00, { 761.0f, 155.0f, 761.0f + 45.0f, 155.0f + 62.0f } };
        case SpriteId::OptionButton_Right:
            return { AtlasId::IconCommon00, { 755.0f, 259.0f, 755.0f + 45.0f, 259.0f + 62.0f } };
        case SpriteId::Checkbox_Check:
            return { AtlasId::IconCommon00, { 307.0f, 715.0f, 307.0f + 96.0f, 715.0f + 96.0f } };
        case SpriteId::Quest_Complete:
            return { AtlasId::IconCommon00, { 429.0f, 79.0f, 429.0f + 22.0f, 79.0f + 22.0f } };
        case SpriteId::Dropdown_Arrow:
            return { AtlasId::IconCommon00, { 774.0f, 961.0f, 774.0f + 60.0f, 961.0f + 60.0f } };

        // cd_icon_keyguide_00 (Gamepad)
        case SpriteId::Pad_A:
            return { AtlasId::Keyguide00, { 493.0f, 247.0f, 493.0f + 80.0f, 247.0f + 80.0f } };
        case SpriteId::Pad_B:
            return { AtlasId::Keyguide00, { 657.0f, 247.0f, 657.0f + 80.0f, 247.0f + 80.0f } };
        case SpriteId::Pad_X:
            return { AtlasId::Keyguide00, { 493.0f, 903.0f, 493.0f + 80.0f, 903.0f + 80.0f } };
        case SpriteId::Pad_Y:
            return { AtlasId::Keyguide00, { 657.0f, 493.0f, 657.0f + 80.0f, 493.0f + 80.0f } };
        case SpriteId::Pad_LB:
            return { AtlasId::Keyguide00, { 493.0f, 329.0f, 493.0f + 80.0f, 329.0f + 80.0f } };
        case SpriteId::Pad_RB:
            return { AtlasId::Keyguide00, { 411.0f, 739.0f, 411.0f + 80.0f, 739.0f + 80.0f } };
        case SpriteId::Pad_LT:
            return { AtlasId::Keyguide00, { 411.0f, 575.0f, 411.0f + 80.0f, 575.0f + 80.0f } };
        case SpriteId::Pad_RT:
            return { AtlasId::Keyguide00, { 493.0f, 575.0f, 493.0f + 80.0f, 575.0f + 80.0f } };
        case SpriteId::Pad_Dpad_Left:
            return { AtlasId::Keyguide00, { 329.0f, 411.0f, 329.0f + 80.0f, 411.0f + 80.0f } };
        case SpriteId::Pad_Dpad_Right:
            return { AtlasId::Keyguide00, { 329.0f, 657.0f, 329.0f + 80.0f, 657.0f + 80.0f } };
        case SpriteId::Pad_Dpad_Up:
            return { AtlasId::Keyguide00, { 329.0f, 821.0f, 329.0f + 80.0f, 821.0f + 80.0f } };
        case SpriteId::Pad_Dpad_Down:
            return { AtlasId::Keyguide00, { 903.0f, 247.0f, 903.0f + 80.0f, 247.0f + 80.0f } };
        case SpriteId::Pad_LeftStick:
            return { AtlasId::Keyguide00, { 657.0f, 329.0f, 657.0f + 80.0f, 329.0f + 80.0f } };
        case SpriteId::Pad_RightStick:
            return { AtlasId::Keyguide00, { 411.0f, 903.0f, 411.0f + 80.0f, 903.0f + 80.0f } };
        case SpriteId::Pad_Start:
            return { AtlasId::Keyguide00, { 493.0f, 821.0f, 493.0f + 80.0f, 821.0f + 80.0f } };
        case SpriteId::Pad_Select:
            return { AtlasId::Keyguide00, { 493.0f, 739.0f, 493.0f + 80.0f, 739.0f + 80.0f } };
        case SpriteId::Pad_Plus:
            return { AtlasId::Keyguide00, { 83.0f, 411.0f, 83.0f + 80.0f, 411.0f + 80.0f } };

        // cd_icon_keyguide_01 (PC)
        case SpriteId::Key_F5:
            return { AtlasId::Keyguide01, { 411.0f, 395.0f, 411.0f + 80.0f, 395.0f + 80.0f } };
        case SpriteId::Key_Esc:
            return { AtlasId::Keyguide01, { 367.0f, 83.0f, 367.0f + 120.0f, 83.0f + 72.0f } };
        case SpriteId::Key_Enter:
            return { AtlasId::Keyguide01, { 657.0f, 321.0f, 657.0f + 80.0f, 321.0f + 80.0f } };
        case SpriteId::Key_Q:
            return { AtlasId::Keyguide01, { 575.0f, 731.0f, 575.0f + 80.0f, 731.0f + 80.0f } };
        case SpriteId::Key_E:
            return { AtlasId::Keyguide01, { 575.0f, 321.0f, 575.0f + 80.0f, 321.0f + 80.0f } };
        case SpriteId::Key_R:
            return { AtlasId::Keyguide01, { 739.0f, 731.0f, 739.0f + 80.0f, 731.0f + 80.0f } };
        case SpriteId::Key_S:
            return { AtlasId::Keyguide01, { 1.0f, 805.0f, 1.0f + 80.0f, 805.0f + 80.0f } };
        case SpriteId::Key_Up:
            return { AtlasId::Keyguide01, { 411.0f, 805.0f, 411.0f + 80.0f, 805.0f + 80.0f } };
        case SpriteId::Key_Down:
            return { AtlasId::Keyguide01, { 493.0f, 313.0f, 493.0f + 80.0f, 313.0f + 80.0f } };
        case SpriteId::Key_Left:
            return { AtlasId::Keyguide01, { 493.0f, 477.0f, 493.0f + 80.0f, 477.0f + 80.0f } };
        case SpriteId::Key_Right:
            return { AtlasId::Keyguide01, { 903.0f, 731.0f, 903.0f + 80.0f, 731.0f + 80.0f } };
        case SpriteId::Mouse_Left:
            return { AtlasId::Keyguide01, { 821.0f, 485.0f, 821.0f + 80.0f, 485.0f + 80.0f } };
        case SpriteId::Mouse_Right:
            return { AtlasId::Keyguide01, { 83.0f, 559.0f, 83.0f + 80.0f, 559.0f + 80.0f } };
        case SpriteId::Mouse_Wheel:
            return { AtlasId::Keyguide01, { 247.0f, 559.0f, 247.0f + 80.0f, 559.0f + 80.0f } };

        // cd_itemslot_00：cd_ink_bg_setting_list_mask（设置列表行水墨背景，拉伸使用）
        case SpriteId::ItemSlot_InkSettingListMask:
            return { AtlasId::ItemSlot00, { 1.0f, 162.0f, 1001.0f, 264.0f } };

        // cd_common_pattern_00（平铺小图块，GetRect 为 x,y,w,h）
        case SpriteId::Pattern_Noise01:
            return { AtlasId::Pattern00, { 1.0f, 1.0f, 257.0f, 257.0f } };
        case SpriteId::Pattern_Diagonal01:
            return { AtlasId::Pattern00, { 822.0f, 131.0f, 882.0f, 191.0f } };
        case SpriteId::Pattern_Diagonal01Alpha:
            return { AtlasId::Pattern00, { 822.0f, 193.0f, 882.0f, 253.0f } };
        case SpriteId::Pattern_Diagonal02:
            return { AtlasId::Pattern00, { 946.0f, 329.0f, 1006.0f, 389.0f } };
        case SpriteId::Pattern_Hor01:
            return { AtlasId::Pattern00, { 53.0f, 1020.0f, 103.0f, 1021.0f } };
        case SpriteId::Pattern_Ver01:
            return { AtlasId::Pattern00, { 1018.0f, 1.0f, 1019.0f, 51.0f } };
        case SpriteId::Pattern_SquareDot:
            return { AtlasId::Pattern00, { 143.0f, 1016.0f, 155.0f, 1020.0f } };

        // cd_commonimage_mainmenu_dimmed（整图 1024x1024）
        case SpriteId::Dimmed_MainMenu:
            return { AtlasId::MainMenuDimmed, { 0.0f, 0.0f, 1024.0f, 1024.0f } };

        // 游戏原生鼠标光标（32x32，热点 0,0）
        case SpriteId::Cursor_Default:
            return { AtlasId::CursorDefault, { 0.0f, 0.0f, 32.0f, 32.0f } };

        // cd_common_00（滑条光标等通用件）
        case SpriteId::Common00_SliderCursor:
            return { AtlasId::Common00, { 772.0f, 264.0f, 794.0f, 302.0f } };

        // 预乘平铺块（整图为 tile）
        case SpriteId::Tile_Noise_Dark:
            return { AtlasId::NoisePremultDark, { 0.0f, 0.0f, 256.0f, 256.0f } };
        case SpriteId::Tile_Noise_GaugeBack:
            return { AtlasId::NoisePremultGaugeBack, { 0.0f, 0.0f, 256.0f, 256.0f } };
        case SpriteId::Tile_Band_Diag:
            return { AtlasId::DiagPremultBand, { 0.0f, 0.0f, 60.0f, 60.0f } };

        // cd_ink_bg_setting_list_mask 实际材质（图集 y0..158 实心+噪点洗边）× #252423 + 左渐隐预乘
        case SpriteId::InkRow_Sheet:
            return { AtlasId::InkRowPremult, { 0.0f, 0.0f, 1000.0f, 158.0f } };

        default:
            return { AtlasId::CommonBg00, { 0.0f, 0.0f, 0.0f, 0.0f } };
    }
}

} // namespace cmm
