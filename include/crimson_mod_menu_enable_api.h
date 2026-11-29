#pragma once
#include "crimson_mod_menu_api_query.h"

// 玩家可在模组列表中统一启停模组；宿主停止绘制其叠加层、派发其热键并隐藏其设置，模组自身负责停止游戏内效果。
// Players enable or disable mods centrally in the mod list; the host stops drawing their overlays, dispatching their hotkeys
// and showing their settings, while each mod stops its own gameplay effects.
enum CrimsonModEnableFlags {
    CRIMSON_MOD_ENABLE_DEFAULT = 0,
    // 模组无法在运行中启停：切换只保存选择，重启游戏后生效，期间不调用监听。
    // The mod cannot switch at runtime: toggling only stores the choice, it applies after restarting the game, and the listener is not called meanwhile.
    CRIMSON_MOD_ENABLE_REQUIRES_RESTART = 1
};

// 回调在宿主渲染线程、注册表锁外执行，受回调超时监视；enabled 为 1 表示启用，0 表示禁用。
// The callback runs on the host render thread outside registry locks under the callback watchdog; enabled is 1 for enabled and 0 for disabled.
typedef void (*CrimsonModEnabledChangedFn)(void* user_data, int enabled);
// 返回 1 表示启用，0 表示禁用，-1 表示参数无效；未注册的 ID 返回保存的选择，便于注册前决定是否安装功能。
// Returns 1 when enabled, 0 when disabled and -1 for an invalid argument; an unregistered ID reports the stored choice so a mod can decide before registering.
typedef int (*CrimsonModMenuIsModEnabledFn)(const char* mod_id);
// 模组须已注册；空回调只清除监听并保留标志。成功返回 1，模组不存在、标志未知或 ID 无效返回 0。
// The mod must be registered; a null callback clears the listener and keeps the flags. Returns 1 on success, 0 for an absent mod, unknown flags or an invalid ID.
typedef int (*CrimsonModMenuSetEnabledListenerFn)(const char* mod_id, CrimsonModEnabledChangedFn on_changed,
                                                  void* user_data, uint32_t flags);
#ifdef __cplusplus
extern "C" {
#endif
CRIMSON_HOST_API int CrimsonModMenu_IsModEnabled(const char* mod_id);
CRIMSON_HOST_API int CrimsonModMenu_SetEnabledListener(const char* mod_id, CrimsonModEnabledChangedFn on_changed,
                                                       void* user_data, uint32_t flags);
#ifdef __cplusplus
}
#endif
