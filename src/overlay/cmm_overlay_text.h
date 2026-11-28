// 内部文字渲染服务；C 导出及版本适配由 src/api 统一负责。
// Internal text rendering services; src/api owns C exports and version adapters.
#pragma once
#include "crimson_mod_menu_api_v1.h"

namespace cmm {
int DrawTextUtf8(void* d2d1_render_target, const char* text_utf8, float x, float y, float width, float height, float font_size, const CrimsonColorRGBA* color, int shadowed);
int DrawTextWide(void* d2d1_render_target, const wchar_t* text_wide, float x, float y, float width, float height, float font_size, const CrimsonColorRGBA* color, int shadowed);
int DrawTextUtf8Ex(void* d2d1_render_target, const char* text_utf8, float x, float y, float width, float height, const CrimsonDrawTextParams* params);
int DrawTextWideEx(void* d2d1_render_target, const wchar_t* text_wide, float x, float y, float width, float height, const CrimsonDrawTextParams* params);
}
