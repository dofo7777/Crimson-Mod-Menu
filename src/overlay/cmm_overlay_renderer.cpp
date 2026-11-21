#include "cmm_overlay_renderer.h"
#include "cmm_font_loader.h"
#include "../bridge/cmm_i18n.h"
#include <crimson_mod_menu_api.h>

#include <algorithm>
#include <string>

// 本文件：OverlayRenderer 门面实现 —— 全部转发给 ui::UiController，并导出原生文字渲染接口
// This file: implements the OverlayRenderer facade — forwards to ui::UiController and exports native text render APIs.

namespace cmm {

// 返回全局单例
// Return the global singleton
OverlayRenderer& OverlayRenderer::Instance() {
    static OverlayRenderer s_instance;
    return s_instance;
}

// 初始化内部控制器
// Initialize the internal controller
bool OverlayRenderer::Initialize(ID2D1RenderTarget* dc, IDWriteFactory* dwriteFactory, HMODULE selfModule) {
    return m_controller.Initialize(dc, dwriteFactory, selfModule);
}

// 释放内部控制器资源
// Release the internal controller resources
void OverlayRenderer::Release() {
    m_controller.Release();
}

// 渲染一帧并透传返回值（false 表示请求关闭菜单）
// Render one frame and pass through the result (false requests closing the menu)
bool OverlayRenderer::RenderFrame(ID2D1RenderTarget* dc, float screenWidth, float screenHeight,
                                  const std::string& currentLanguage) {
    return m_controller.RenderFrame(dc, screenWidth, screenHeight, currentLanguage);
}

} // namespace cmm

extern "C" {

// C API：通过扩展参数在叠加层上绘制宽字符文本（支持自定义字号、颜色、原生阴影开关、对齐方式与字体族）
// C API: draw wide-character text on the overlay via extended parameters (supports size, color, shadow toggle, alignment, and font family)
CRIMSON_HOST_API int CrimsonModMenu_DrawTextWideEx(
    void* d2d1_render_target,
    const wchar_t* text_wide,
    float x,
    float y,
    float width,
    float height,
    const CrimsonDrawTextParams* params) {
    if (!d2d1_render_target || !text_wide || text_wide[0] == L'\0' || width <= 0.0f || height <= 0.0f) {
        return 0;
    }

    auto dc = static_cast<ID2D1RenderTarget*>(d2d1_render_target);
    IDWriteFactory* dwrite = cmm::OverlayRenderer::Instance().GetDWriteFactory();
    IDWriteFactory* createdDwrite = nullptr;
    if (!dwrite) {
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&createdDwrite));
        dwrite = createdDwrite;
    }
    if (!dwrite) return 0;

    const std::string lang = cmm::I18nManager::Instance().GetActiveLanguage();
    const std::wstring family = cmm::FontLoader::Instance().ResolveFontFamilyForLanguage(lang);
    IDWriteFontCollection* fontCol = cmm::FontLoader::Instance().GetFontCollection();
    const wchar_t* fontName = (params && params->custom_font_family && params->custom_font_family[0] != L'\0')
        ? params->custom_font_family
        : family.c_str();
    IDWriteFontCollection* useCol = nullptr;
    if (fontCol) {
        UINT32 idx = 0;
        BOOL exists = FALSE;
        if (SUCCEEDED(fontCol->FindFamilyName(fontName, &idx, &exists)) && exists) {
            useCol = fontCol;
        }
    }

    const float sz = (params && params->font_size > 0.0f) ? params->font_size : 18.0f;
    IDWriteTextFormat* fmt = nullptr;
    HRESULT hr = dwrite->CreateTextFormat(
        fontName,
        useCol,
        DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL,
        sz,
        L"",
        &fmt);
    if (FAILED(hr) || !fmt) {
        if (createdDwrite) createdDwrite->Release();
        return 0;
    }

    DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING;
    if (params) {
        if (params->text_alignment == 1) align = DWRITE_TEXT_ALIGNMENT_CENTER;
        else if (params->text_alignment == 2) align = DWRITE_TEXT_ALIGNMENT_TRAILING;
    }
    fmt->SetTextAlignment(align);

    DWRITE_PARAGRAPH_ALIGNMENT valign = DWRITE_PARAGRAPH_ALIGNMENT_CENTER;
    if (params) {
        if (params->paragraph_alignment == 0) valign = DWRITE_PARAGRAPH_ALIGNMENT_NEAR;
        else if (params->paragraph_alignment == 2) valign = DWRITE_PARAGRAPH_ALIGNMENT_FAR;
    }
    fmt->SetParagraphAlignment(valign);
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);

    const UINT32 len = static_cast<UINT32>(wcslen(text_wide));
    const CrimsonColorRGBA* color = params ? params->color : nullptr;
    const D2D1_COLOR_F fgColor = color
        ? D2D1::ColorF(color->r / 255.0f, color->g / 255.0f, color->b / 255.0f, color->a / 255.0f)
        : D2D1::ColorF(D2D1::ColorF::White);

    ID2D1SolidColorBrush* fgBrush = nullptr;
    hr = dc->CreateSolidColorBrush(fgColor, &fgBrush);
    if (FAILED(hr) || !fgBrush) {
        fmt->Release();
        if (createdDwrite) createdDwrite->Release();
        return 0;
    }

    const int isShadowed = params ? params->shadowed : 1;
    if (isShadowed) {
        // [GameCSS] cdcommon_font.css text-shadow: 2px 2px 1px #181818 单次投影复刻原生阴影
        // [GameCSS] cdcommon_font.css text-shadow: 2px 2px 1px #181818 single-pass shadow replicating native styling
        ID2D1SolidColorBrush* shadowBrush = nullptr;
        if (SUCCEEDED(dc->CreateSolidColorBrush(D2D1::ColorF(0x181818, fgColor.a * 0.9f), &shadowBrush)) && shadowBrush) {
            D2D1_RECT_F sRect = D2D1::RectF(x + 2.0f, y + 2.0f, x + width + 2.0f, y + height + 2.0f);
            dc->DrawText(text_wide, len, fmt, sRect, shadowBrush);
            shadowBrush->Release();
        }
    }

    D2D1_RECT_F rect = D2D1::RectF(x, y, x + width, y + height);
    dc->DrawText(text_wide, len, fmt, rect, fgBrush);

    fgBrush->Release();
    fmt->Release();
    if (createdDwrite) createdDwrite->Release();
    return 1;
}

