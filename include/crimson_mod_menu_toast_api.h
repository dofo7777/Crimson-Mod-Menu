// 非模态通知（toast）扩展独立导出，不改变 v1 函数表或注册 ABI；旧宿主上 GetProcAddress 返回空指针。
// Non-modal toast notifications are standalone exports that leave the v1 table and registration ABI unchanged; on older hosts GetProcAddress returns null.
#pragma once
#include "crimson_mod_menu_api_query.h"

#ifdef __cplusplus
extern "C" {
#endif

// 严重级别决定强调色；未知值按 INFO 处理。
// Severity selects the accent color; unknown values are treated as INFO.
typedef enum CrimsonToastSeverity {
    CRIMSON_TOAST_INFO = 0,
    CRIMSON_TOAST_SUCCESS = 1,
    CRIMSON_TOAST_WARNING = 2,
    CRIMSON_TOAST_ERROR = 3
} CrimsonToastSeverity;

// 显示时播放一次菜单提示音（受宿主音量控制）；其余位保留，当前宿主忽略未知位。
// Play one menu cue when the toast appears (subject to host volume); other bits are reserved and ignored by this host.
#define CRIMSON_TOAST_FLAG_PLAY_SOUND 0x1u

// 默认显示时长与允许范围（毫秒）；0 使用默认值，超出范围会被夹取。
// Default display duration and allowed range in milliseconds; 0 uses the default and other values are clamped.
#define CRIMSON_TOAST_DEFAULT_DURATION_MS 4000u
#define CRIMSON_TOAST_MIN_DURATION_MS 1500u
#define CRIMSON_TOAST_MAX_DURATION_MS 15000u

// struct_size 至少为 sizeof(CrimsonToast)；text_utf8 必填，title_utf8 可为空。
// struct_size must be at least sizeof(CrimsonToast); text_utf8 is required and title_utf8 may be null.
// 宿主在返回前复制所有字符串；标题超过 128 字节、正文超过 512 字节时按字符边界截断。
// The host copies all strings before returning; titles over 128 bytes and texts over 512 bytes are cut at a character boundary.
typedef struct CrimsonToast {
    uint32_t struct_size;
    uint32_t severity;
    const char* title_utf8;
    const char* text_utf8;
    uint32_t duration_ms;
    uint32_t flags;
} CrimsonToast;

// 通知在菜单关闭时也会显示，从不捕获输入。最多同时显示 4 条，其余排队；可从任意线程调用，禁止在 DllMain 调用。
// Toasts also show while the menu is closed and never capture input. At most 4 are visible at once and the rest wait in a queue; callable from any thread, never from DllMain.
// 返回非零通知 ID；模组未注册、参数无效、用户关闭了通知或超出频率限制（每个模组突发 5 条，之后每秒 1 条）时返回 0。
// Returns a non-zero toast ID, or 0 when the mod is not registered, the input is invalid, the user disabled toasts, or the rate limit (burst of 5 per mod, then 1 per second) is exceeded.
// 每个模组最多保留 6 条（显示中加等待中），超出时丢弃该模组最早的等待项；等待超过 30 秒的通知会被丢弃。
// Each mod keeps at most 6 toasts (visible plus waiting); beyond that the mod's oldest waiting toast is dropped, and toasts waiting over 30 seconds are discarded.
CRIMSON_HOST_API uint64_t CrimsonModMenu_ShowToast(const char* mod_id, const CrimsonToast* toast);
// 提前淡出（或从队列移除）本模组的通知；已消失或属于其他模组时返回 0。
// Fade out early (or remove from the queue) one of this mod's toasts; returns 0 when it is gone or belongs to another mod.
CRIMSON_HOST_API int CrimsonModMenu_DismissToast(const char* mod_id, uint64_t toast_id);
// 替换仍存在的通知的严重级别、标题、正文与时长，并从现在起重新计时；不播放声音。
// Replace a still-present toast's severity, title, text and duration and restart its timer from now; plays no sound.
CRIMSON_HOST_API int CrimsonModMenu_UpdateToast(const char* mod_id, uint64_t toast_id, const CrimsonToast* toast);

typedef uint64_t (*CrimsonModMenuShowToastFn)(const char* mod_id, const CrimsonToast* toast);
typedef int (*CrimsonModMenuDismissToastFn)(const char* mod_id, uint64_t toast_id);
typedef int (*CrimsonModMenuUpdateToastFn)(const char* mod_id, uint64_t toast_id, const CrimsonToast* toast);

#ifdef __cplusplus
}
#endif
