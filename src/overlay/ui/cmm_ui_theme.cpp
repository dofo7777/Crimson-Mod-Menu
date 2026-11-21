#include "cmm_ui_theme.h"
#include "../cmm_font_loader.h"
#include "../cmm_overlay_assets.h"

#include <algorithm>

namespace cmm::ui {
namespace {

template <typename T>
void SafeRelease(T** pp) {
    if (pp && *pp) {
        (*pp)->Release();
        *pp = nullptr;
    }
}

} // namespace

void UiTheme::ReleaseBrushes() {
    SafeRelease(&m_goldBrush);
    SafeRelease(&m_yellowBrush);
    SafeRelease(&m_tabUnderlineBrush);
    SafeRelease(&m_beigeBrush);
    SafeRelease(&m_goldDimBrush);
    SafeRelease(&m_focusWashBrush);
    SafeRelease(&m_whiteBrush);
    SafeRelease(&m_whiteSoftBrush);
    SafeRelease(&m_pureWhiteBrush);
    SafeRelease(&m_shadowBrush);
    SafeRelease(&m_shadowSoftBrush);
    SafeRelease(&m_strokeBrush);
    SafeRelease(&m_textDimBrush);
    SafeRelease(&m_dotGrayBrush);
    SafeRelease(&m_disabledBrush);
    SafeRelease(&m_backdropBrush);
    SafeRelease(&m_slotBgBrush);
    SafeRelease(&m_trackBgBrush);
    SafeRelease(&m_decoLineBrush);
    SafeRelease(&m_scrollTrackBrush);
    SafeRelease(&m_gaugeBorderBrush);
    SafeRelease(&m_gaugeFillBrush);
    SafeRelease(&m_gaugeBackBrush);
    SafeRelease(&m_editBgBrush);
    SafeRelease(&m_editBorderBrush);
    SafeRelease(&m_editTextBrush);
    SafeRelease(&m_editSelBrush);
    SafeRelease(&m_orangeBrush);
    SafeRelease(&m_dimOverlayBrush);
    SafeRelease(&m_swatchBrush);
    SafeRelease(&m_borderDarkBrush);
    SafeRelease(&m_borderBrightBrush);
    SafeRelease(&m_focusInkBrush);
    SafeRelease(&m_hoverDiagTintBrush);
    SafeRelease(&m_pureBlackBrush);
    SafeRelease(&m_bottomFadeBrush);
    SafeRelease(&m_rowDiagMaskBrush);
    SafeRelease(&m_focusInkMaskBrush);
}

void UiTheme::ReleaseTextFormats() {
    SafeRelease(&m_formatTab);
    SafeRelease(&m_formatSection);
    SafeRelease(&m_formatItem);
    SafeRelease(&m_formatValue);
    SafeRelease(&m_formatValueLeft);
    SafeRelease(&m_formatDescTitle);
    SafeRelease(&m_formatDescBody);
    SafeRelease(&m_formatSmall);
    SafeRelease(&m_formatVersion);
    SafeRelease(&m_formatKeyguide);
    SafeRelease(&m_formatEdit);
    SafeRelease(&m_formatEditMultiline);
}

void UiTheme::Release() {
    ReleaseBrushes();
    ReleaseTextFormats();
    SafeRelease(&m_textRenderingParams);
    m_dc = nullptr;
    m_dwriteFactory = nullptr;
    m_lastLangCode.clear();
    m_currentFontFamily.clear();
    m_lastFontCollection = nullptr;
}

void UiTheme::CreateBrushes(ID2D1RenderTarget* dc) {
    ReleaseBrushes();
    if (!dc) return;

    dc->CreateSolidColorBrush(D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 1.0f), &m_goldBrush);         // #f9d598
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 210.0f / 255.0f, 146.0f / 255.0f, 1.0f), &m_yellowBrush);                  // #ffd292
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 216.0f / 255.0f, 113.0f / 255.0f, 1.0f), &m_tabUnderlineBrush);            // #ffd871
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 231.0f / 255.0f, 194.0f / 255.0f, 1.0f), &m_beigeBrush);                   // #ffe7c2
    dc->CreateSolidColorBrush(D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.45f), &m_goldDimBrush);
    dc->CreateSolidColorBrush(D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.08f), &m_focusWashBrush);
    dc->CreateSolidColorBrush(D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 1.0f), &m_whiteBrush);        // #f6f0f0
    dc->CreateSolidColorBrush(D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.68f), &m_whiteSoftBrush);
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), &m_pureWhiteBrush);
    // 复刻游戏 CdCommon_Font.css (text-shadow: 2px 2px 1px #181818) 归一化 1px 高斯核（中心 0.42 + 四邻域 4×0.145 = 1.00）
    dc->CreateSolidColorBrush(D2D1::ColorF(24.0f / 255.0f, 24.0f / 255.0f, 24.0f / 255.0f, 0.42f), &m_shadowBrush);
    dc->CreateSolidColorBrush(D2D1::ColorF(24.0f / 255.0f, 24.0f / 255.0f, 24.0f / 255.0f, 0.145f), &m_shadowSoftBrush);
    dc->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.45f), &m_strokeBrush);
    dc->CreateSolidColorBrush(D2D1::ColorF(172.0f / 255.0f, 172.0f / 255.0f, 172.0f / 255.0f, 1.0f), &m_textDimBrush);      // #acacac
    dc->CreateSolidColorBrush(D2D1::ColorF(158.0f / 255.0f, 158.0f / 255.0f, 158.0f / 255.0f, 1.0f), &m_dotGrayBrush);      // #9e9e9e
    dc->CreateSolidColorBrush(D2D1::ColorF(81.0f / 255.0f, 81.0f / 255.0f, 81.0f / 255.0f, 1.0f), &m_disabledBrush);        // #515151
    dc->CreateSolidColorBrush(D2D1::ColorF(23.0f / 255.0f, 23.0f / 255.0f, 23.0f / 255.0f, 0.80f), &m_backdropBrush);       // #171717 @80%
    dc->CreateSolidColorBrush(D2D1::ColorF(37.0f / 255.0f, 36.0f / 255.0f, 35.0f / 255.0f, 0.65f), &m_slotBgBrush);         // #252423
    dc->CreateSolidColorBrush(D2D1::ColorF(26.0f / 255.0f, 25.0f / 255.0f, 24.0f / 255.0f, 0.88f), &m_trackBgBrush);
    dc->CreateSolidColorBrush(D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.24f), &m_decoLineBrush);
    dc->CreateSolidColorBrush(D2D1::ColorF(229.0f / 255.0f, 210.0f / 255.0f, 201.0f / 255.0f, 0.20f), &m_scrollTrackBrush); // cdcommon.css vscroll-track
    dc->CreateSolidColorBrush(D2D1::ColorF(108.0f / 255.0f, 108.0f / 255.0f, 108.0f / 255.0f, 1.0f), &m_gaugeBorderBrush);  // #6c6c6c (gauge.css)
    dc->CreateSolidColorBrush(D2D1::ColorF(243.0f / 255.0f, 240.0f / 255.0f, 225.0f / 255.0f, 1.0f), &m_gaugeFillBrush);    // #f3f0e1 (gauge.css)
    dc->CreateSolidColorBrush(D2D1::ColorF(16.0f / 255.0f, 16.0f / 255.0f, 16.0f / 255.0f, 1.0f), &m_gaugeBackBrush);
    dc->CreateSolidColorBrush(D2D1::ColorF(53.0f / 255.0f, 53.0f / 255.0f, 53.0f / 255.0f, 1.0f), &m_editBgBrush);          // #353535 (cdcommon.css)
    dc->CreateSolidColorBrush(D2D1::ColorF(83.0f / 255.0f, 83.0f / 255.0f, 83.0f / 255.0f, 1.0f), &m_editBorderBrush);      // #535353 (cdcommon.css)
    dc->CreateSolidColorBrush(D2D1::ColorF(200.0f / 255.0f, 200.0f / 255.0f, 200.0f / 255.0f, 1.0f), &m_editTextBrush);     // #c8c8c8 (cdcommon.css)
    dc->CreateSolidColorBrush(D2D1::ColorF(241.0f / 255.0f, 148.0f / 255.0f, 8.0f / 255.0f, 0.35f), &m_editSelBrush);       // 选区高亮
    dc->CreateSolidColorBrush(D2D1::ColorF(241.0f / 255.0f, 148.0f / 255.0f, 8.0f / 255.0f, 1.0f), &m_orangeBrush);         // #f19408 (cdcommon.css)
    dc->CreateSolidColorBrush(D2D1::ColorF(23.0f / 255.0f, 23.0f / 255.0f, 23.0f / 255.0f, 0.65f), &m_dimOverlayBrush);
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), &m_swatchBrush);
    dc->CreateSolidColorBrush(D2D1::ColorF(88.0f / 255.0f, 62.0f / 255.0f, 28.0f / 255.0f, 0.85f), &m_borderDarkBrush);
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 248.0f / 255.0f, 214.0f / 255.0f, 0.65f), &m_borderBrightBrush);
    dc->CreateSolidColorBrush(D2D1::ColorF(238.0f / 255.0f, 214.0f / 255.0f, 166.0f / 255.0f, 1.0f), &m_focusInkBrush); // #eed6a6
    dc->CreateSolidColorBrush(D2D1::ColorF(241.0f / 255.0f, 233.0f / 255.0f, 218.0f / 255.0f, 1.0f), &m_hoverDiagTintBrush); // #f1e9da
    dc->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 1.0f), &m_pureBlackBrush);

    // 底部暗底渐变（起点/终点在绘制时随 viewH 动态对齐，零分配）
    {
        D2D1_GRADIENT_STOP stops[2] = {
            { 0.0f, D2D1::ColorF(24.0f / 255.0f, 24.0f / 255.0f, 24.0f / 255.0f, 0.0f) },
            { 1.0f, D2D1::ColorF(24.0f / 255.0f, 24.0f / 255.0f, 24.0f / 255.0f, 0.88f) }
        };
        ID2D1GradientStopCollection* col = nullptr;
        if (SUCCEEDED(dc->CreateGradientStopCollection(stops, 2, &col)) && col) {
            dc->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(0.0f, 0.0f), D2D1::Point2F(0.0f, 145.0f)),
                col, &m_bottomFadeBrush);
            col->Release();
        }
    }

    // 对齐 SettingsView.css .setting-slider-list-back-color-wrap：start-point: 100px (1.0) -> width: 600px (0.30)
    {
        D2D1_GRADIENT_STOP stops[2] = {
            { 0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f) },
            { 1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.30f) }
        };
        ID2D1GradientStopCollection* col = nullptr;
        if (SUCCEEDED(dc->CreateGradientStopCollection(stops, 2, &col)) && col) {
            dc->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(Layout::kListLeft + 100.0f, 0.0f),
                                                    D2D1::Point2F(Layout::kListLeft + 700.0f, 0.0f)),
                col, &m_rowDiagMaskBrush);
            col->Release();
        }
    }

    // 聚焦行暖金内底渐变（均匀微暖金底，左 0.42 → 右 0.28，保持整行斜纹清晰可见）
    {
        D2D1_GRADIENT_STOP stops[2] = {
            { 0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.42f) },
            { 1.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.28f) }
        };
        ID2D1GradientStopCollection* col = nullptr;
        if (SUCCEEDED(dc->CreateGradientStopCollection(stops, 2, &col)) && col) {
            dc->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(Layout::kListLeft, 0.0f),
                                                    D2D1::Point2F(Layout::kListLeft + Layout::kListWidth, 0.0f)),
                col, &m_focusInkMaskBrush);
            col->Release();
        }
    }
}

