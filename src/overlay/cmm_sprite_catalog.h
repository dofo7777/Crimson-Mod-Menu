// 精灵图集目录：枚举从游戏提取的 UI 图集（atlas）与各精灵的 UV 矩形，供叠加层渲染使用
// Sprite atlas catalog: enums of game-extracted UI atlases and each sprite's UV rect, used by the overlay renderer
#pragma once

#include "rendering/cmm_types.h"
#include <cstdint>
#include "cmm_key_icons.h"

namespace cmm {

// 图集枚举（顺序必须与 OverlayAssets::LoadResources 的 resIds 一一对应）
// Atlas enum (order must match the resIds array in OverlayAssets::LoadResources one-to-one)
enum class AtlasId : std::uint8_t {
    // 基础图集，名称即游戏资源文件名
    // Base atlases, each named after its game resource file
    CommonBg00 = 0,
    Keyguide00,
    Keyguide01,
    IconCommon00,
    ItemSlot00,
    Pattern00,
    MainMenuDimmed,
    CursorDefault,
    Common00,

    // 预乘平铺块（CPU 侧预先完成 multiply 混合）：等价于 CSS background-blend-mode: multiply
    // Premultiplied tiles (multiply blend precomputed on CPU): equivalent to CSS background-blend-mode: multiply
    NoisePremultDark,      // noise_01 × #171717（设置页背景）
                           // noise_01 × #171717 (settings page background)
    NoisePremultGaugeBack, // noise_01 × #626262（gauge 背）
                           // noise_01 × #626262 (gauge background)
    DiagPremultBand,       // diagonal_03_1 × #3f3b36（滑条行右带）
                           // diagonal_03_1 × #3f3b36 (right band of slider rows)
    // 用户要求的原创功能图集；[GameCSS] settingsview.css:40-45 仅为箭头笔触与着色参考。
    // Original function atlas requested by the user; [GameCSS] settingsview.css:40-45 only references arrow strokes and tint.
    FunctionIcons,
    // [GameXML] cd_hud_itemquickslot_03.xml:7,9,11：原生页签聚焦光晕与物品轮盘扇区图集。
    // [GameXML] cd_hud_itemquickslot_03.xml:7,9,11: native tab focus-light and item wheel segment atlas.
    ItemQuickslot03,
    // [GameXML] cd_image_playguideimage.xml:283；[GameCSS] cdcommon_font.css:12、cdcommon.css:122：Ahplla 拼图设计与游戏纹章的 SVG 烘焙图。
    // [GameXML] cd_image_playguideimage.xml:283; [GameCSS] cdcommon_font.css:12, cdcommon.css:122: SVG bake of Ahplla's puzzle design and the game emblem.
    AboutIcon,
    // [GameXML] cd_ink_bg_02.xml:2：知识弹窗图片的水墨遮罩。
    // [GameXML] cd_ink_bg_02.xml:2: ink mask behind the knowledge popup image.
    KnowledgeInk,
    // [GameXML] Image/Knowledgeimage/cd_knowledgeimage_character_bg.xml:2：知识弹窗图片的底图。
    // [GameXML] Image/Knowledgeimage/cd_knowledgeimage_character_bg.xml:2: base image behind the knowledge popup picture.
    KnowledgeImageBg,
    // [GameXML] cd_tootip_decoline.xml:2：知识弹窗圆噪点装饰的遮罩。
    // [GameXML] cd_tootip_decoline.xml:2: mask of the knowledge popup noise circle.
    TooltipDecoline,
    // [GameCSS] templatecommon.css:1893 .quickslot-item-list-bg-8：8 格轮盘 650px 环底暗盘（900x900 取整块）。
    // [GameCSS] templatecommon.css:1893 .quickslot-item-list-bg-8: 650px ring wash behind the 8-slot wheel (the whole 900x900 sheet).
    ItemQuickslotWash,
    KeyboardIcons,
    // [GameXML] texture/cd_uitexture_interaction_00.xml:1-3：交互气泡三层原始底板，顺序与资源表一致。
    // [GameXML] texture/cd_uitexture_interaction_00.xml:1-3: three original interaction-bubble layers in resource order.
    Interaction00,
    // 图集数量哨兵（不加载为真实图集）
    // Atlas count sentinel (not loaded as a real atlas)
    Count
};

// 精灵图标定义
// Sprite icon definitions
enum class SpriteId : std::uint16_t {
    // 无精灵
    // No sprite
    None = 0,
    // [GameCSS] subsettingsview.css:59-60 #SettingHDRImagePeakLuminance：关于页徽记使用原生 256px 图标框。
    // [GameCSS] subsettingsview.css:59-60 #SettingHDRImagePeakLuminance: the About emblem uses the native 256px icon box.
    AboutIcon,
    // [GameCSS] keyguide.css:366-376；[GameXML] cd_icon_keyguide_00.xml:3-4、cd_icon_keyguide_01.xml:98-99：按键计时器原图。
    // [GameCSS] keyguide.css:366-376; [GameXML] cd_icon_keyguide_00.xml:3-4, cd_icon_keyguide_01.xml:98-99: original hold-timer sprites.
    KeyProgressBg,
    KeyProgressBar,
    PadProgressBg,
    PadProgressBar,

