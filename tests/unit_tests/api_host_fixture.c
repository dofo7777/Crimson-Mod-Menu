// 模拟错误协商响应与恢复成功，所有业务函数来自测试进程传入的真实表。
// Simulate invalid negotiation and recovery using the real table supplied by the test process.
#include "crimson_mod_menu_api_v1.h"
static CrimsonModMenuApiV1 source;
static int mode;
__declspec(dllexport) void CmmFixture_SetApi(const CrimsonModMenuApiV1* api, int value) { source = *api; mode = value; }
CRIMSON_HOST_API int CrimsonModMenu_GetApi(uint32_t version, void* out, uint32_t size) {
    CrimsonModMenuApiV1* api = (CrimsonModMenuApiV1*)out;
    if (mode == 0 || version != 1 || !out || size < sizeof(*api)) return 0;
    *api = source;
    if (mode == 1) api->api_version = 2;
    if (mode == 2) api->struct_size--;
    if (mode == 3) api->register_mod = 0;
    if (mode == 4) api->show_dialog = 0;
    return 1;
}