ID2D1LinearGradientBrush* UiTheme::BottomFadeBrush(float bottomY) const noexcept {
    if (m_bottomFadeBrush) {
        m_bottomFadeBrush->SetStartPoint(D2D1::Point2F(0.0f, bottomY - 145.0f));
        m_bottomFadeBrush->SetEndPoint(D2D1::Point2F(0.0f, bottomY));
    }
    return m_bottomFadeBrush;
}

void UiTheme::CreateTextFormats(IDWriteFactory* dwriteFactory, const std::string& langCode) {
    ReleaseTextFormats();
    if (!dwriteFactory) return;

    const std::wstring family = FontLoader::Instance().ResolveFontFamilyForLanguage(langCode);
    IDWriteFontCollection* fontCol = FontLoader::Instance().GetFontCollection();
    m_currentFontFamily = family;
    m_lastFontCollection = fontCol;
    m_lastLangCode = langCode;

    const wchar_t* fontName = m_currentFontFamily.c_str();
    IDWriteFontCollection* useCol = nullptr;
    if (fontCol) {
        UINT32 idx = 0;
        BOOL exists = FALSE;
        if (SUCCEEDED(fontCol->FindFamilyName(fontName, &idx, &exists)) && exists) {
            useCol = fontCol;
        }
    }

    const DWRITE_FONT_WEIGHT titleW = useCol ? DWRITE_FONT_WEIGHT_NORMAL : DWRITE_FONT_WEIGHT_BOLD;
    const DWRITE_FONT_WEIGHT semiW  = useCol ? DWRITE_FONT_WEIGHT_NORMAL : DWRITE_FONT_WEIGHT_SEMI_BOLD;

    // 严格对齐 CdCommon_Font.css 字号体系：24 / 21 / 19 / 18 / 17 / 15
    // Tabbar.thtml #QuickSlotHeaderText 使用 font-text-sub-white (18px)
    dwriteFactory->CreateTextFormat(fontName, useCol, semiW,  DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 18.0f, L"", &m_formatTab);
    dwriteFactory->CreateTextFormat(fontName, useCol, titleW, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 24.0f, L"", &m_formatSection);
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 19.0f, L"", &m_formatItem);
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 19.0f, L"", &m_formatValue);
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 19.0f, L"", &m_formatValueLeft);
    dwriteFactory->CreateTextFormat(fontName, useCol, titleW, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 24.0f, L"", &m_formatDescTitle);
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 17.0f, L"", &m_formatDescBody);
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 15.0f, L"", &m_formatSmall);
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 15.0f, L"", &m_formatVersion);
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 17.0f, L"", &m_formatKeyguide);
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 15.0f, L"", &m_formatEdit);
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 15.0f, L"", &m_formatEditMultiline);

    if (m_formatTab)           { m_formatTab->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER); m_formatTab->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); m_formatTab->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP); }
    if (m_formatSection)       { m_formatSection->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING); m_formatSection->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); }
    if (m_formatItem)          { m_formatItem->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING); m_formatItem->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); m_formatItem->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP); }
    if (m_formatValue)         { m_formatValue->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER); m_formatValue->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); m_formatValue->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP); }
    if (m_formatValueLeft)     { m_formatValueLeft->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING); m_formatValueLeft->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); m_formatValueLeft->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP); }
    if (m_formatDescTitle)     { m_formatDescTitle->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING); m_formatDescTitle->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR); m_formatDescTitle->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP); }
    if (m_formatDescBody)      { m_formatDescBody->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING); m_formatDescBody->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR); m_formatDescBody->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP); }
    if (m_formatSmall)         { m_formatSmall->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING); m_formatSmall->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); }
    if (m_formatVersion)       { m_formatVersion->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING); m_formatVersion->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); }
    if (m_formatKeyguide)      { m_formatKeyguide->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING); m_formatKeyguide->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); m_formatKeyguide->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP); }
    if (m_formatEdit)          { m_formatEdit->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING); m_formatEdit->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); m_formatEdit->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP); }
    if (m_formatEditMultiline) { m_formatEditMultiline->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING); m_formatEditMultiline->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR); m_formatEditMultiline->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP); }
}

