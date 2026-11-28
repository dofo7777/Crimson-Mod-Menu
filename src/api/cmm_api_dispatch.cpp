// 版本分派与各版本实现隔离；新增版本必须有独立类型和适配器，不能重解释 v1 数据。
// Keep version dispatch separate from version adapters; new versions require distinct types and adapters, never reinterpret v1 data.
#include "crimson_mod_menu_api_query.h"
#include "cmm_api_versions.h"
#include "crimson_mod_menu_font_api.h"
#include "overlay/cmm_font_loader.h"
#include "mod_discovery/cmm_registry.h"
#include "crimson_mod_menu_overlay_status.h"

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
