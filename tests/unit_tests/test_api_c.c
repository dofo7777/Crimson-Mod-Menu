// 纯 C 调用方直接取得完整函数表，验证公开 ABI 无需 C++ 或逐符号解析。
// A pure C consumer acquires the complete table without C++ or per-symbol resolution.
#include "crimson_mod_menu_api.h"
#include "crimson_mod_menu_font_api.h"
#include "crimson_mod_menu_overlay_status.h"
#include "crimson_mod_menu_hotkey_api.h"
#include "crimson_mod_menu_audio_api.h"
#include "crimson_mod_menu_chart_api.h"
#include <string.h>

static void CConsumerHotkey(const CrimsonHotkeyEvent* event, void* user_data) {
    (void)event;
    (void)user_data;
}

int TestApiFromC(void) {
    CrimsonModSettingItem restart_item = {0};
    restart_item.requires_restart = 1;
    if (sizeof(restart_item) != 240 || restart_item.reserved[0] != 1 || restart_item.reserved[1] != 0) return 1;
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
    // 纯 C 调用方可设置图表并推送采样；布局固定为 32 与 48 字节。
    // A pure C consumer can set a chart and push samples; the layouts are fixed at 32 and 48 bytes.
    {
        const float samples[2] = {1.0f, 2.0f};
        CrimsonChartSeries series = {0};
        CrimsonChart chart = {0};
        if (sizeof(CrimsonChartSeries) != 32 || sizeof(CrimsonChart) != 48) return 1;
        series.label = "c";
        series.values = samples;
        series.value_count = 2;
        chart.struct_size = sizeof(chart);
        chart.kind = CRIMSON_CHART_LINE;
        chart.series = &series;
        chart.series_count = 1;
        if (!CrimsonModMenu_SetItemChart(reg.mod_id, "tab", "chart", &chart) ||
            !CrimsonModMenu_PushChartSample(reg.mod_id, "tab", "chart", 0, 3.0f) ||
            CrimsonModMenu_PushChartSample(reg.mod_id, "tab", "chart", 1, 3.0f) ||
            !CrimsonModMenu_SetItemChart(reg.mod_id, "tab", "chart", 0)) return 1;
    }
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
