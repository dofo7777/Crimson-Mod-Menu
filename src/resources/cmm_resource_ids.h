#pragma once

// 文件用途：游戏原生 UI 材质的资源 ID 集中定义
// File purpose: centralized resource IDs for the game's native UI textures

// 游戏原生材质资源 ID（RCDATA 编号从 101 起，避开游戏自身资源段）
// Native game texture resource IDs (RCDATA numbers start at 101 to avoid the game's own resource ranges)
#define IDR_TEX_COMMON_BG_00     101 // 通用背景
                                     // common background
#define IDR_TEX_KEYGUIDE_00      102 // 按键提示图标 0
                                     // key guide icon 0
#define IDR_TEX_KEYGUIDE_01      103 // 按键提示图标 1
                                     // key guide icon 1
#define IDR_TEX_ICON_COMMON_00   104 // 通用图标
                                     // common icon
#define IDR_TEX_ITEMSLOT_00      105 // 物品槽位框
                                     // item slot frame
#define IDR_TEX_PATTERN_00       106 // 通用图案纹理
                                     // common pattern texture
#define IDR_TEX_MAINMENU_DIMMED  107 // 主菜单暗化背景
                                     // dimmed main-menu background
#define IDR_TEX_CURSOR_DEFAULT   108 // 默认鼠标光标
                                     // default mouse cursor
#define IDR_TEX_COMMON_00        109 // 通用图集 0
                                     // common texture atlas 0
#define IDR_TEX_NOISE_DARK       110 // 暗部噪点纹理
                                     // dark noise texture
#define IDR_TEX_NOISE_GAUGEBACK  111 // 仪表背噪点纹理
                                     // gauge background noise texture
#define IDR_TEX_DIAG_BAND        112 // 对角条纹带
                                     // diagonal band texture
#define IDR_TEX_INK_ROW          113 // 行内墨迹纹理
                                     // ink row texture

// [GameCSS] gamecommon.css:949-960；[GameMaterial] uimaterialparameters.xml:2：原生四向材质完整噪声纹理。
// [GameCSS] gamecommon.css:949-960; [GameMaterial] uimaterialparameters.xml:2: complete native four-way material noise texture.
#define IDR_TEX_MATERIAL_NOISE_COMMON 114

// 原创功能图集；[GameCSS] settingsview.css:40-45 仅作为箭头与颜色风格参考。
// Original function atlas; [GameCSS] settingsview.css:40-45 only references arrow and color styling.
#define IDR_TEX_FUNCTION_ICONS 115
// [GameCSS] tabbar.css:80；[GameXML] cd_hud_itemquickslot_03.xml:11：独立聚焦光晕。
// [GameCSS] tabbar.css:80; [GameXML] cd_hud_itemquickslot_03.xml:11: separate focus-light texture.
#define IDR_TEX_ITEMQUICKSLOT_03 116

// [GameXML] cd_image_playguideimage.xml:283；[GameCSS] cdcommon_font.css:12、cdcommon.css:122：游戏徽记与双色黄，Ahplla 拼图遮罩。
// [GameXML] cd_image_playguideimage.xml:283; [GameCSS] cdcommon_font.css:12, cdcommon.css:122: game emblem in two yellows with Ahplla's puzzle mask.
#define IDR_TEX_ABOUT_ICON 117
