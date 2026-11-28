// 原生 UI 音效扩展独立协商，不改变设置 API 或注册 ABI。
// Negotiate native UI audio independently of the settings API and registration ABI.
#pragma once
#include "crimson_mod_menu_api_query.h"

#define CRIMSON_AUDIO_API_VERSION_1 1u

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CrimsonUiSound {
    CRIMSON_SOUND_DEFAULT = 0,
    CRIMSON_SOUND_NAVIGATE = 1,
    CRIMSON_SOUND_SUB_TAB = 2,
    CRIMSON_SOUND_CONFIRM = 3,
    CRIMSON_SOUND_CANCEL = 4,
    CRIMSON_SOUND_CANCEL_ALTERNATE = 5,
    CRIMSON_SOUND_TICK = 6,
    CRIMSON_SOUND_SCROLL = 7,
    CRIMSON_SOUND_MENU_OPEN = 8,
    CRIMSON_SOUND_MENU_CLOSE = 9,
    CRIMSON_SOUND_TAB = 10,
    CRIMSON_SOUND_MODAL_OPEN = 11,
    CRIMSON_SOUND_MODAL_CLOSE = 12,
    CRIMSON_SOUND_SILENT = 13,
    CRIMSON_SOUND_COUNT = 14
} CrimsonUiSound;

// 播放返回 1 表示请求已接受，0 表示不可用、参数无效或队列繁忙；不保证已经发声。
// Playback returns 1 when accepted, or 0 when unavailable, invalid or busy; acceptance does not guarantee audible output.
// 音量为有限的 0 至 1，叠加原生音库增益和宿主音量；名称仅支持此表列出的内嵌事件。
// Volume must be finite and within 0 through 1, multiplied by native bank gain and host volume; names select embedded events only.
// 普通线程和宿主回调均可调用；禁止从 DllMain 调用。调用返回后不保留模组的数据或指针。
// Call from normal threads or host callbacks, never DllMain. No mod data or pointers survive the call.
typedef struct CrimsonAudioApiV1 {
    uint32_t api_version;
    uint32_t struct_size;
    int (*is_available)(void);
    int (*play)(uint32_t sound, float volume);
    int (*play_event)(const char* event_name, float volume);
    // 返回只读宿主字符串，宿主卸载时失效；越界返回空指针。
    // Return a read-only host string, valid until host unload; out-of-range indices return null.
    const char* (*event_name)(uint32_t sound);
} CrimsonAudioApiV1;

// 未知版本、空输出或空间不足返回 0 且不写入；成功复制完整函数表。
// Unknown versions, null output or insufficient space return 0 without writes; success copies the complete table.
CRIMSON_HOST_API int CrimsonModMenu_GetAudioApi(uint32_t api_version, void* out_api, uint32_t out_size);
typedef int (*CrimsonModMenuGetAudioApiFn)(uint32_t api_version, void* out_api, uint32_t out_size);

#ifdef __cplusplus
}
#endif
