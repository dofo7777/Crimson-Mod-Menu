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
    CRIMSON_PRESENTATION_DESCRIPTION_BELOW = 2
};

typedef int (*CrimsonModMenuSetTabActionsFn)(const char*, const char*, const CrimsonTabAction*, uint32_t);
typedef int (*CrimsonModMenuSetItemPresentationFn)(const char*, const char*, const char*, uint32_t);
// 自主管理页签由模组负责保存和确认，宿主不把这些值加入未保存状态或配置快照。
// Managed tabs own saving and confirmation; the host excludes their values from dirty state and config snapshots.
typedef int (*CrimsonModMenuSetTabManagedFn)(const char*, const char*, int);
#ifdef __cplusplus
extern "C" {
#endif
CRIMSON_HOST_API int CrimsonModMenu_SetTabActions(const char* mod_id, const char* tab_key, const CrimsonTabAction* actions, uint32_t count);
CRIMSON_HOST_API int CrimsonModMenu_SetItemPresentation(const char* mod_id, const char* tab_key, const char* item_key, uint32_t presentation);
CRIMSON_HOST_API int CrimsonModMenu_SetTabManaged(const char* mod_id, const char* tab_key, int managed);
#ifdef __cplusplus
}
#endif