void UiTheme::EnsureResources(ID2D1RenderTarget* dc, IDWriteFactory* dwriteFactory,
                              HMODULE selfModule, const std::string& langCode) {
    if (!dc || !dwriteFactory) return;
    m_dwriteFactory = dwriteFactory;

    // 严格对齐 CrimsonDesert.exe 字形栅格化实证（0x1442a053d: FT_Load_Glyph(..., 0x8006 = FT_LOAD_NO_HINTING | FT_LOAD_NO_AUTOHINT | FT_LOAD_RENDER)）：
    // 使用无微调纯轮廓抗锯齿（DWRITE_RENDERING_MODE_OUTLINE, enhancedContrast=0.0, clearTypeLevel=0.0），
    // 消除 ClearType/网格对齐带来的笔画粗细跳变与锯齿，1:1 贴近游戏 FreeType 无微调灰阶覆盖率。
    if (!m_textRenderingParams) {
        dwriteFactory->CreateCustomRenderingParams(
            1.8f, 0.0f, 0.0f, DWRITE_PIXEL_GEOMETRY_FLAT,
            DWRITE_RENDERING_MODE_OUTLINE,
            &m_textRenderingParams);
    }

    if (m_dc != dc || !m_goldBrush) {
        m_dc = dc;
        dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        if (m_textRenderingParams) {
            dc->SetTextRenderingParams(m_textRenderingParams);
        }
        OverlayAssets::Instance().LoadResources(dc, selfModule);
        CreateBrushes(dc);
    }

    const std::wstring family = FontLoader::Instance().ResolveFontFamilyForLanguage(langCode);
    IDWriteFontCollection* fontCol = FontLoader::Instance().GetFontCollection();
    if (m_lastLangCode != langCode || m_currentFontFamily != family || m_lastFontCollection != fontCol || !m_formatItem) {
        CreateTextFormats(dwriteFactory, langCode);
    }
}

