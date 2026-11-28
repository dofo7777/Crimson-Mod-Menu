#pragma once
#include "crimson_mod_menu_api_query.h"

// 复制当前已解析语言代码到调用方缓冲区；容量包括结尾零字节，成功返回 1。
// Copy the resolved active language into caller storage; capacity includes the null terminator, success returns 1.
// 缓冲区无效、容量不足或语言未就绪时返回 0；在工作线程调用，不改变 v1 函数表。
// Return 0 for invalid storage, insufficient capacity or an unavailable language; call on a worker, preserving the v1 table.
typedef int (*CrimsonModMenuCopyActiveLanguageFn)(char* code, uint32_t capacity);
#ifdef __cplusplus
extern "C" {
#endif
CRIMSON_HOST_API int CrimsonModMenu_CopyActiveLanguage(char* code, uint32_t capacity);
#ifdef __cplusplus
}
#endif
