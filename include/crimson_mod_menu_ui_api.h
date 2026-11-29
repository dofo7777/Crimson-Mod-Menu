#pragma once
#include "crimson_mod_menu_api_v1.h"

// 页签操作复制字符串，最多四项；按下时调用注册的 on_button_clicked。
// Tab actions copy strings, allow up to four entries, and invoke the registered on_button_clicked on press.
typedef struct CrimsonTabAction {
    const char* key;
    const char* label;
    uint32_t keyboard_vk;
    uint32_t gamepad_button;
    uint8_t enabled;
} CrimsonTabAction;

// 独立按钮可铺满行宽，说明可显示在标题下方；不改变设置值或注册 ABI。
// Standalone buttons may fill their row and show descriptions below the title without changing values or the registration ABI.
enum CrimsonItemPresentation {
    CRIMSON_PRESENTATION_DEFAULT = 0,
    CRIMSON_PRESENTATION_ACTION_ROW = 1,
    CRIMSON_PRESENTATION_DESCRIPTION_BELOW = 2,
    // 显式为普通行保留图标位；无图标时留空，标题与下方说明仍按同一列排版。
    CRIMSON_PRESENTATION_RESERVE_ICON_SPACE = 4
};

typedef int (*CrimsonModMenuSetTabActionsFn)(const char*, const char*, const CrimsonTabAction*, uint32_t);
typedef int (*CrimsonModMenuSetItemPresentationFn)(const char*, const char*, const char*, uint32_t);
// 普通设置行的图标使用从上到下、非预乘的 RGBA8；宿主在返回前复制像素，传空指针清除。
// Ordinary setting-row icons use top-down straight RGBA8; the host copies pixels before returning, and a null descriptor clears the icon.
// 宽高各为 1..256，stride_bytes 至少为 width*4，byte_count 覆盖最后一行；struct_size 必须等于 sizeof(CrimsonItemIcon)。
// Width and height are 1..256, stride_bytes is at least width*4, byte_count covers the last row, and struct_size must equal sizeof(CrimsonItemIcon).
typedef struct CrimsonItemIcon {
    uint32_t struct_size;
    uint32_t width;
    uint32_t height;
    uint32_t stride_bytes;
    const uint8_t* pixels_rgba8;
    uint64_t byte_count;
} CrimsonItemIcon;
typedef int (*CrimsonModMenuSetItemIconFn)(const char*, const char*, const char*, const CrimsonItemIcon*);
// 设置行悬停提示为不超过 CRIMSON_ITEM_TOOLTIP_MAX_BYTES 字节的 UTF-8 文本；宿主在返回前复制，空指针或空串清除。
// Setting-row tooltips are UTF-8 text of at most CRIMSON_ITEM_TOOLTIP_MAX_BYTES bytes; the host copies it before returning, and null or empty clears it.
// 每个模组最多保留 CRIMSON_ITEM_TOOLTIP_MAX_COUNT 个提示；提示在内容刷新和语言切换后保留，需由模组按新语言重新设置。
// Each mod retains at most CRIMSON_ITEM_TOOLTIP_MAX_COUNT tooltips; they survive content refreshes and language changes, so the mod republishes them per language.
#define CRIMSON_ITEM_TOOLTIP_MAX_BYTES 1024u
#define CRIMSON_ITEM_TOOLTIP_MAX_COUNT 4096u
typedef int (*CrimsonModMenuSetItemTooltipFn)(const char*, const char*, const char*, const char*);
// 自主管理页签由模组负责保存和确认，宿主不把这些值加入未保存状态或配置快照。
// Managed tabs own saving and confirmation; the host excludes their values from dirty state and config snapshots.
typedef int (*CrimsonModMenuSetTabManagedFn)(const char*, const char*, int);
#ifdef __cplusplus
extern "C" {
#endif
CRIMSON_HOST_API int CrimsonModMenu_SetTabActions(const char* mod_id, const char* tab_key, const CrimsonTabAction* actions, uint32_t count);
CRIMSON_HOST_API int CrimsonModMenu_SetItemPresentation(const char* mod_id, const char* tab_key, const char* item_key, uint32_t presentation);
CRIMSON_HOST_API int CrimsonModMenu_SetItemIcon(const char* mod_id, const char* tab_key, const char* item_key, const CrimsonItemIcon* icon);
CRIMSON_HOST_API int CrimsonModMenu_SetItemTooltip(const char* mod_id, const char* tab_key, const char* item_key, const char* utf8_text);
CRIMSON_HOST_API int CrimsonModMenu_SetTabManaged(const char* mod_id, const char* tab_key, int managed);
#ifdef __cplusplus
}
#endif
