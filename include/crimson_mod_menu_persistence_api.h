#pragma once
#include "crimson_mod_menu_api_v1.h"

// 宿主托管保存：宿主把模组的持久设置写入 ASI 旁的 CrimsonModMenu.mods\<mod_id>.ini，并在加载页签时套用。
// Host-managed saving: the host writes a mod's persistent settings to CrimsonModMenu.mods\<mod_id>.ini next to the ASI and applies them when tabs load.
// 两个导出都可在任意线程、注册模组之前调用；宿主在返回前复制全部输入字符串。
// Both exports may be called from any thread, also before the mod registers; the host copies every input string before returning.

// 目前没有可选标志；未知标志会被拒绝，便于以后扩展。
// No optional flags exist yet; unknown flags are rejected so future flags remain detectable.
#define CRIMSON_HOST_PERSISTENCE_DEFAULT 0u

// GetStoredValue 的返回值。
// Return values of GetStoredValue.
#define CRIMSON_STORED_VALUE_FOUND 1
#define CRIMSON_STORED_VALUE_MISSING 0
#define CRIMSON_STORED_VALUE_BUFFER_TOO_SMALL (-1)

// 启用后保存会把快照合并进宿主文件，再调用模组的 on_save_config（可为空）；成功返回 1，非法 ID 或未知标志返回 0。
// Once enabled, saving merges the snapshot into the host file, then calls the mod's on_save_config (which may be null); returns 1 on success, 0 for an invalid ID or unknown flags.
typedef int (*CrimsonModMenuEnableHostPersistenceFn)(const char* mod_id, uint32_t flags);
// 读取已存储的值，不校验控件约束；字符串复制到 text_buffer，out_value->str_val 指向该缓冲区。
// Read a stored value without checking control constraints; strings are copied into text_buffer and out_value->str_val points at it.
// out_text_bytes 可为空，字符串时写入所需字节数（含结尾零），缓冲区不足时返回 -1 且不写入文本。
// out_text_bytes may be null; for strings it receives the required bytes including the terminator, and a short buffer returns -1 without writing text.
typedef int (*CrimsonModMenuGetStoredValueFn)(const char* mod_id, const char* tab_key, const char* item_key,
    CrimsonSettingValue* out_value, char* text_buffer, uint32_t text_capacity, uint32_t* out_text_bytes);
#ifdef __cplusplus
extern "C" {
#endif
CRIMSON_HOST_API int CrimsonModMenu_EnableHostPersistence(const char* mod_id, uint32_t flags);
CRIMSON_HOST_API int CrimsonModMenu_GetStoredValue(const char* mod_id, const char* tab_key, const char* item_key,
    CrimsonSettingValue* out_value, char* text_buffer, uint32_t text_capacity, uint32_t* out_text_bytes);
#ifdef __cplusplus
}
#endif