    // 原创功能符号；[GameCSS] templatecommon.css:364 的 27px 图标框与 settingsview.css:40-45 的色彩作为风格参考。
    // Original function symbols; [GameCSS] templatecommon.css:364 supplies the 27px box and settingsview.css:40-45 supplies style colors.
    Function_Back,
    Function_Forward,
    Function_Expand,
    Function_Collapse,
    Function_Folder,
    Function_File,
    Function_Drive,
    Function_Keyboard,
    Function_Shift,
    Function_Backspace,
    Function_Space,
    Function_Newline,
    Function_Clear,
    Function_Confirm,
    Function_Cancel,
    // 用户要求的原创字体符号；[GameCSS] templatecommon.css:364 为 27px，settingsview.css:40-45 提供现有图标配色。
    // Original font symbol requested by the user; [GameCSS] templatecommon.css:364 supplies 27px sizing and settingsview.css:40-45 supplies existing icon colors.
    Function_Font,

    // cd_common_bg_00
    // common background atlas (cd_common_bg_00)
    CommonBg_Dimmed,
    CommonBg_SlotListMask,
    CommonBg_DecoGradientRight01,
    CommonBg_DecoGradientRight02,
    CommonBg_CircleHalf01,
    CommonBg_CircleHalfUnderline,
    CommonBg_Shine00,
    CommonBg_LineMask,

    // cd_icon_common_00
    // common icons atlas (cd_icon_common_00)
    OptionButton_Left,
    OptionButton_Right,
    Checkbox_Check,
    Quest_Complete,
    Dropdown_Arrow,

    // cd_icon_keyguide_00 (手柄按键)
    // cd_icon_keyguide_00 (gamepad buttons)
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
    Pad_Dpad_LeftRight,
    Pad_LeftStick,
    Pad_RightStick,
    Pad_Start,
    Pad_Select,
    Pad_Plus,

    // cd_icon_keyguide_01 (键鼠按键)
    // cd_icon_keyguide_01 (keyboard and mouse keys)
    Key_F5,
    Key_Esc,
    Key_Enter,
    Key_Q,
    Key_E,
    Key_R,
    Key_S,
    Key_A_D,
    Key_Up,
    Key_Down,
    Key_Left,
    Key_Right,
    Mouse_Left,
    Mouse_Right,
    Mouse_Wheel,

    // cd_itemslot_00（设置列表水墨遮罩）
    // cd_itemslot_00 (ink mask for the settings list)
    ItemSlot_InkSettingListMask,

    // cd_common_pattern_00（噪点与斜纹平铺纹理）
    // cd_common_pattern_00 (noise and diagonal tiling patterns)
    Pattern_Noise01,
    Pattern_Noise00,
    Pattern_Diagonal01,
    Pattern_Diagonal01Alpha,
    Pattern_Diagonal02,
    Pattern_Hor01,
    Pattern_Ver01,
    Pattern_SquareDot,
    // [GameCSS] knowledgepanel2.css:174 #KnowledgeInfoDiscriptionText 的斜纹底图。
    // [GameCSS] knowledgepanel2.css:174 diagonal tile of #KnowledgeInfoDiscriptionText.
    Pattern_Diagonal06,
    // [GameCSS] cdcommon.css:46 .common-decoline-noise 的噪点底图。
    // [GameCSS] cdcommon.css:46 noise tile of .common-decoline-noise.
    Pattern_Noise02Alpha,
    // [GameXML] cd_common_pattern_00.xml:33 cd_common_pattern_noise_02 GetRect 435,864,128,128。
    // [GameXML] cd_common_pattern_00.xml:33 cd_common_pattern_noise_02 GetRect 435,864,128,128.
    Pattern_Noise02,
    // [GameCSS] knowledgepanel2.css:163 .knowledge-info-image-ink-bg 的水墨遮罩整图。
    // [GameCSS] knowledgepanel2.css:163 whole ink mask of .knowledge-info-image-ink-bg.
    KnowledgeInkMask,
    // [GameCSS] knowledgepanel2.css:163 .knowledge-info-image-ink-bg 的底图整图。
    // [GameCSS] knowledgepanel2.css:163 whole base image of .knowledge-info-image-ink-bg.
    KnowledgeCharacterBg,
    // [GameCSS] knowledgepanel2.css:188 圆噪点装饰的遮罩整图。
    // [GameCSS] knowledgepanel2.css:188 whole mask of the noise circle decoration.
    TooltipDecolineMask,

    // cd_commonimage_mainmenu_dimmed（主菜单暗角遮罩，整图拉伸）
    // cd_commonimage_mainmenu_dimmed (main menu vignette, stretched as a whole)
    Dimmed_MainMenu,

    // cd_common_mouse_cursor_normal（游戏原生光标 32x32，热点 0,0）
    // cd_common_mouse_cursor_normal (native game cursor 32x32, hotspot 0,0)
    Cursor_Default,

    // cd_common_00（滑条光标等通用件）
    // cd_common_00 (slider cursor and other common widgets)
    Common00_SliderCursor,

    // 平铺 tile 新开（DrawTiled 专用，整图平铺）
    // newly added tiles for DrawTiled (the whole image is tiled)
    Tile_Noise_Dark,
    Tile_Noise_GaugeBack,
    Tile_Band_Diag,

