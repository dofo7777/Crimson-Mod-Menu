#pragma once
#include "crimson_mod_menu_api_query.h"

// 后台线程查询图层状态：0 未注册，1 已禁用，2 已启用；不改变 v1 函数表。
// Query layer state on a worker: 0 absent, 1 disabled, 2 enabled; preserves the v1 table.
typedef int (*CrimsonModMenuOverlayStateFn)(const char* mod_id, const char* layer_id);
#ifdef __cplusplus
extern "C" {
#endif
CRIMSON_HOST_API int CrimsonModMenu_OverlayState(const char* mod_id, const char* layer_id);
#ifdef __cplusplus
}
#endif
