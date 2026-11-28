// 以纯 C 编译并跨函数表和旧导出执行同一注册生命周期，防止公开头意外依赖 C++。
// Compile as pure C and share a registration lifecycle across the table and legacy exports to catch accidental C++ header dependencies.
#include "crimson_mod_menu_api.h"
#include <string.h>

int TestApiFromC(void) {
    CrimsonModMenuApiV1 api = {0};
    CrimsonModRegistration reg = {0};
    CrimsonTextEditorHandle editor;
    char text[32] = {0};
    if (!CrimsonModMenu_GetApi(CRIMSON_MOD_MENU_API_VERSION_1, &api, sizeof(api))) return 1;
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.mod_id = "api_c_consumer";
    if (!api.register_mod(&reg) || !CrimsonModMenu_Unregister(reg.mod_id)) return 1;
    if (!CrimsonModMenu_Register(&reg) || !api.unregister_mod(reg.mod_id)) return 1;
    editor = api.create_text_editor("C ABI", 64, 0);
    if (!editor || CrimsonModMenu_GetTextEditorText(editor, text, sizeof(text)) != 6) return 1;
    if (strcmp(text, "C ABI") != 0) return 1;
    CrimsonModMenu_DestroyTextEditor(editor);
    return api.get_text_editor_text(editor, text, sizeof(text)) != 0;
}