void UiTheme::DrawTextShadowed(ID2D1RenderTarget* dc, const std::wstring& text,
                               IDWriteTextFormat* fmt, const D2D1_RECT_F& rect, ID2D1Brush* fg) const {
    if (!dc || !fmt || !fg || text.empty()) return;
    const auto len = static_cast<UINT32>(text.size());
    // 复刻 CdCommon_Font.css：text-shadow: 2px 2px 1px #181818（1px 柔和抗锯齿羽化 + 核心投影）
    if (m_shadowSoftBrush) {
        dc->DrawText(text.c_str(), len, fmt, D2D1::RectF(rect.left + 1.0f, rect.top + 2.0f, rect.right + 1.0f, rect.bottom + 2.0f), m_shadowSoftBrush);
        dc->DrawText(text.c_str(), len, fmt, D2D1::RectF(rect.left + 3.0f, rect.top + 2.0f, rect.right + 3.0f, rect.bottom + 2.0f), m_shadowSoftBrush);
        dc->DrawText(text.c_str(), len, fmt, D2D1::RectF(rect.left + 2.0f, rect.top + 1.0f, rect.right + 2.0f, rect.bottom + 1.0f), m_shadowSoftBrush);
        dc->DrawText(text.c_str(), len, fmt, D2D1::RectF(rect.left + 2.0f, rect.top + 3.0f, rect.right + 2.0f, rect.bottom + 3.0f), m_shadowSoftBrush);
    }
    if (m_shadowBrush) {
        dc->DrawText(text.c_str(), len, fmt,
                     D2D1::RectF(rect.left + 2.0f, rect.top + 2.0f, rect.right + 2.0f, rect.bottom + 2.0f),
                     m_shadowBrush);
    }
    dc->DrawText(text.c_str(), len, fmt, rect, fg);
}