// C API：在叠加层上使用游戏原生字体绘制宽字符文本（可选带 2px #181818 原生阴影）
// C API: draw wide-character text on the overlay using the game's native font (optionally with 2px #181818 native shadow)
CRIMSON_HOST_API int CrimsonModMenu_DrawTextWide(
    void* d2d1_render_target,
    const wchar_t* text_wide,
    float x,
    float y,
    float width,
    float height,
    float font_size,
    const CrimsonColorRGBA* color,
    int shadowed) {
    CrimsonDrawTextParams p{};
    p.font_size = font_size;
    p.color = color;
    p.shadowed = shadowed;
    p.text_alignment = 0;
    p.paragraph_alignment = 1;
    return CrimsonModMenu_DrawTextWideEx(d2d1_render_target, text_wide, x, y, width, height, &p);
}

// C API：通过扩展参数在叠加层上绘制 UTF-8 文本（支持自定义字号、颜色、原生阴影开关、对齐方式与字体族）
// C API: draw UTF-8 text on the overlay via extended parameters (supports size, color, shadow toggle, alignment, and font family)
CRIMSON_HOST_API int CrimsonModMenu_DrawTextUtf8Ex(
    void* d2d1_render_target,
    const char* text_utf8,
    float x,
    float y,
    float width,
    float height,
    const CrimsonDrawTextParams* params) {
    if (!text_utf8 || text_utf8[0] == '\0') return 0;
    int len = MultiByteToWideChar(CP_UTF8, 0, text_utf8, -1, nullptr, 0);
    if (len <= 1) return 0;
    std::wstring ws(static_cast<std::size_t>(len - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text_utf8, -1, ws.data(), len);
    return CrimsonModMenu_DrawTextWideEx(d2d1_render_target, ws.c_str(), x, y, width, height, params);
}

// C API：在叠加层上使用游戏原生字体绘制 UTF-8 文本（可选带 2px #181818 原生阴影）
// C API: draw UTF-8 text on the overlay using the game's native font (optionally with 2px #181818 native shadow)
CRIMSON_HOST_API int CrimsonModMenu_DrawTextUtf8(
    void* d2d1_render_target,
    const char* text_utf8,
    float x,
    float y,
    float width,
    float height,
    float font_size,
    const CrimsonColorRGBA* color,
    int shadowed) {
    CrimsonDrawTextParams p{};
    p.font_size = font_size;
    p.color = color;
    p.shadowed = shadowed;
    p.text_alignment = 0;
    p.paragraph_alignment = 1;
    return CrimsonModMenu_DrawTextUtf8Ex(d2d1_render_target, text_utf8, x, y, width, height, &p);
}

} // extern "C"