    // 预乘水墨行背景（整行一张，一次性绘制）
    // premultiplied ink row background (one full row drawn at once)
    InkRow_Sheet,

    // cd_inventory_button_bg_00（游戏原生按键底板纹理 406x102）
    // cd_inventory_button_bg_00 (native game button background texture 406x102)
    ItemSlot_InventoryButtonBg00,

    // cd_slot_bg_main_quest_list_00（游戏主任务卡片/模态大面板背景 1000x159）
    // cd_slot_bg_main_quest_list_00 (game main quest card / large modal panel background 1000x159)
    ItemSlot_MainQuestListCard,

    // cd_slot_bg_horizon_08（游戏横向细条卡片底纹 419x47）
    // cd_slot_bg_horizon_08 (game horizontal thin strip card background 419x47)
    ItemSlot_Horizon08,

    // cd_common_dialog_pattern_bg_01（游戏对话框花纹装饰 124x65）
    // cd_common_dialog_pattern_bg_01 (game dialog pattern decoration 124x65)
    Common00_DialogPattern01,

    // cd_common_dialog_pattern_bg_02（游戏对话框花纹装饰 70x39）
    // cd_common_dialog_pattern_bg_02 (game dialog pattern decoration 70x39)
    Common00_DialogPattern02,

    // cd_common_tooltip_title_bg_04（提示框/弹窗标题背景横条 497x56）
    // cd_common_tooltip_title_bg_04 (tooltip / popup title background strip 497x56)
    Common00_TooltipTitleBg04,

