// 独立 DLL 模拟旧宿主以及拒绝或错误响应版本协商的宿主，验证真实 GetProcAddress 路径。
// Independent DLLs emulate legacy hosts and rejected or malformed negotiation to exercise real GetProcAddress paths.
#include "crimson_mod_menu_api_v1.h"

CRIMSON_HOST_API int CrimsonModMenu_Register(const CrimsonModRegistration* reg) {
    return reg && reg->abi_version == CRIMSON_MOD_SETTINGS_ABI_VERSION && reg->mod_id;
}

CRIMSON_HOST_API int CrimsonModMenu_Unregister(const char* mod_id) {
    return mod_id && mod_id[0];
}

#ifdef CMM_FIXTURE_QUERY
static int query_mode;

__declspec(dllexport) void CmmFixture_SetQueryMode(int mode) {
    query_mode = mode;
}

CRIMSON_HOST_API int CrimsonModMenu_GetApi(uint32_t version, void* out_api, uint32_t out_size) {
    CrimsonModMenuApiV1* api = (CrimsonModMenuApiV1*)out_api;
    if (!query_mode || version != 1 || !api || out_size < sizeof(*api)) return 0;
    *api = (CrimsonModMenuApiV1){0};
    api->api_version = query_mode == 1 ? 2 : 1;
    api->struct_size = query_mode == 2 ? sizeof(*api) - 1 : sizeof(*api);
    if (query_mode != 3) {
        api->register_mod = &CrimsonModMenu_Register;
        if (query_mode != 4) api->unregister_mod = &CrimsonModMenu_Unregister;
    }
    return 1;
}
#endif
