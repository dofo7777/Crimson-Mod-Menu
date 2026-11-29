// 纯 C 调用方直接取得完整函数表，验证公开 ABI 无需 C++ 或逐符号解析。
// A pure C consumer acquires the complete table without C++ or per-symbol resolution.
#include "crimson_mod_menu_api.h"
#include "crimson_mod_menu_font_api.h"
#include "crimson_mod_menu_overlay_status.h"
#include "crimson_mod_menu_hotkey_api.h"
#include "crimson_mod_menu_audio_api.h"
#include "crimson_mod_menu_toast_api.h"
#include <string.h>

static void CConsumerHotkey(const CrimsonHotkeyEvent* event, void* user_data) {
    (void)event;
    (void)user_data;
}

int TestApiFromC(void) {
    CrimsonModSettingItem restart_item = {0};
    restart_item.requires_restart = 1;
    if (sizeof(restart_item) != 240 || restart_item.reserved[0] != 1 || restart_item.reserved[1] != 0) return 1;
    {
        // 通知扩展可由纯 C 使用；未注册模组的请求被拒绝。
        // The toast extension is usable from C; requests from unregistered mods are rejected.
        CrimsonToast toast = {0};
        toast.struct_size = sizeof(toast);
        toast.text_utf8 = "c";
        if (sizeof(CrimsonToast) != 32 || CrimsonModMenu_ShowToast("c_unregistered_toast_mod", &toast) != 0 ||
            CrimsonModMenu_DismissToast("c_unregistered_toast_mod", 1) != 0) return 1;
    }
    CrimsonAudioApiV1 audio = {0};
    if (!CrimsonModMenu_GetAudioApi(CRIMSON_AUDIO_API_VERSION_1, &audio, sizeof(audio)) ||
        !audio.event_name(CRIMSON_SOUND_CONFIRM) || !audio.play(CRIMSON_SOUND_SILENT,1.0f)) return 1;
    CrimsonModMenuApiV1 api = {0};
    CrimsonModRegistration reg = {0};
    CrimsonHotkeyApiV1 hotkeys = {0};
    CrimsonHotkeyListener listener = {0};
    const char* bindings[] = {"F6", "Gamepad:A"};
    CrimsonTextEditorHandle editor;
    char text[32] = {0};
    if (!CrimsonModMenu_GetApi(1, &api, sizeof(api))) return 1;
    if (!CrimsonModMenu_GetHotkeyApi(1, &hotkeys, sizeof(hotkeys)) ||
        hotkeys.api_version != CRIMSON_HOTKEY_API_VERSION_1 || hotkeys.struct_size != sizeof(hotkeys) ||
        !hotkeys.set_listener || !hotkeys.set_enabled) return 1;
    reg.abi_version = 1;
    reg.struct_size = sizeof(reg);
    reg.mod_id = "api_c_consumer";
    if (!api.register_mod(&reg)) return 1;
    listener.struct_size = sizeof(listener);
    listener.bindings = bindings;
    listener.binding_count = 2;
    listener.on_triggered = &CConsumerHotkey;
    listener.enabled = 1;
    if (!hotkeys.set_listener(reg.mod_id, "hotkey", &listener) ||
        !hotkeys.set_enabled(reg.mod_id, "hotkey", 0) ||
        !hotkeys.set_listener(reg.mod_id, "hotkey", 0) || !api.unregister_mod(reg.mod_id)) return 1;
    editor = api.create_text_editor("C ABI", 64, 0);
    if (!editor || api.get_text_editor_text(editor, text, sizeof(text)) != 6) return 1;
    if (strcmp(text, "C ABI") != 0) return 1;
    api.destroy_text_editor(editor);
    return api.get_text_editor_text(editor, text, sizeof(text)) != 0;
}
