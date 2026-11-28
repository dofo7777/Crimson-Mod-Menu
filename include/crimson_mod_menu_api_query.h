// 稳定的版本协商入口；产品版本与接口 ABI 版本相互独立。
// Stable version negotiation entry point; product versions and API ABI versions are independent.
#pragma once
#include <stdint.h>

#ifdef CRIMSON_MOD_MENU_HOST_EXPORTS
#define CRIMSON_HOST_API __declspec(dllexport)
#else
#define CRIMSON_HOST_API
#endif

#define CRIMSON_MOD_MENU_API_VERSION_1 1u

#ifdef __cplusplus
extern "C" {
#endif

// 按精确版本复制函数表；成功返回 1，未知版本、空指针或空间不足返回 0 且不写入。
// Copy the exact requested function table; return 1 on success, or 0 without writing for unknown versions, null pointers or insufficient space.
// out_size 至少为对应版本表的大小；多余尾部不写入。所有函数指针仅在宿主加载期间有效。
// out_size must fit the version's full table; extra trailing bytes are untouched. Function pointers are valid only while the host is loaded.
CRIMSON_HOST_API int CrimsonModMenu_GetApi(uint32_t api_version, void* out_api, uint32_t out_size);
// 宿主卸载入口，与模组功能表分开。
// Host unload entry point, separate from the mod operation table.
CRIMSON_HOST_API void CrimsonModMenu_Shutdown(void);
typedef int (*CrimsonModMenuGetApiFn)(uint32_t api_version, void* out_api, uint32_t out_size);

#ifdef __cplusplus
}
#endif
