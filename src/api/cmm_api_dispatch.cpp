// 版本分派与各版本实现隔离；新增版本必须有独立类型和适配器，不能重解释 v1 数据。
// Keep version dispatch separate from version adapters; new versions require distinct types and adapters, never reinterpret v1 data.
#include "crimson_mod_menu_api_query.h"
#include "cmm_api_versions.h"
#include "crimson_mod_menu_font_api.h"
#include "overlay/cmm_font_loader.h"
#include "mod_discovery/cmm_registry.h"
#include "crimson_mod_menu_overlay_status.h"
#include "crimson_mod_menu_language_api.h"
#include "crimson_mod_menu_table_api.h"
#include "crimson_mod_menu_ui_api.h"
#include "crimson_mod_menu_toast_api.h"
#include "mod_discovery/cmm_toasts.h"
#include "bridge/cmm_i18n.h"
#include <cstring>

extern "C" CRIMSON_HOST_API int CrimsonModMenu_SetTabActions(const char* mod, const char* tab, const CrimsonTabAction* actions, uint32_t count) {
    if (!mod || !tab) return 0;
    try { return cmm::ModRegistry::Instance().SetTabActions(mod, tab, actions, count); } catch (...) { return 0; }
}
extern "C" CRIMSON_HOST_API int CrimsonModMenu_SetTabManaged(const char* mod, const char* tab, int managed) {
    if (!mod || !tab) return 0;
    try { return cmm::ModRegistry::Instance().SetTabManaged(mod, tab, managed != 0); } catch (...) { return 0; }
}
extern "C" CRIMSON_HOST_API int CrimsonModMenu_SetItemPresentation(const char* mod, const char* tab, const char* item, uint32_t flags) {
    if (!mod || !tab || !item) return 0;
    try { return cmm::ModRegistry::Instance().SetItemPresentation(mod, tab, item, flags); } catch (...) { return 0; }
}
extern "C" CRIMSON_HOST_API int CrimsonModMenu_SetItemIcon(const char* mod, const char* tab, const char* item, const CrimsonItemIcon* icon) {
    if (!mod || !tab || !item) return 0;
    try { return cmm::ModRegistry::Instance().SetItemIcon(mod, tab, item, icon); } catch (...) { return 0; }
}

// 通知导出在返回前复制全部输入，可从任意线程调用。
// Toast exports copy all input before returning and may be called from any thread.
extern "C" CRIMSON_HOST_API uint64_t CrimsonModMenu_ShowToast(const char* mod_id, const CrimsonToast* toast) {
    if (!mod_id || !toast) return 0;
    try { return cmm::ShowModToast(mod_id, toast); } catch (...) { return 0; }
}
extern "C" CRIMSON_HOST_API int CrimsonModMenu_DismissToast(const char* mod_id, uint64_t toast_id) {
    if (!mod_id || !toast_id) return 0;
    try { return cmm::DismissModToast(mod_id, toast_id) ? 1 : 0; } catch (...) { return 0; }
}
extern "C" CRIMSON_HOST_API int CrimsonModMenu_UpdateToast(const char* mod_id, uint64_t toast_id, const CrimsonToast* toast) {
    if (!mod_id || !toast_id || !toast) return 0;
    try { return cmm::UpdateModToast(mod_id, toast_id, toast) ? 1 : 0; } catch (...) { return 0; }
}

extern "C" CRIMSON_HOST_API int CrimsonModMenu_SetTableCellStyles(const char* mod_id, const char* tab_key,
    const char* item_key, const CrimsonTableCellStyle* styles, uint32_t count) {
    if (!mod_id || !tab_key || !item_key) return 0;
    try {
        return cmm::ModRegistry::Instance().SetTableCellStyles(mod_id, tab_key, item_key, styles, count) ? 1 : 0;
    } catch (...) { return 0; }
}

extern "C" CRIMSON_HOST_API int CrimsonModMenu_CopyActiveLanguage(char* code, uint32_t capacity) {
    if (!code || !capacity) return 0;
    code[0] = '\0';
    try {
        const auto language = cmm::I18nManager::Instance().GetActiveLanguage();
        if (language.empty() || language == "Auto" || language.size() >= capacity) return 0;
        std::memcpy(code, language.c_str(), language.size() + 1);
        return 1;
    } catch (...) { return 0; }
}

extern "C" CRIMSON_HOST_API int CrimsonModMenu_OverlayState(const char* mod_id, const char* layer_id) {
    if (!mod_id || !layer_id) return 0;
    return cmm::ModRegistry::Instance().OverlayState(mod_id, layer_id);
}

extern "C" CRIMSON_HOST_API int CrimsonModMenu_CopyGameFont(wchar_t* family, uint32_t capacity, void** collection) {
    return cmm::FontLoader::Instance().CopyGameFont(family, capacity, collection) ? 1 : 0;
}
extern "C" CRIMSON_HOST_API uint64_t CrimsonModMenu_GameFontRevision(void) {
    return cmm::FontLoader::Instance().GameFontRevision();
}

extern "C" CRIMSON_HOST_API int CrimsonModMenu_GetApi(uint32_t api_version, void* out_api, uint32_t out_size) {
    switch (api_version) {
        case CRIMSON_MOD_MENU_API_VERSION_1:
            return cmm::api::CopyV1(out_api, out_size);
        default:
            return 0;
    }
}