void UiTheme::DrawTextStroked(ID2D1RenderTarget* dc, const std::wstring& text,
                              IDWriteTextFormat* fmt, const D2D1_RECT_F& rect,
                              ID2D1Brush* fg, bool shadow3) const {
    if (!dc || !fmt || !fg || text.empty()) return;
    const auto len = static_cast<UINT32>(text.size());
    if (m_strokeBrush) {
        dc->DrawText(text.c_str(), len, fmt, D2D1::RectF(rect.left - 1.0f, rect.top, rect.right - 1.0f, rect.bottom), m_strokeBrush);
        dc->DrawText(text.c_str(), len, fmt, D2D1::RectF(rect.left + 1.0f, rect.top, rect.right + 1.0f, rect.bottom), m_strokeBrush);
        dc->DrawText(text.c_str(), len, fmt, D2D1::RectF(rect.left, rect.top - 1.0f, rect.right, rect.bottom - 1.0f), m_strokeBrush);
        dc->DrawText(text.c_str(), len, fmt, D2D1::RectF(rect.left, rect.top + 1.0f, rect.right, rect.bottom + 1.0f), m_strokeBrush);
    }
    if (shadow3 && m_shadowBrush) {
        dc->DrawText(text.c_str(), len, fmt, D2D1::RectF(rect.left + 3.0f, rect.top + 3.0f, rect.right + 3.0f, rect.bottom + 3.0f), m_shadowBrush);
    }
    dc->DrawText(text.c_str(), len, fmt, rect, fg);
}

