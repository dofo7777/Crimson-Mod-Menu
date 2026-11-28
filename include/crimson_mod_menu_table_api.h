#pragma once
#include "crimson_mod_menu_api_v1.h"

// 数据单元格使用从零开始的行列号；颜色透明度为零时保留主题正文颜色。
// Data cells use zero-based row and column indices; zero alpha retains the theme text color.
typedef struct CrimsonTableCellStyle {
    uint32_t row;
    uint32_t column;
    CrimsonColorRGBA text_color;
} CrimsonTableCellStyle;

// 按稳定标识复制整份样式，可在页签加载前设置；零数量清空样式，刷新后保留，注销时释放。
// Copy the complete style list by stable IDs, even before loading a tab; zero count clears it, refresh retains it, unregister releases it.
// 每个坐标必须在公开表格上限内；当前表格之外的坐标忽略，重复坐标取最后一项。
// Coordinates must fit the public table limits; positions outside the current table are ignored and the last duplicate wins.
typedef int (*CrimsonModMenuSetTableCellStylesFn)(const char* mod_id, const char* tab_key,
    const char* item_key, const CrimsonTableCellStyle* styles, uint32_t count);
#ifdef __cplusplus
extern "C" {
#endif
CRIMSON_HOST_API int CrimsonModMenu_SetTableCellStyles(const char* mod_id, const char* tab_key,
    const char* item_key, const CrimsonTableCellStyle* styles, uint32_t count);
#ifdef __cplusplus
}
#endif