    // [GameCSS] knowledgepanel2.css:175 #KnowledgeInfoTitleBg：知识弹窗标题牌 417x71。
    // [GameCSS] knowledgepanel2.css:175 #KnowledgeInfoTitleBg: knowledge popup title plaque 417x71.
    Common00_TooltipTitleBg08,
    // [GameXML] cd_hud_itemquickslot_03.xml:9 cd_hud_itemquickslot_selected_bg（8 格物品轮盘的扇区底板 320x228）
    // [GameXML] cd_hud_itemquickslot_03.xml:9 cd_hud_itemquickslot_selected_bg (segment plate of the 8-slot item wheel 320x228)
    Quickslot_Segment,
    // [GameXML] cd_hud_itemquickslot_03.xml:7 cd_hud_itemquickslot_focus_bg（8 格物品轮盘的金边聚焦扇区 320x210）
    // [GameXML] cd_hud_itemquickslot_03.xml:7 cd_hud_itemquickslot_focus_bg (gold-rimmed focus segment of the 8-slot item wheel 320x210)
    Quickslot_SegmentFocus,
    // [GameXML] cd_common_00.xml:8 cd_common_gauge_00（轮盘指针线 546x8）
    // [GameXML] cd_common_00.xml:8 cd_common_gauge_00 (radial cursor line 546x8)
    Common00_Gauge00,
    // [GameCSS] itemquickslotview2.css:474 .radial-cursor-line：cd_common_queickslot_cursor_line（546x18 渐细指针线）
    // [GameCSS] itemquickslotview2.css:474 .radial-cursor-line: cd_common_queickslot_cursor_line (546x18 tapered pointer line)
    Common00_QuickslotCursorLine,
    // [GameCSS] itemquickslotview2.css:475 .radial-cursor-center：cd_common_queickslot_cursor_point1（24x24 中心点）
    // [GameCSS] itemquickslotview2.css:475 .radial-cursor-center: cd_common_queickslot_cursor_point1 (24x24 center dot)
    Common00_QuickslotCursorPoint,
    // [GameCSS] itemquickslotview2.css:476 .radial-cursor-tip：cd_common_queickslot_cursor_point2（40x40 指针尖端）
    // [GameCSS] itemquickslotview2.css:476 .radial-cursor-tip: cd_common_queickslot_cursor_point2 (40x40 pointer tip)
    Common00_QuickslotCursorTip,
    // [GameCSS] itemquickslotview2.css:477 .radial-cursor-tip.cpp-enter-slot：cd_common_queickslot_cursor_arrow（50x50 命中格时的箭头）
    // [GameCSS] itemquickslotview2.css:477 .radial-cursor-tip.cpp-enter-slot: cd_common_queickslot_cursor_arrow (50x50 arrow while a slot is hit)
    Common00_QuickslotCursorArrow,
    // [GameXML] cd_hud_itemquickslot_03.xml:12 GetRect="815,895,200,66"：轮盘页签的 90x30 选中底板。
    // [GameXML] cd_hud_itemquickslot_03.xml:12 GetRect="815,895,200,66": the 90x30 checked plate of the radial tab.
    Quickslot_TabCheck,
    // [GameXML] cd_hud_itemquickslot_03.xml:13 GetRect="847,443,160,160"：轮盘页签的 55x55 焦点圆环。
    // [GameXML] cd_hud_itemquickslot_03.xml:13 GetRect="847,443,160,160": the 55x55 focus ring of the radial tab.
    Quickslot_TabRim,
    // [GameXML] cd_hud_itemquickslot_03.xml:14 GetRect="1,773,200,200"：轮盘页签的 170x170 金色焦点光晕。
    // [GameXML] cd_hud_itemquickslot_03.xml:14 GetRect="1,773,200,200": the 170x170 gold focus light of the radial tab.
    Quickslot_TabLight,
    // [GameXML] texture/cd_uitexture_interaction_00.xml:1-3：交互气泡中央、左侧与右侧三层底板。
    // [GameXML] texture/cd_uitexture_interaction_00.xml:1-3: center, left and right layers of the interaction bubble.
    Interaction_BubbleCenter,
    Interaction_BubbleLeft,
    Interaction_BubbleRight,
    // [GameXML] texture/cd_uitexture_interaction_00.xml:4,6：按下态独立的左右两层底板。
    // [GameXML] texture/cd_uitexture_interaction_00.xml:4,6: separate left and right plates for the pressed state.
    Interaction_BubbleLeftTrigger,
    Interaction_BubbleRightTrigger,
    // [GameCSS] templatecommon.css:1893 轮盘环底暗盘：整张 650px 材质。
    // [GameCSS] templatecommon.css:1893 the ring wash of the wheel: one 650px material.
    ItemQuickslot_Wash
};

// 精灵信息：所属图集 + 图集内源矩形（虚拟 1080p 坐标）
// Sprite info: owning atlas + source rect inside it (virtual 1080p coordinates)
struct SpriteInfo {
    // 所属图集
    // Owning atlas
    AtlasId atlas = AtlasId::CommonBg00;
    // 源矩形（left, top, right, bottom）
    // Source rect (left, top, right, bottom)
    rendering::Rect rect{0, 0, 0, 0};
};

inline SpriteInfo GetKeyboardBindingIcon(unsigned vk, wchar_t punctuation) {
    if (vk == VK_APPS) return {AtlasId::KeyboardIcons, {84, 0, 164, 80}};
    if (IsKeyboardPunctuationKey(vk)) {
        // The game atlas uses fixed US legends, so look them up by symbol.
        switch (punctuation) {
            case L'~': return {AtlasId::KeyboardIcons, {0, 0, 80, 80}};
            case L'[': vk = VK_OEM_4; break;
            case L']': vk = VK_OEM_6; break;
            case L'\\': vk = VK_OEM_5; break;
            case L'/': vk = VK_OEM_2; break;
            default: return {};
        }
    }
    const auto r = KeyIconRectForVK(vk);
    return r.valid ? SpriteInfo{AtlasId::Keyguide01, {r.x, r.y, r.x + r.w, r.y + r.h}} : SpriteInfo{};
}

// 查询精灵的图集与 UV 矩形；未知 id 落到 default 返回空矩形
// Look up a sprite's atlas and UV rect; unknown ids hit default and return an empty rect
inline SpriteInfo GetSpriteInfo(SpriteId id) {
    // [GameCSS] cdcommon.css:148-188,262-296 .keyguide-xbox-* 与 .keyguide-ps5-*：普通精灵与按键绑定共用风格映射。
    // [GameCSS] cdcommon.css:148-188,262-296 .keyguide-xbox-* and .keyguide-ps5-*: sprites and bindings share the style mapping.
    const auto padSprite = [](unsigned bit) {
        const auto r = PadIconRectForBit(bit);
        return SpriteInfo{AtlasId::Keyguide00, {r.x, r.y, r.x + r.w, r.y + r.h}};
    };
    // [GameXML] cd_image_playguideimage.xml:283；用户要求的 SVG 拼图遮罩合成为独立 1024px 图像，使用完整 UV。
    // [GameXML] cd_image_playguideimage.xml:283; the requested SVG puzzle mask composes a standalone 1024px image using full UVs.
    if (id == SpriteId::AboutIcon) return {AtlasId::AboutIcon, {0, 0, 1024, 1024}};
    // [GameXML] cd_icon_keyguide_01.xml:98-99、cd_icon_keyguide_00.xml:3-4：保留 80×80 原始裁片。
    // [GameXML] cd_icon_keyguide_01.xml:98-99, cd_icon_keyguide_00.xml:3-4: retain the original 80×80 crops.
    if (id == SpriteId::KeyProgressBar) return {AtlasId::Keyguide01, {411, 723, 491, 803}};
    if (id == SpriteId::KeyProgressBg) return {AtlasId::Keyguide01, {493, 723, 573, 803}};
    if (id == SpriteId::PadProgressBar) return {AtlasId::Keyguide00, {83, 493, 163, 573}};
    if (id == SpriteId::PadProgressBg) return {AtlasId::Keyguide00, {83, 575, 163, 655}};
    // 原创 UV：generate-ui-icons.py 每种颜色输出 4×4 个 128px 单元；[GameCSS] templatecommon.css:364 为尺度参考，settingsview.css:40-45 为预烘焙 multiply 配色参考。
    // Original UVs: generate-ui-icons.py outputs 4x4 cells of 128px per color; [GameCSS] templatecommon.css:364 references sizing and settingsview.css:40-45 references baked multiply tint.
    if (id >= SpriteId::Function_Back && id <= SpriteId::Function_Font) {
        const auto index = static_cast<unsigned>(id) - static_cast<unsigned>(SpriteId::Function_Back);
        const float x = static_cast<float>(index % 4) * 128.0f;
        const float y = static_cast<float>(index / 4) * 128.0f;
        // 用户指定折叠显示 16×16；方向符号去除外围留白后统一缩放，保持有效笔画清晰。
        // User-specified folds display at 16x16; trim directional symbol padding before scaling to keep effective strokes clear.
        if (index < 4) return {AtlasId::FunctionIcons, {x + 16.0f, y + 16.0f, x + 112.0f, y + 112.0f}};
        return {AtlasId::FunctionIcons, {x, y, x + 128.0f, y + 128.0f}};
    }
    switch (id) {
        // cd_common_bg_00
        // common background atlas (cd_common_bg_00)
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

        // cd_icon_common_00（严格按 [GameCSS] settingsview.css：ArrowLeft 用 button_r，ArrowRight 用 button_l）
        // cd_icon_common_00 (strictly per [GameCSS] settingsview.css: ArrowLeft uses button_r, ArrowRight uses button_l)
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
        // cd_icon_keyguide_00 (gamepad icons)
        case SpriteId::Pad_A:
            return padSprite(12);
        case SpriteId::Pad_B:
            return padSprite(13);
        case SpriteId::Pad_X:
            return padSprite(14);
        case SpriteId::Pad_Y:
            return padSprite(15);
        case SpriteId::Pad_LB:
            return padSprite(8);
        case SpriteId::Pad_RB:
            return padSprite(9);
        case SpriteId::Pad_LT:
            return padSprite(16);
        case SpriteId::Pad_RT:
            return padSprite(17);
        case SpriteId::Pad_Dpad_Left:
            return padSprite(2);
        case SpriteId::Pad_Dpad_Right:
            return padSprite(3);
        case SpriteId::Pad_Dpad_Up:
            return padSprite(0);
        case SpriteId::Pad_Dpad_Down:
            return padSprite(1);
        // [GameXML] cd_icon_keyguide_00.xml:111 Common_Icon_Keyguide_XB_Padl_Padr (329, 493, 80, 80) 手柄左右方向组合图标
        // [GameXML] cd_icon_keyguide_00.xml:111 Common_Icon_Keyguide_XB_Padl_Padr (329, 493, 80, 80) gamepad left/right combined icon
        case SpriteId::Pad_Dpad_LeftRight:
            // [GameCSS] cdcommon.css:273 .keyguide-ps5-padl-padr；[GameXML] cd_icon_keyguide_00.xml:112 PS_Padl_Padr。
            // [GameCSS] cdcommon.css:273 .keyguide-ps5-padl-padr; [GameXML] cd_icon_keyguide_00.xml:112 PS_Padl_Padr.
            if (HostConfigStore::Instance().GetGamepadIconStyle() == GamepadIconStyle::PlayStation)
                return {AtlasId::Keyguide00, {493, 83, 573, 163}};
            return { AtlasId::Keyguide00, { 329.0f, 493.0f, 329.0f + 80.0f, 493.0f + 80.0f } };
        case SpriteId::Pad_LeftStick:
            // [GameCSS] cdcommon.css:283 .keyguide-ps5-leftstick；[GameXML] cd_icon_keyguide_00.xml:64 PS_Leftstick。
            // [GameCSS] cdcommon.css:283 .keyguide-ps5-leftstick; [GameXML] cd_icon_keyguide_00.xml:64 PS_Leftstick.
            if (HostConfigStore::Instance().GetGamepadIconStyle() == GamepadIconStyle::PlayStation)
                return {AtlasId::Keyguide00, {165, 411, 245, 491}};
            return { AtlasId::Keyguide00, { 657.0f, 329.0f, 657.0f + 80.0f, 329.0f + 80.0f } };
        case SpriteId::Pad_RightStick:
            // [GameCSS] cdcommon.css:286 .keyguide-ps5-rightstick；[GameXML] cd_icon_keyguide_00.xml:69 PS_Rightstick。
            // [GameCSS] cdcommon.css:286 .keyguide-ps5-rightstick; [GameXML] cd_icon_keyguide_00.xml:69 PS_Rightstick.
            if (HostConfigStore::Instance().GetGamepadIconStyle() == GamepadIconStyle::PlayStation)
                return {AtlasId::Keyguide00, {575, 165, 655, 245}};
            return { AtlasId::Keyguide00, { 411.0f, 903.0f, 411.0f + 80.0f, 903.0f + 80.0f } };
        case SpriteId::Pad_Start:
            return padSprite(4);
        case SpriteId::Pad_Select:
            return padSprite(5);
        case SpriteId::Pad_Plus:
            return { AtlasId::Keyguide00, { 83.0f, 411.0f, 83.0f + 80.0f, 411.0f + 80.0f } };

        // cd_icon_keyguide_01 (PC)
        // cd_icon_keyguide_01 (PC keyboard and mouse icons)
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
        // [GameXML] cd_icon_keyguide_01.xml:236 Common_Icon_Keyguide_Keyboard_A_D (493, 231, 80, 80) 键盘 A/D 左右组合图标
        // [GameXML] cd_icon_keyguide_01.xml:236 Common_Icon_Keyguide_Keyboard_A_D (493, 231, 80, 80) keyboard A/D left/right combined icon
        case SpriteId::Key_A_D:
            return { AtlasId::Keyguide01, { 493.0f, 231.0f, 493.0f + 80.0f, 231.0f + 80.0f } };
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
        // cd_itemslot_00: cd_ink_bg_setting_list_mask (ink background of a settings list row, stretched)
        case SpriteId::ItemSlot_InkSettingListMask:
            return { AtlasId::ItemSlot00, { 1.0f, 162.0f, 1001.0f, 264.0f } };

        // cd_common_pattern_00（平铺小图块，GetRect 为 x,y,w,h）
        // cd_common_pattern_00 (tiling blocks; the rect is x,y,w,h)
        case SpriteId::Pattern_Noise01:
            return { AtlasId::Pattern00, { 1.0f, 1.0f, 257.0f, 257.0f } };
        // [GameCSS] cdcommon.css:75,78 使用 noise_00；[GameTexture] cd_common_pattern_00.xml:37 为 100×100 裁剪。
        // [GameCSS] cdcommon.css:75,78 uses noise_00; [GameTexture] cd_common_pattern_00.xml:37 defines the 100x100 crop.
        case SpriteId::Pattern_Noise00:
            return { AtlasId::Pattern00, { 886.0f, 1.0f, 986.0f, 101.0f } };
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
        // [GameTexture] cd_common_pattern_00.xml:22 cd_common_decoline_pattern_diagonal_06 GetRect 884,235,64,64。
        // [GameTexture] cd_common_pattern_00.xml:22 cd_common_decoline_pattern_diagonal_06 GetRect 884,235,64,64.
        case SpriteId::Pattern_Diagonal06:
            return { AtlasId::Pattern00, { 884.0f, 235.0f, 948.0f, 299.0f } };
        // [GameTexture] cd_common_pattern_00.xml:40 cd_common_pattern_noise_02_alpha GetRect 756,1,128,128。
        // [GameTexture] cd_common_pattern_00.xml:40 cd_common_pattern_noise_02_alpha GetRect 756,1,128,128.
        case SpriteId::Pattern_Noise02Alpha:
            return { AtlasId::Pattern00, { 756.0f, 1.0f, 884.0f, 129.0f } };
        // [GameTexture] cd_common_pattern_00.xml:39 cd_common_pattern_noise_02 GetRect 435,864,128,128。
        // [GameTexture] cd_common_pattern_00.xml:39 cd_common_pattern_noise_02 GetRect 435,864,128,128.
        case SpriteId::Pattern_Noise02:
            return { AtlasId::Pattern00, { 435.0f, 864.0f, 563.0f, 992.0f } };
        // [GameTexture] cd_ink_bg_02.xml:2 cd_ink_tooltip_mask_04 GetRect 1,1,500,500，内嵌时已裁切并按运行时 330px 缩放。
        // [GameTexture] cd_ink_bg_02.xml:2 cd_ink_tooltip_mask_04 GetRect 1,1,500,500; embedded cropped and scaled to the runtime 330px.
        case SpriteId::KnowledgeInkMask:
            return { AtlasId::KnowledgeInk, { 0.0f, 0.0f, 330.0f, 330.0f } };
        // [GameTexture] Image/Knowledgeimage/cd_knowledgeimage_character_bg.xml:2 GetRect 0,0,512,512，内嵌时缩放到 330px。
        // [GameTexture] Image/Knowledgeimage/cd_knowledgeimage_character_bg.xml:2 GetRect 0,0,512,512; embedded scaled to 330px.
        case SpriteId::KnowledgeCharacterBg:
            return { AtlasId::KnowledgeImageBg, { 0.0f, 0.0f, 330.0f, 330.0f } };
        // [GameTexture] cd_tootip_decoline.xml:2 cd_tooltip_decoline_00 GetRect 1,1,664,664，内嵌时裁切并缩放到 318px。
        // [GameTexture] cd_tootip_decoline.xml:2 cd_tooltip_decoline_00 GetRect 1,1,664,664; embedded cropped and scaled to 318px.
        case SpriteId::TooltipDecolineMask:
            return { AtlasId::TooltipDecoline, { 0.0f, 0.0f, 318.0f, 318.0f } };

        // cd_commonimage_mainmenu_dimmed（整图 256x256）
        // cd_commonimage_mainmenu_dimmed (whole image 256x256)
        case SpriteId::Dimmed_MainMenu:
            return { AtlasId::MainMenuDimmed, { 0.0f, 0.0f, 256.0f, 256.0f } };

        // 游戏原生鼠标光标（32x32，热点 0,0）
        // native game mouse cursor (32x32, hotspot 0,0)
        case SpriteId::Cursor_Default:
            return { AtlasId::CursorDefault, { 0.0f, 0.0f, 32.0f, 32.0f } };

        // cd_common_00（滑条光标等通用件）
        // cd_common_00 (slider cursor and other common widgets)
        case SpriteId::Common00_SliderCursor:
            return { AtlasId::Common00, { 772.0f, 264.0f, 794.0f, 302.0f } };

        // 预乘平铺块（整图为 tile）
        // premultiplied blocks (the whole image is the tile)
        case SpriteId::Tile_Noise_Dark:
            return { AtlasId::NoisePremultDark, { 0.0f, 0.0f, 256.0f, 256.0f } };
        case SpriteId::Tile_Noise_GaugeBack:
            return { AtlasId::NoisePremultGaugeBack, { 0.0f, 0.0f, 256.0f, 256.0f } };
        case SpriteId::Tile_Band_Diag:
            return { AtlasId::DiagPremultBand, { 0.0f, 0.0f, 60.0f, 60.0f } };

        // [GameTexture] texture/cd_itemslot_00.xml:2 cd_ink_bg_setting_list_mask：真实墨纹裁片，着色与渐变由绘制节点负责。
        // [GameTexture] texture/cd_itemslot_00.xml:2 cd_ink_bg_setting_list_mask: the real ink crop; drawing nodes own tint and gradient.
        case SpriteId::InkRow_Sheet:
            return { AtlasId::ItemSlot00, { 1.0f, 162.0f, 1001.0f, 264.0f } };

        // cd_inventory_button_bg_00（游戏原生独立按钮材质）
        // cd_inventory_button_bg_00 (game native standalone button texture)
        case SpriteId::ItemSlot_InventoryButtonBg00:
            return { AtlasId::ItemSlot00, { 1.0f, 518.0f, 407.0f, 620.0f } };

        // cd_slot_bg_main_quest_list_00（游戏原生主任务卡片/模态弹窗面板底板）
        // cd_slot_bg_main_quest_list_00 (game native main quest card / modal dialog base panel)
        case SpriteId::ItemSlot_MainQuestListCard:
            return { AtlasId::ItemSlot00, { 1.0f, 1.0f, 1001.0f, 160.0f } };

        // cd_slot_bg_horizon_08（游戏原生横向卡片底板纹理）
        // cd_slot_bg_horizon_08 (game native horizontal card base texture)
        case SpriteId::ItemSlot_Horizon08:
            return { AtlasId::ItemSlot00, { 409.0f, 579.0f, 828.0f, 626.0f } };

        // cd_common_dialog_pattern_bg_01（游戏对话框花纹背景）
        // cd_common_dialog_pattern_bg_01 (game dialog pattern background)
        case SpriteId::Common00_DialogPattern01:
            return { AtlasId::Common00, { 1.0f, 289.0f, 125.0f, 354.0f } };

        // cd_common_dialog_pattern_bg_02（游戏对话框花纹背景）
        // cd_common_dialog_pattern_bg_02 (game dialog pattern background)
        case SpriteId::Common00_DialogPattern02:
            return { AtlasId::Common00, { 868.0f, 335.0f, 938.0f, 374.0f } };

        // cd_common_tooltip_title_bg_04（提示框/弹窗标题背景横条）
        // cd_common_tooltip_title_bg_04 (tooltip / popup title background strip)
        case SpriteId::Common00_TooltipTitleBg04:
            return { AtlasId::Common00, { 1.0f, 356.0f, 498.0f, 412.0f } };

        // [GameTexture] cd_common_00.xml:43 cd_common_tooltip_title_bg_08 GetRect 454,69,417,71。
        // [GameTexture] cd_common_00.xml:43 cd_common_tooltip_title_bg_08 GetRect 454,69,417,71.
        case SpriteId::Common00_TooltipTitleBg08:
            return { AtlasId::Common00, { 454.0f, 69.0f, 871.0f, 140.0f } };
        // [GameXML] cd_hud_itemquickslot_03.xml:9 GetRect="576,1,320,228"：物品轮盘扇区底板，外弧朝上（rotate-z 0 为正上方）。
        // [GameXML] cd_hud_itemquickslot_03.xml:9 GetRect="576,1,320,228": item wheel segment plate, outer arc up (rotate-z 0 is 12 o'clock).
        case SpriteId::Quickslot_Segment:
            return { AtlasId::ItemQuickslot03, { 576.0f, 1.0f, 576.0f + 320.0f, 1.0f + 228.0f } };
        // [GameXML] cd_hud_itemquickslot_03.xml:7 GetRect="576,231,320,210"：物品轮盘金边聚焦扇区。
        // [GameXML] cd_hud_itemquickslot_03.xml:7 GetRect="576,231,320,210": item wheel gold-rimmed focus segment.
        case SpriteId::Quickslot_SegmentFocus:
            return { AtlasId::ItemQuickslot03, { 576.0f, 231.0f, 576.0f + 320.0f, 231.0f + 210.0f } };
        // [GameXML] cd_common_00.xml:8 GetRect="1,823,546,8"：轮盘指针线（横向平铺的细线）。
        // [GameXML] cd_common_00.xml:8 GetRect="1,823,546,8": radial cursor line (a thin horizontally repeating line).
        case SpriteId::Common00_Gauge00:
            return { AtlasId::Common00, { 1.0f, 823.0f, 1.0f + 546.0f, 823.0f + 8.0f } };
        // [GameXML] cd_common_00.xml:29 GetRect="1,799,546,18"：轮盘指针线的渐细光束。
        // [GameXML] cd_common_00.xml:29 GetRect="1,799,546,18": the tapered beam of the radial pointer line.
        case SpriteId::Common00_QuickslotCursorLine:
            return { AtlasId::Common00, { 1.0f, 799.0f, 1.0f + 546.0f, 799.0f + 18.0f } };
        // [GameXML] cd_common_00.xml:30 GetRect="927,376,24,24"：指针中心点。
        // [GameXML] cd_common_00.xml:30 GetRect="927,376,24,24": the pointer center dot.
        case SpriteId::Common00_QuickslotCursorPoint:
            return { AtlasId::Common00, { 927.0f, 376.0f, 927.0f + 24.0f, 376.0f + 24.0f } };
        // [GameXML] cd_common_00.xml:31 GetRect="794,340,40,40"：指针尖端。
        // [GameXML] cd_common_00.xml:31 GetRect="794,340,40,40": the pointer tip.
        case SpriteId::Common00_QuickslotCursorTip:
            return { AtlasId::Common00, { 794.0f, 340.0f, 794.0f + 40.0f, 340.0f + 40.0f } };
        // [GameXML] cd_common_00.xml:28 GetRect="803,196,50,50"：命中格时的箭头尖端。
        // [GameXML] cd_common_00.xml:28 GetRect="803,196,50,50": the arrow tip shown while a slot is hit.
        case SpriteId::Common00_QuickslotCursorArrow:
            return { AtlasId::Common00, { 803.0f, 196.0f, 803.0f + 50.0f, 196.0f + 50.0f } };
        // [GameXML] cd_hud_itemquickslot_03.xml:12 cd_hud_itemquickslot_tabber_check GetRect 815,895,200,66。
        // [GameXML] cd_hud_itemquickslot_03.xml:12 cd_hud_itemquickslot_tabber_check GetRect 815,895,200,66.
        case SpriteId::Quickslot_TabCheck:
            return { AtlasId::ItemQuickslot03, { 815.0f, 895.0f, 815.0f + 200.0f, 895.0f + 66.0f } };
        // [GameXML] cd_hud_itemquickslot_03.xml:13 cd_hud_itemquickslot_tabber_check_rim GetRect 847,443,160,160。
        // [GameXML] cd_hud_itemquickslot_03.xml:13 cd_hud_itemquickslot_tabber_check_rim GetRect 847,443,160,160.
        case SpriteId::Quickslot_TabRim:
            return { AtlasId::ItemQuickslot03, { 847.0f, 443.0f, 847.0f + 160.0f, 443.0f + 160.0f } };
        // [GameXML] cd_hud_itemquickslot_03.xml:14 cd_hud_itemquickslot_tabber_check_glow GetRect 1,773,200,200。
        // [GameXML] cd_hud_itemquickslot_03.xml:14 cd_hud_itemquickslot_tabber_check_glow GetRect 1,773,200,200.
        case SpriteId::Quickslot_TabLight:
            return { AtlasId::ItemQuickslot03, { 1.0f, 773.0f, 1.0f + 200.0f, 773.0f + 200.0f } };
        // [GameXML] texture/cd_uitexture_interaction_00.xml:2 GetRect 1,863,147,77。
        // [GameXML] texture/cd_uitexture_interaction_00.xml:2 GetRect 1,863,147,77.
        case SpriteId::Interaction_BubbleCenter:
            return { AtlasId::Interaction00, { 1.0f, 863.0f, 148.0f, 940.0f } };
        // [GameXML] texture/cd_uitexture_interaction_00.xml:1 GetRect 150,863,63,77。
        // [GameXML] texture/cd_uitexture_interaction_00.xml:1 GetRect 150,863,63,77.
        case SpriteId::Interaction_BubbleLeft:
            return { AtlasId::Interaction00, { 150.0f, 863.0f, 213.0f, 940.0f } };
        // [GameXML] texture/cd_uitexture_interaction_00.xml:3 GetRect 150,942,63,77。
        // [GameXML] texture/cd_uitexture_interaction_00.xml:3 GetRect 150,942,63,77.
        case SpriteId::Interaction_BubbleRight:
            return { AtlasId::Interaction00, { 150.0f, 942.0f, 213.0f, 1019.0f } };
        // [GameXML] texture/cd_uitexture_interaction_00.xml:4 GetRect 215,863,63,77。
        // [GameXML] texture/cd_uitexture_interaction_00.xml:4 GetRect 215,863,63,77.
        case SpriteId::Interaction_BubbleLeftTrigger:
            return { AtlasId::Interaction00, { 215.0f, 863.0f, 278.0f, 940.0f } };
        // [GameXML] texture/cd_uitexture_interaction_00.xml:6 GetRect 215,942,63,77。
        // [GameXML] texture/cd_uitexture_interaction_00.xml:6 GetRect 215,942,63,77.
        case SpriteId::Interaction_BubbleRightTrigger:
            return { AtlasId::Interaction00, { 215.0f, 942.0f, 278.0f, 1019.0f } };
        // [GameCSS] templatecommon.css:1893：环底暗盘按整张材质绘制，材质宽高即 650px。
        // [GameCSS] templatecommon.css:1893: the ring wash draws as one material whose size is the 650px wheel box.
        case SpriteId::ItemQuickslot_Wash:
            return { AtlasId::ItemQuickslotWash, { 0.0f, 0.0f, 650.0f, 650.0f } };

        // 未知精灵：返回空矩形
        // Unknown sprite: return an empty rect
        default:
            return { AtlasId::CommonBg00, { 0.0f, 0.0f, 0.0f, 0.0f } };
    }
}

} // namespace cmm