float UiTheme::MeasureTextWidth(const std::wstring& text, IDWriteTextFormat* fmt, float maxWidth) const {
    if (!m_dwriteFactory || !fmt || text.empty()) return 0.0f;
    IDWriteTextLayout* layout = nullptr;
    if (FAILED(m_dwriteFactory->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), fmt, maxWidth, 64.0f, &layout)) || !layout)
        return static_cast<float>(text.size()) * 16.0f;
    DWRITE_TEXT_METRICS metrics{};
    layout->GetMetrics(&metrics);
    layout->Release();
    return metrics.widthIncludingTrailingWhitespace;
}

void UiTheme::DrawHorizontalFadeLine(ID2D1RenderTarget* dc, float x, float y, float width,
                                     float height, const D2D1_COLOR_F& centerColor) const {
    if (!dc || width <= 1.0f || height <= 0.0f) return;
    const float sx = std::floor(x);
    const float sy = std::floor(y);
    D2D1_COLOR_F transparent = centerColor;
    transparent.a = 0.0f;
    D2D1_GRADIENT_STOP stops[4] = {
        { 0.0f, transparent },
        { 0.18f, centerColor },
        { 0.82f, centerColor },
        { 1.0f, transparent }
    };
    ID2D1GradientStopCollection* col = nullptr;
    if (FAILED(dc->CreateGradientStopCollection(stops, 4, &col)) || !col) return;
    ID2D1LinearGradientBrush* brush = nullptr;
    if (SUCCEEDED(dc->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(sx, sy), D2D1::Point2F(sx + width, sy)),
            col, &brush)) && brush) {
        dc->FillRectangle(D2D1::RectF(sx, sy, sx + width, sy + height), brush);
        brush->Release();
    }
    col->Release();
}

void UiTheme::DrawVerticalFadeLine(ID2D1RenderTarget* dc, float x, float y, float width,
                                   float height, const D2D1_COLOR_F& topColor) const {
    if (!dc || height <= 1.0f || width <= 0.0f) return;
    const float sx = std::floor(x);
    const float sy = std::floor(y);
    D2D1_COLOR_F transparent = topColor;
    transparent.a = 0.0f;
    D2D1_GRADIENT_STOP stops[2] = {
        { 0.0f, topColor },
        { 1.0f, transparent }
    };
    ID2D1GradientStopCollection* col = nullptr;
    if (FAILED(dc->CreateGradientStopCollection(stops, 2, &col)) || !col) return;
    ID2D1LinearGradientBrush* brush = nullptr;
    if (SUCCEEDED(dc->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(sx, sy), D2D1::Point2F(sx, sy + height)),
            col, &brush)) && brush) {
        dc->FillRectangle(D2D1::RectF(sx, sy, sx + width, sy + height), brush);
        brush->Release();
    }
    col->Release();
}

} // namespace cmm::ui
