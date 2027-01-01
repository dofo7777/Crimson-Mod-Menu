// 模拟错误协商响应与恢复成功，所有业务函数来自测试进程传入的真实表。
// Simulate invalid negotiation and recovery using the real table supplied by the test process.
#include "crimson_mod_menu_api.h"
#include <string.h>
#include <windows.h>

// 从独立 DLL 调用输入 API，验证主程序 IAT 以外的调用同样被隔离。
// Call input APIs from an independent DLL to verify isolation beyond the main executable's IAT.
__declspec(dllexport) SHORT CmmFixture_ReadKeyState(int key) { volatile SHORT value = GetKeyState(key); return value; }
__declspec(dllexport) BOOL CmmFixture_ReadKeyboardState(PBYTE keys) { volatile BOOL value = GetKeyboardState(keys); return value; }
__declspec(dllexport) int CmmFixture_ShowCursor(BOOL show) { volatile int value = ShowCursor(show); return value; }
__declspec(dllexport) HCURSOR CmmFixture_SetCursor(HCURSOR cursor) { volatile HCURSOR value = SetCursor(cursor); return value; }
// 模拟兼容层已提供的原始输入入口，正常系统读取仍由原接口处理。
// Simulate an existing compatibility wrapper for raw input and forward ordinary system reads.
__declspec(dllexport) UINT WINAPI CmmFixture_RawInput(HRAWINPUT handle, UINT command, LPVOID data, PUINT size, UINT header) {
    if (handle != (HRAWINPUT)(UINT_PTR)42 || command != RID_INPUT || !data || !size || *size < sizeof(RAWINPUT))
        return GetRawInputData(handle, command, data, size, header);
    RAWINPUT* raw = (RAWINPUT*)data;
    memset(raw, 0, sizeof(*raw));
    raw->header.dwSize = sizeof(*raw);
    raw->header.dwType = RIM_TYPEMOUSE;
    raw->data.mouse.lLastX = 42;
    return sizeof(*raw);
}
static CrimsonModMenuApiV1 source;
static int mode;
__declspec(dllexport) void CmmFixture_SetApi(const CrimsonModMenuApiV1* api, int value) { source = *api; mode = value; }
CRIMSON_HOST_API int CrimsonModMenu_GetApi(uint32_t version, void* out, uint32_t size) {
    CrimsonModMenuApiV1* api = (CrimsonModMenuApiV1*)out;
    if (mode == 0 || version != 1 || !out || size < sizeof(*api)) return 0;
    if (mode == 6) {
        memcpy(out,&source,CRIMSON_MOD_MENU_API_V1_BASE_SIZE);
        api->struct_size=CRIMSON_MOD_MENU_API_V1_BASE_SIZE;
        return 1;
    }
    *api = source;
    if (mode == 1) api->api_version = 2;
    if (mode == 2) api->struct_size--;
    if (mode == 3) api->register_mod = 0;
    if (mode == 4) api->show_dialog = 0;
    if (mode == 7) api->show_toast=0;
    if (mode == 8) api->struct_size=CRIMSON_MOD_MENU_API_V1_BASE_SIZE;
    if (mode == 9) api->struct_size=sizeof(*api)+8;
    return 1;
}
