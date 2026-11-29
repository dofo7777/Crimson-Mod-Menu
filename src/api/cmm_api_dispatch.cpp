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
#include "crimson_mod_menu_persistence_api.h"
#include "mod_discovery/cmm_mod_persistence.h"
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

extern "C" CRIMSON_HOST_API int CrimsonModMenu_SetTableCellStyles(const char* mod_id, const char* tab_key,
    const char* item_key, const CrimsonTableCellStyle* styles, uint32_t count) {
    if (!mod_id || !tab_key || !item_key) return 0;
    try {
        return cmm::ModRegistry::Instance().SetTableCellStyles(mod_id, tab_key, item_key, styles, count) ? 1 : 0;
    } catch (...) { return 0; }
}

extern "C" CRIMSON_HOST_API int CrimsonModMenu_EnableHostPersistence(const char* mod_id, uint32_t flags) {
    if (!mod_id) return 0;
    try { return cmm::ModPersistenceStore::Instance().Enable(mod_id, flags) ? 1 : 0; } catch (...) { return 0; }
}

// 未找到时输出 NONE；字符串缓冲区不足时返回 -1 并报告所需字节数（含结尾零）。
// Output NONE when nothing is stored; a short string buffer returns -1 and reports the required bytes including the terminator.
extern "C" CRIMSON_HOST_API int CrimsonModMenu_GetStoredValue(const char* mod_id, const char* tab_key, const char* item_key,
    CrimsonSettingValue* out_value, char* text_buffer, uint32_t text_capacity, uint32_t* out_text_bytes) {
    if (out_text_bytes) *out_text_bytes = 0;
    if (!out_value) return CRIMSON_STORED_VALUE_MISSING;
    *out_value = {};
    if (!mod_id || !tab_key || !item_key) return CRIMSON_STORED_VALUE_MISSING;
    try {
        cmm::OwnedSettingValue value;
        if (!cmm::ModPersistenceStore::Instance().GetValue(mod_id, tab_key, item_key, value)) return CRIMSON_STORED_VALUE_MISSING;
        if (value.type != CRIMSON_VALUE_STRING) {
            *out_value = value.ToC();
            return CRIMSON_STORED_VALUE_FOUND;
        }
        if (value.str_val.size() >= UINT32_MAX) return CRIMSON_STORED_VALUE_MISSING;
        const auto required = static_cast<uint32_t>(value.str_val.size() + 1);
        if (out_text_bytes) *out_text_bytes = required;
        out_value->type = CRIMSON_VALUE_STRING;
        if (!text_buffer || text_capacity < required) return CRIMSON_STORED_VALUE_BUFFER_TOO_SMALL;
        std::memcpy(text_buffer, value.str_val.c_str(), required);
        out_value->str_val = text_buffer;
        return CRIMSON_STORED_VALUE_FOUND;
    } catch (...) {
        *out_value = {};
        if (out_text_bytes) *out_text_bytes = 0;
        return CRIMSON_STORED_VALUE_MISSING;
    }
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
