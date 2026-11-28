#pragma once
#include <stddef.h>
#include "crimson_mod_menu_api_query.h"

// 独立字体扩展不改变 v1 函数表；只复制已经加载的游戏字体，不执行资源读取。
// This separate extension preserves v1 and only copies loaded game fonts without resource I/O.
// family_capacity 使用 wchar_t 数量；collection 返回一个已 AddRef 的 IDWriteFontCollection。
// family_capacity counts wchar_t elements; collection receives an AddRef'ed IDWriteFontCollection.
// 调用方负责 Release；返回 0 时不持有任何集合，字体尚未就绪时可以重试。
// The caller must Release; zero returns no collection and permits retry when fonts are not ready.
typedef int (*CrimsonModMenuCopyGameFontFn)(wchar_t* family, uint32_t family_capacity, void** collection);
// 字体加载或语言变化后递增；调用方可在版本改变时重新复制字体。
// Increments after loading or language changes; callers can copy the font when the revision changes.
typedef uint64_t (*CrimsonModMenuGameFontRevisionFn)(void);

#ifdef __cplusplus
extern "C" {
#endif
CRIMSON_HOST_API int CrimsonModMenu_CopyGameFont(wchar_t* family, uint32_t family_capacity, void** collection);
CRIMSON_HOST_API uint64_t CrimsonModMenu_GameFontRevision(void);
#ifdef __cplusplus
}
#endif
