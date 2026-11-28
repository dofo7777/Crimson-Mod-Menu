// 可选热键扩展独立协商，不改变 v1 函数表或注册 ABI。
// Negotiate the optional hotkey extension independently without changing the v1 table or registration ABI.
#pragma once
#include "crimson_mod_menu_api_query.h"

#define CRIMSON_HOTKEY_API_VERSION_1 1u
#define CRIMSON_HOTKEY_KEYBOARD_INDEX UINT32_MAX

#ifdef __cplusplus
extern "C" {
#endif

// 事件字符串仅在回调期间有效；手柄编号为 0 至 3，键鼠使用 KEYBOARD_INDEX。
// Event strings are borrowed for the callback only; gamepad indices are 0 through 3 and keyboard uses KEYBOARD_INDEX.
typedef struct CrimsonHotkeyEvent {
    uint32_t struct_size;
    const char* mod_id;
    const char* listener_id;
    const char* binding;
    const char* tab_key;
    const char* item_key;
    uint32_t gamepad_index;
} CrimsonHotkeyEvent;
typedef void (*CrimsonHotkeyCallbackFn)(const CrimsonHotkeyEvent* event, void* user_data);

// 独立监听复制最多 32 个绑定；Keyboard:Ctrl+F6 与 Gamepad:A 可混合，未加前缀时优先键盘。
// Standalone listeners copy up to 32 bindings; mix Keyboard:Ctrl+F6 and Gamepad:A, with keyboard preferred without a prefix.
// 设置项监听填写 tab_key 与 item_key 且清空 bindings；宿主自动加载并跟随绑定控件当前值。
// Item listeners set tab_key and item_key with no bindings; the host loads and follows the binding control's current value.
// enabled 为 0 时暂停；flags 保留且必须为 0。宿主菜单、弹窗、编辑及录制期间强制暂停。
// Zero enabled pauses; flags is reserved and must be 0. Host menus, dialogs, editing and capture always suspend dispatch.
typedef struct CrimsonHotkeyListener {
    uint32_t struct_size;
    const char* const* bindings;
    uint32_t binding_count;
    const char* tab_key;
    const char* item_key;
    CrimsonHotkeyCallbackFn on_triggered;
    void* user_data;
    uint32_t flags;
    uint32_t enabled;
} CrimsonHotkeyListener;

// 相同 ID 原子替换，空描述移除；返回 1 表示成功，0 表示拒绝且保留原监听。
// The same ID replaces atomically and a null descriptor removes; 1 means success, 0 rejects and preserves the old listener.
// 变更与触发串行化；外部线程成功返回后旧回调已结束，自身回调内变更在该回调返回后完成清理。
// Mutations serialize with dispatch; old callbacks finish before an external caller returns, while self-mutation cleans up after that callback returns.
// 回调运行于 Present 线程；禁止在 DllMain 调用，禁止回调等待正在调用这些接口的其他线程。
// Callbacks run on the Present thread; never call from DllMain or wait inside callbacks for threads invoking these operations.
typedef struct CrimsonHotkeyApiV1 {
    uint32_t api_version;
    uint32_t struct_size;
    int (*set_listener)(const char* mod_id, const char* listener_id, const CrimsonHotkeyListener* listener);
    int (*set_enabled)(const char* mod_id, const char* listener_id, int enabled);
} CrimsonHotkeyApiV1;

// 成功复制完整表；版本未知、空输出或容量不足返回 0 且不写入。
// Copy the complete table on success; unknown versions, null output or insufficient capacity return 0 without writing.
CRIMSON_HOST_API int CrimsonModMenu_GetHotkeyApi(uint32_t api_version, void* out_api, uint32_t out_size);
typedef int (*CrimsonModMenuGetHotkeyApiFn)(uint32_t api_version, void* out_api, uint32_t out_size);

#ifdef __cplusplus
}
#endif
