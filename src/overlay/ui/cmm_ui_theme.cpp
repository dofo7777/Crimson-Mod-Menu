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
    SafeRelease(&m_lineBrush);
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

    // [GameCSS] settingsview.css:36-44, tabbar.css:73-91, cdcommon_font.css:6-67, selection.css:23-28, gauge.css:16-17, cdcommon.css:154-183
    dc->CreateSolidColorBrush(D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 1.0f), &m_goldBrush);         // [GameCSS] settingsview.css:36 #f9d598
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 210.0f / 255.0f, 146.0f / 255.0f, 1.0f), &m_yellowBrush);                  // [GameCSS] tabbar.css:91, cdcommon_font.css:12 #ffd292
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 216.0f / 255.0f, 113.0f / 255.0f, 1.0f), &m_tabUnderlineBrush);            // [GameCSS] tabbar.css:73 #ffd871
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 231.0f / 255.0f, 194.0f / 255.0f, 1.0f), &m_beigeBrush);                   // [GameCSS] cdcommon_font.css:11 #ffe7c2
    dc->CreateSolidColorBrush(D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.45f), &m_goldDimBrush);
    dc->CreateSolidColorBrush(D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.08f), &m_focusWashBrush);
    dc->CreateSolidColorBrush(D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 1.0f), &m_whiteBrush);        // [GameCSS] cdcommon_font.css:62 #f6f0f0
    dc->CreateSolidColorBrush(D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.70f), &m_whiteSoftBrush);   // [GameCSS] tabbar.css:85 opacity: 0.7
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), &m_pureWhiteBrush);                                     // [GameCSS] tabbar.css:75, cdcommon.css:157 #ffffff
    // [GameCSS] cdcommon_font.css:6-45 text-shadow: 2px 2px 1px #181818
    dc->CreateSolidColorBrush(D2D1::ColorF(24.0f / 255.0f, 24.0f / 255.0f, 24.0f / 255.0f, 0.85f), &m_shadowBrush);
    dc->CreateSolidColorBrush(D2D1::ColorF(24.0f / 255.0f, 24.0f / 255.0f, 24.0f / 255.0f, 0.145f), &m_shadowSoftBrush);
    dc->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.45f), &m_strokeBrush);                                       // [GameCSS] keyguide.css:27 #00000066
    dc->CreateSolidColorBrush(D2D1::ColorF(172.0f / 255.0f, 172.0f / 255.0f, 172.0f / 255.0f, 1.0f), &m_textDimBrush);      // [GameCSS] settingsview.css:55 #acacac
    dc->CreateSolidColorBrush(D2D1::ColorF(158.0f / 255.0f, 158.0f / 255.0f, 158.0f / 255.0f, 1.0f), &m_dotGrayBrush);      // [GameCSS] selection.css:23 #9e9e9e
    dc->CreateSolidColorBrush(D2D1::ColorF(81.0f / 255.0f, 81.0f / 255.0f, 81.0f / 255.0f, 1.0f), &m_disabledBrush);        // [GameCSS] settingsview.css:44 #515151
    dc->CreateSolidColorBrush(D2D1::ColorF(23.0f / 255.0f, 23.0f / 255.0f, 23.0f / 255.0f, 0.88f), &m_backdropBrush);       // [GameCSS] settingsview.css:57 #171717 (0.88 遮蔽底层游戏界面)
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
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), &m_lineBrush);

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

    // [GameCSS] itemlist.css:37 .list-item-focus-bg.color-long-bg：
    // #eed6a6 从 x=1px 到 x=636.6px 向右渐隐（start-opacity: 0.5 -> end-opacity: 0.1），叠在 #3f3b36 行底上复刻实机暖金聚焦条
    {
        D2D1_GRADIENT_STOP stops[2] = {
            { 0.0f, D2D1::ColorF(238.0f / 255.0f, 214.0f / 255.0f, 166.0f / 255.0f, 0.34f) },
            { 1.0f, D2D1::ColorF(238.0f / 255.0f, 214.0f / 255.0f, 166.0f / 255.0f, 0.08f) }
        };
        ID2D1GradientStopCollection* col = nullptr;
        if (SUCCEEDED(dc->CreateGradientStopCollection(stops, 2, &col)) && col) {
            dc->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(Layout::kListLeft + 1.0f, 0.0f),
                                                    D2D1::Point2F(Layout::kListLeft + 636.625f, 0.0f)),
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
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 18.0f, L"", &m_formatKeyguide); // keyguide.thtml:65 font-text-sub-white (18px)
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
    // 复刻 CdCommon_Font.css：text-shadow: 2px 2px 1px #181818（单次投影 + 主文字，避免软件目标每字 6 次 DrawText 卡顿）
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
    if (m_shadowBrush) {
        const float off = shadow3 ? 2.0f : 1.0f;
        dc->DrawText(text.c_str(), len, fmt,
                     D2D1::RectF(rect.left + off, rect.top + off, rect.right + off, rect.bottom + off),
                     m_shadowBrush);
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
    if (!dc || !m_lineBrush || width <= 1.0f || height <= 0.0f) return;
    const float sx = std::floor(x);
    const float sy = std::floor(y);
    const float edgeW = std::floor(width * 0.18f);
    D2D1_COLOR_F edgeColor = centerColor;
    edgeColor.a *= 0.40f;
    m_lineBrush->SetColor(edgeColor);
    if (edgeW > 0.5f) {
        dc->FillRectangle(D2D1::RectF(sx, sy, sx + edgeW, sy + height), m_lineBrush);
        dc->FillRectangle(D2D1::RectF(sx + width - edgeW, sy, sx + width, sy + height), m_lineBrush);
    }
    m_lineBrush->SetColor(centerColor);
    dc->FillRectangle(D2D1::RectF(sx + edgeW, sy, sx + width - edgeW, sy + height), m_lineBrush);
}

void UiTheme::DrawVerticalFadeLine(ID2D1RenderTarget* dc, float x, float y, float width,
                                   float height, const D2D1_COLOR_F& topColor) const {
    if (!dc || !m_lineBrush || height <= 1.0f || width <= 0.0f) return;
    const float sx = std::floor(x);
    const float sy = std::floor(y);
    const float h1 = std::floor(height * 0.65f);
    m_lineBrush->SetColor(topColor);
    dc->FillRectangle(D2D1::RectF(sx, sy, sx + width, sy + h1), m_lineBrush);
    D2D1_COLOR_F tailColor = topColor;
    tailColor.a *= 0.35f;
    m_lineBrush->SetColor(tailColor);
    dc->FillRectangle(D2D1::RectF(sx, sy + h1, sx + width, sy + height), m_lineBrush);
}

} // namespace cmm::ui
