// 纯 C 调用方直接取得完整函数表，验证公开 ABI 无需 C++ 或逐符号解析。
// A pure C consumer acquires the complete table without C++ or per-symbol resolution.
#include "crimson_mod_menu_api.h"
#include "crimson_mod_menu_font_api.h"
#include "crimson_mod_menu_overlay_status.h"
#include <string.h>

int TestApiFromC(void) {
    CrimsonModMenuApiV1 api = {0};
    CrimsonModRegistration reg = {0};
    CrimsonTextEditorHandle editor;
    char text[32] = {0};
    if (!CrimsonModMenu_GetApi(1, &api, sizeof(api))) return 1;
    reg.abi_version = 1;
    reg.struct_size = sizeof(reg);
    reg.mod_id = "api_c_consumer";
    if (!api.register_mod(&reg) || !api.unregister_mod(reg.mod_id)) return 1;
    editor = api.create_text_editor("C ABI", 64, 0);
    if (!editor || api.get_text_editor_text(editor, text, sizeof(text)) != 6) return 1;
    if (strcmp(text, "C ABI") != 0) return 1;
    api.destroy_text_editor(editor);
    return api.get_text_editor_text(editor, text, sizeof(text)) != 0;
}
