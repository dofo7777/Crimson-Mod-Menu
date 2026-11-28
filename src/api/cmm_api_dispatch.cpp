// 版本分派与各版本实现隔离；新增版本必须有独立类型和适配器，不能重解释 v1 数据。
// Keep version dispatch separate from version adapters; new versions require distinct types and adapters, never reinterpret v1 data.
#include "crimson_mod_menu_api_query.h"
#include "cmm_api_versions.h"

extern "C" CRIMSON_HOST_API int CrimsonModMenu_GetApi(uint32_t api_version, void* out_api, uint32_t out_size) {
    switch (api_version) {
        case CRIMSON_MOD_MENU_API_VERSION_1:
            return cmm::api::CopyV1(out_api, out_size);
        default:
            return 0;
    }
}
