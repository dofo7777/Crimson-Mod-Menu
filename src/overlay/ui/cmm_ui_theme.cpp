// 覆盖层 UI 主题：D2D 画刷与 DWrite 文本格式的创建/释放、游戏原版配色（溯源见 GameCSS 注释）、字体与抗锯齿设置、阴影文字与渐隐线绘制
// Overlay UI theme: creation/release of D2D brushes and DWrite text formats, game-original palette (traced in GameCSS comments), font & antialiasing setup, shadowed text and fade-line drawing
#include "cmm_ui_theme.h"
#include "../cmm_font_loader.h"
#include "../cmm_overlay_assets.h"

#include <algorithm>

namespace cmm::ui {
namespace {

// COM 指针安全释放模板（释放后置空）
// Safe COM pointer release template (nulls the pointer after Release)
template <typename T>
void SafeRelease(T** pp) {
    if (pp && *pp) {
        (*pp)->Release();
        *pp = nullptr;
    }
}

} // namespace

// 释放全部画刷
// Release all brushes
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
    SafeRelease(&m_modalRibbonBrush);
    SafeRelease(&m_rowDiagMaskBrush);
    SafeRelease(&m_focusInkMaskBrush);
}

// 释放全部文本格式
// Release all text formats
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

// 释放主题持有的全部 D2D/DWrite 资源并复位缓存状态
// Release every D2D/DWrite resource held by the theme and reset cached state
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

// 按游戏原版 CSS 配色创建全部纯色画刷与 3 个渐变画刷
// Create all solid brushes from the game-original CSS palette plus 3 gradient brushes
void UiTheme::CreateBrushes(ID2D1RenderTarget* dc) {
    ReleaseBrushes();
    if (!dc) return;

    // [GameCSS] settingsview.css:36-44, tabbar.css:73-91, cdcommon_font.css:6-67, selection.css:23-28, gauge.css:16-17, cdcommon.css:154-183 画刷配色溯源
    // [GameCSS] settingsview.css:36-44, tabbar.css:73-91, cdcommon_font.css:6-67, selection.css:23-28, gauge.css:16-17, cdcommon.css:154-183 brush palette sources
    dc->CreateSolidColorBrush(D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 1.0f), &m_goldBrush);         // [GameCSS] settingsview.css:36 #f9d598 金色主色
    // [GameCSS] settingsview.css:36 #f9d598 gold primary color
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 210.0f / 255.0f, 146.0f / 255.0f, 1.0f), &m_yellowBrush);                  // [GameCSS] tabbar.css:91, cdcommon_font.css:12 #ffd292 黄色强调
    // [GameCSS] tabbar.css:91, cdcommon_font.css:12 #ffd292 yellow accent
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 216.0f / 255.0f, 113.0f / 255.0f, 1.0f), &m_tabUnderlineBrush);            // [GameCSS] tabbar.css:73 #ffd871 页签下划线
    // [GameCSS] tabbar.css:73 #ffd871 tab underline
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 231.0f / 255.0f, 194.0f / 255.0f, 1.0f), &m_beigeBrush);                   // [GameCSS] cdcommon_font.css:11 #ffe7c2 米色
    // [GameCSS] cdcommon_font.css:11 #ffe7c2 beige
    dc->CreateSolidColorBrush(D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.45f), &m_goldDimBrush);
    dc->CreateSolidColorBrush(D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.08f), &m_focusWashBrush);
    dc->CreateSolidColorBrush(D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 1.0f), &m_whiteBrush);        // [GameCSS] cdcommon_font.css:62 #f6f0f0 主白
    // [GameCSS] cdcommon_font.css:62 #f6f0f0 main white
    dc->CreateSolidColorBrush(D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.70f), &m_whiteSoftBrush);   // [GameCSS] tabbar.css:85 opacity: 0.7 白色 70% 透明
    // [GameCSS] tabbar.css:85 opacity: 0.7 white at 0.7 opacity
    // [GameCSS] tabbar.css:75, cdcommon.css:157 #ffffff 纯白画刷
    // [GameCSS] tabbar.css:75, cdcommon.css:157 #ffffff pure white brush
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), &m_pureWhiteBrush);
    // [GameCSS] cdcommon_font.css:6-45 text-shadow: 2px 2px 1px #181818 文字核心阴影画刷
    // [GameCSS] cdcommon_font.css:6-45 text-shadow: 2px 2px 1px #181818 text shadow core brush
    dc->CreateSolidColorBrush(D2D1::ColorF(24.0f / 255.0f, 24.0f / 255.0f, 24.0f / 255.0f, 0.85f), &m_shadowBrush);
    // [GameCSS] cdcommon_font.css:6-45 text-shadow: 2px 2px 1px #181818 文字柔边阴影画刷
    // [GameCSS] cdcommon_font.css:6-45 text-shadow: 2px 2px 1px #181818 text shadow soft brush
    dc->CreateSolidColorBrush(D2D1::ColorF(24.0f / 255.0f, 24.0f / 255.0f, 24.0f / 255.0f, 0.145f), &m_shadowSoftBrush);
    // [GameCSS] keyguide.css:27 #00000066 描边黑画刷 40%
    // [GameCSS] keyguide.css:27 #00000066 stroke black brush at 40% alpha
    dc->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.45f), &m_strokeBrush);
    // [GameCSS] settingsview.css:55 #acacac 次级文本灰画刷
    // [GameCSS] settingsview.css:55 #acacac secondary text gray brush
    dc->CreateSolidColorBrush(D2D1::ColorF(172.0f / 255.0f, 172.0f / 255.0f, 172.0f / 255.0f, 1.0f), &m_textDimBrush);
    // [GameCSS] selection.css:23 #9e9e9e 圆点灰画刷
    // [GameCSS] selection.css:23 #9e9e9e dot gray brush
    dc->CreateSolidColorBrush(D2D1::ColorF(158.0f / 255.0f, 158.0f / 255.0f, 158.0f / 255.0f, 1.0f), &m_dotGrayBrush);
    // [GameCSS] settingsview.css:44 + 实机截图禁用行文字对比度（清晰可读的柔和暗灰，不至于过暗）
    // [GameCSS] settingsview.css:44 + live screenshot disabled-row text contrast (legible muted gray)
    dc->CreateSolidColorBrush(D2D1::ColorF(112.0f / 255.0f, 110.0f / 255.0f, 108.0f / 255.0f, 1.0f), &m_disabledBrush);
    // [GameCSS] settingsview.css:57 #171717 (0.96 深度遮蔽底层游戏界面与暂停菜单) 背景遮罩画刷
    // [GameCSS] settingsview.css:57 #171717 (0.96 alpha deeply dims underlying game UI and pause menu) backdrop overlay brush
    dc->CreateSolidColorBrush(D2D1::ColorF(23.0f / 255.0f, 23.0f / 255.0f, 23.0f / 255.0f, 0.96f), &m_backdropBrush);
    // [GameCSS] settingsview.css:63 #252423 插槽背景画刷
    // [GameCSS] settingsview.css:63 #252423 slot background brush
    dc->CreateSolidColorBrush(D2D1::ColorF(37.0f / 255.0f, 36.0f / 255.0f, 35.0f / 255.0f, 0.65f), &m_slotBgBrush);
    // [GameCSS] settingsview.css:74 #1c1b1a 轨道背景画刷
    // [GameCSS] settingsview.css:74 #1c1b1a track background brush
    dc->CreateSolidColorBrush(D2D1::ColorF(26.0f / 255.0f, 25.0f / 255.0f, 24.0f / 255.0f, 0.88f), &m_trackBgBrush);
    // [GameCSS] cdcommon.css:46 #f6f0f0 装饰线画刷 24%
    // [GameCSS] cdcommon.css:46 #f6f0f0 deco line brush at 24% alpha
    dc->CreateSolidColorBrush(D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.24f), &m_decoLineBrush);
    // [GameCSS] cdcommon.css vscroll-track 滚动条轨道画刷
    // [GameCSS] cdcommon.css vscroll-track scrollbar track brush
    dc->CreateSolidColorBrush(D2D1::ColorF(229.0f / 255.0f, 210.0f / 255.0f, 201.0f / 255.0f, 0.20f), &m_scrollTrackBrush);
    // [GameCSS] gauge.css:26 #6c6c6c 量规边框画刷
    // [GameCSS] gauge.css:26 #6c6c6c gauge border brush
    dc->CreateSolidColorBrush(D2D1::ColorF(108.0f / 255.0f, 108.0f / 255.0f, 108.0f / 255.0f, 1.0f), &m_gaugeBorderBrush);
    // [GameCSS] gauge.css:32 #f3f0e1 量规填充画刷
    // [GameCSS] gauge.css:32 #f3f0e1 gauge fill brush
    dc->CreateSolidColorBrush(D2D1::ColorF(243.0f / 255.0f, 240.0f / 255.0f, 225.0f / 255.0f, 1.0f), &m_gaugeFillBrush);
    // [GameCSS] gauge.css:18 #101010 量规槽底画刷
    // [GameCSS] gauge.css:18 #101010 gauge trough background brush
    dc->CreateSolidColorBrush(D2D1::ColorF(16.0f / 255.0f, 16.0f / 255.0f, 16.0f / 255.0f, 1.0f), &m_gaugeBackBrush);
    // [GameCSS] cdcommon.css:140 #353535 编辑框背景画刷
    // [GameCSS] cdcommon.css:140 #353535 edit box background brush
    dc->CreateSolidColorBrush(D2D1::ColorF(53.0f / 255.0f, 53.0f / 255.0f, 53.0f / 255.0f, 1.0f), &m_editBgBrush);
    // [GameCSS] cdcommon.css:142 #535353 编辑框边框画刷
    // [GameCSS] cdcommon.css:142 #535353 edit box border brush
    dc->CreateSolidColorBrush(D2D1::ColorF(83.0f / 255.0f, 83.0f / 255.0f, 83.0f / 255.0f, 1.0f), &m_editBorderBrush);
    // [GameCSS] cdcommon.css:144 #c8c8c8 编辑框文字画刷
    // [GameCSS] cdcommon.css:144 #c8c8c8 edit box text brush
    dc->CreateSolidColorBrush(D2D1::ColorF(200.0f / 255.0f, 200.0f / 255.0f, 200.0f / 255.0f, 1.0f), &m_editTextBrush);
    // 选区高亮画刷
    // Selection highlight brush
    dc->CreateSolidColorBrush(D2D1::ColorF(241.0f / 255.0f, 148.0f / 255.0f, 8.0f / 255.0f, 0.35f), &m_editSelBrush);
    // [GameCSS] cdcommon.css:160 #f19408 橙色强调画刷
    // [GameCSS] cdcommon.css:160 #f19408 orange accent brush
    dc->CreateSolidColorBrush(D2D1::ColorF(241.0f / 255.0f, 148.0f / 255.0f, 8.0f / 255.0f, 1.0f), &m_orangeBrush);
    // [GameCSS] settingsview.css:57 #171717 只读遮罩画刷 65%
    // [GameCSS] settingsview.css:57 #171717 read-only dim overlay brush at 65% alpha
    dc->CreateSolidColorBrush(D2D1::ColorF(23.0f / 255.0f, 23.0f / 255.0f, 23.0f / 255.0f, 0.65f), &m_dimOverlayBrush);
    // 取色板复用画刷
    // Color swatch reusable brush
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), &m_swatchBrush);
    // 聚焦边框暗金颗粒画刷
    // Focused border dark-gold grain brush
    dc->CreateSolidColorBrush(D2D1::ColorF(88.0f / 255.0f, 62.0f / 255.0f, 28.0f / 255.0f, 0.85f), &m_borderDarkBrush);
    // 聚焦边框亮金高光颗粒画刷
    // Focused border bright-gold highlight grain brush
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 248.0f / 255.0f, 214.0f / 255.0f, 0.65f), &m_borderBrightBrush);
    // [GameCSS] itemlist.css:37 #eed6a6 聚焦墨色画刷
    // [GameCSS] itemlist.css:37 #eed6a6 focus ink brush
    dc->CreateSolidColorBrush(D2D1::ColorF(238.0f / 255.0f, 214.0f / 255.0f, 166.0f / 255.0f, 1.0f), &m_focusInkBrush);
    // [GameCSS] itemlist.css:40 #f1e9da 悬停斜纹淡化着色画刷
    // [GameCSS] itemlist.css:40 #f1e9da hover diagonal tint brush
    dc->CreateSolidColorBrush(D2D1::ColorF(241.0f / 255.0f, 233.0f / 255.0f, 218.0f / 255.0f, 1.0f), &m_hoverDiagTintBrush);
    // 分页点外框纯黑画刷
    // Page dot outline pure black brush
    dc->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 1.0f), &m_pureBlackBrush);
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), &m_lineBrush);

    // [GameCSS] templatecommon.css:581 + gamecommon.css:1298 preset-horizontal-keyguide-bg：
    // 顶部平滑 4 次方指数衰减（_linearGradientMaskFalloff: 4.0）的底部渐隐带（零逐帧分配）
    // [GameCSS] templatecommon.css:581 + gamecommon.css:1298 preset-horizontal-keyguide-bg:
    // Bottom fade band with 4th-power exponential falloff (_linearGradientMaskFalloff: 4.0, zero per-frame allocation)
    {
        const D2D1_GRADIENT_STOP stops[5] = {
            { 0.00f, D2D1::ColorF(20.0f / 255.0f, 21.0f / 255.0f, 22.0f / 255.0f, 0.00f) },
            { 0.35f, D2D1::ColorF(20.0f / 255.0f, 21.0f / 255.0f, 22.0f / 255.0f, 0.05f) },
            { 0.62f, D2D1::ColorF(20.0f / 255.0f, 21.0f / 255.0f, 22.0f / 255.0f, 0.20f) },
            { 0.82f, D2D1::ColorF(20.0f / 255.0f, 21.0f / 255.0f, 22.0f / 255.0f, 0.50f) },
            { 1.00f, D2D1::ColorF(20.0f / 255.0f, 21.0f / 255.0f, 22.0f / 255.0f, 0.86f) }
        };
        ID2D1GradientStopCollection* col = nullptr;
        if (SUCCEEDED(dc->CreateGradientStopCollection(stops, 5, &col)) && col) {
            dc->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(0.0f, 0.0f), D2D1::Point2F(0.0f, 260.0f)),
                col, &m_bottomFadeBrush);
            col->Release();
        }
    }

    // [GameCSS] templatecommon.css:2856 .modal-message-bg + gamecommon.css:1690 preset-modal-message-bg：
    // 6 断点平滑 S 曲线横向边缘渐隐渐变画刷（复刻 _rectangleMask_2_Falloff，零逐帧分配）
    // [GameCSS] templatecommon.css:2856 .modal-message-bg + gamecommon.css:1690 preset-modal-message-bg:
    // 6-stop smooth S-curve horizontal edge-fade gradient brush (matches _rectangleMask_2_Falloff, zero per-frame allocation)
    {
        const D2D1_GRADIENT_STOP stops[6] = {
            { 0.00f, D2D1::ColorF(0x16 / 255.0f, 0x17 / 255.0f, 0x18 / 255.0f, 0.00f) },
            { 0.07f, D2D1::ColorF(0x17 / 255.0f, 0x18 / 255.0f, 0x1a / 255.0f, 0.42f) },
            { 0.16f, D2D1::ColorF(0x18 / 255.0f, 0x19 / 255.0f, 0x1b / 255.0f, 0.93f) },
            { 0.84f, D2D1::ColorF(0x18 / 255.0f, 0x19 / 255.0f, 0x1b / 255.0f, 0.93f) },
            { 0.93f, D2D1::ColorF(0x17 / 255.0f, 0x18 / 255.0f, 0x1a / 255.0f, 0.42f) },
            { 1.00f, D2D1::ColorF(0x16 / 255.0f, 0x17 / 255.0f, 0x18 / 255.0f, 0.00f) }
        };
        ID2D1GradientStopCollection* col = nullptr;
        if (SUCCEEDED(dc->CreateGradientStopCollection(stops, 6, &col)) && col) {
            dc->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(0.0f, 0.0f), D2D1::Point2F(1100.0f, 0.0f)),
                col, &m_modalRibbonBrush);
            col->Release();
        }
    }

    // 对齐 SettingsView.css .setting-slider-list-back-color-wrap：start-point: 100px (1.0) -> width: 600px (0.30)
    // Match SettingsView.css .setting-slider-list-back-color-wrap: start-point 100px (alpha 1.0) -> width 600px (alpha 0.30)
    {
        // 白色 1.0 -> 0.30 的行内斜纹遮罩断点
        // White alpha 1.0 -> 0.30 stops for the in-row diagonal mask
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

    // [GameCSS] itemlist.css:37 .list-item-focus-bg.color-long-bg + 实机截图像素实测：
    // 左侧 RGB(115,103,83) 平滑渐隐至右侧 RGB(65,59,50)，精准还原暖金聚焦行底光
    // [GameCSS] itemlist.css:37 .list-item-focus-bg.color-long-bg + live screenshot pixel match:
    // Smooth warm-gold wash fading from RGB(115,103,83) on the left to RGB(65,59,50) on the right
    {
        // 暖金聚焦遮罩断点：0.52 -> 0.14（对齐 itemlist.css:37 .color-long-bg start:0.5 -> end:0.1）
        // Warm-gold focus mask stops: alpha 0.52 -> 0.14 (aligned with itemlist.css:37 .color-long-bg start:0.5 -> end:0.1)
        D2D1_GRADIENT_STOP stops[2] = {
            { 0.0f, D2D1::ColorF(238.0f / 255.0f, 214.0f / 255.0f, 166.0f / 255.0f, 0.52f) },
            { 1.0f, D2D1::ColorF(238.0f / 255.0f, 214.0f / 255.0f, 166.0f / 255.0f, 0.14f) }
        };
        ID2D1GradientStopCollection* col = nullptr;
        if (SUCCEEDED(dc->CreateGradientStopCollection(stops, 2, &col)) && col) {
            dc->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(D2D1::Point2F(Layout::kListLeft + 1.0f, 0.0f),
                                                    D2D1::Point2F(Layout::kListLeft + 636.0f, 0.0f)),
                col, &m_focusInkMaskBrush);
            col->Release();
        }
    }
}

// 按起止 Y 动态调整底部渐变画刷的起止点
// Dynamically adjust the bottom fade brush's start and end points
ID2D1LinearGradientBrush* UiTheme::BottomFadeBrush(float startY, float bottomY) const noexcept {
    if (m_bottomFadeBrush) {
        m_bottomFadeBrush->SetStartPoint(D2D1::Point2F(0.0f, startY));
        m_bottomFadeBrush->SetEndPoint(D2D1::Point2F(0.0f, bottomY));
    }
    return m_bottomFadeBrush;
}

// 按底边 Y 动态调整底部渐变画刷的起止点（260px 指数衰减暗化带）
// Re-align the bottom fade brush's start/end points to bottomY (260px exponential darkening band)
ID2D1LinearGradientBrush* UiTheme::BottomFadeBrush(float bottomY) const noexcept {
    return BottomFadeBrush(bottomY - 260.0f, bottomY);
}

// 按左右 X 动态调整模态横带左右渐隐渐变画刷（零逐帧 COM 分配）
// Dynamically re-align the modal wide-ribbon horizontal edge-fade brush to left/right X (zero per-frame COM allocation)
ID2D1LinearGradientBrush* UiTheme::ModalRibbonBrush(float left, float right) const noexcept {
    if (m_modalRibbonBrush) {
        m_modalRibbonBrush->SetStartPoint(D2D1::Point2F(left, 0.0f));
        m_modalRibbonBrush->SetEndPoint(D2D1::Point2F(right, 0.0f));
    }
    return m_modalRibbonBrush;
}

// 按语言解析字体并创建全部 DWrite 文本格式
// Resolve the font for the language and create all DWrite text formats
void UiTheme::CreateTextFormats(IDWriteFactory* dwriteFactory, const std::string& langCode) {
    ReleaseTextFormats();
    if (!dwriteFactory) return;

    const std::wstring family = FontLoader::Instance().ResolveFontFamilyForLanguage(langCode);
    IDWriteFontCollection* fontCol = FontLoader::Instance().GetFontCollection();
    m_currentFontFamily = family;
    m_lastFontCollection = fontCol;
    m_lastLangCode = langCode;

    // 自定义字体族在游戏字体集中存在时使用该字体集
    // Use the game font collection when the custom family exists in it
    const wchar_t* fontName = m_currentFontFamily.c_str();
    IDWriteFontCollection* useCol = nullptr;
    if (fontCol) {
        UINT32 idx = 0;
        BOOL exists = FALSE;
        if (SUCCEEDED(fontCol->FindFamilyName(fontName, &idx, &exists)) && exists) {
            useCol = fontCol;
        }
    }

    // 有游戏字体时用常规字重；缺失则用粗体/半粗体补偿辨识度
    // Normal weight with the game font; bold/semi-bold to compensate when it is missing
    const DWRITE_FONT_WEIGHT titleW = useCol ? DWRITE_FONT_WEIGHT_NORMAL : DWRITE_FONT_WEIGHT_BOLD;
    const DWRITE_FONT_WEIGHT semiW  = useCol ? DWRITE_FONT_WEIGHT_NORMAL : DWRITE_FONT_WEIGHT_SEMI_BOLD;

    // 严格对齐 CdCommon_Font.css 字号体系：24 / 21 / 19 / 18 / 17 / 15
    // Strictly follow the CdCommon_Font.css size scale: 24 / 21 / 19 / 18 / 17 / 15
    // Tabbar.thtml #QuickSlotHeaderText 使用 font-text-sub-white (18px)
    // Tabbar.thtml #QuickSlotHeaderText uses font-text-sub-white (18px)
    dwriteFactory->CreateTextFormat(fontName, useCol, semiW,  DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 18.0f, L"", &m_formatTab);
    dwriteFactory->CreateTextFormat(fontName, useCol, titleW, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 24.0f, L"", &m_formatSection);
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 19.0f, L"", &m_formatItem);
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 19.0f, L"", &m_formatValue);
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 19.0f, L"", &m_formatValueLeft);
    dwriteFactory->CreateTextFormat(fontName, useCol, titleW, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 24.0f, L"", &m_formatDescTitle);
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 17.0f, L"", &m_formatDescBody);
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 15.0f, L"", &m_formatSmall);
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 15.0f, L"", &m_formatVersion);
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 18.0f, L"", &m_formatKeyguide); // keyguide.thtml:65 font-text-sub-white (18px) 快捷键栏字号
    // keyguide.thtml:65 font-text-sub-white (18px) keyguide bar font size
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 15.0f, L"", &m_formatEdit);
    // [GameCSS] cdcommon_font.css:34 .font-text-caption-white (17px #f6f0f0)，多行文本与详情正文采用统一的 17px 字号与 26px 行距规范
    // [GameCSS] cdcommon_font.css:34 .font-text-caption-white (17px #f6f0f0): multiline text and description body share unified 17px font size and 26px line spacing
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 17.0f, L"", &m_formatEditMultiline);

    // 按各文本用途设置对齐与换行：页签/值居中，标题/正文左对齐，长文本允许换行
    // Set alignment and wrapping per text role: tabs/values centered, titles/body leading, long text wraps
    if (m_formatTab)           { m_formatTab->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER); m_formatTab->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); m_formatTab->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP); }
    if (m_formatSection)       { m_formatSection->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING); m_formatSection->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); }
    if (m_formatItem)          { m_formatItem->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING); m_formatItem->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); m_formatItem->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP); }
    if (m_formatValue)         { m_formatValue->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER); m_formatValue->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); m_formatValue->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP); }
    if (m_formatValueLeft)     { m_formatValueLeft->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING); m_formatValueLeft->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); m_formatValueLeft->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP); }
    if (m_formatDescTitle)     { m_formatDescTitle->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING); m_formatDescTitle->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR); m_formatDescTitle->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP); }
    if (m_formatDescBody)      {
        m_formatDescBody->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        m_formatDescBody->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        m_formatDescBody->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        // 设置与游戏详情正文一致的统一行距规范（26px 行高、20px 基线）
        // Set uniform line spacing consistent with game description body (26px line height, 20px baseline)
        m_formatDescBody->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, 26.0f, 20.0f);
    }
    if (m_formatSmall)         { m_formatSmall->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING); m_formatSmall->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); }
    if (m_formatVersion)       { m_formatVersion->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING); m_formatVersion->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); }
    if (m_formatKeyguide)      { m_formatKeyguide->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING); m_formatKeyguide->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); m_formatKeyguide->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP); }
    if (m_formatEdit)          { m_formatEdit->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING); m_formatEdit->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); m_formatEdit->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP); }
    if (m_formatEditMultiline) {
        m_formatEditMultiline->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        m_formatEditMultiline->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        m_formatEditMultiline->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        // 多行文本输入采用与详情正文完全相同的行距规范（26px 行高、20px 基线）
        // Multiline text edit uses identical line spacing as description body (26px line height, 20px baseline)
        m_formatEditMultiline->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, 26.0f, 20.0f);
    }
}

// 确保渲染资源就绪：渲染目标变化时重建画刷，语言/字体变化时重建文本格式
// Ensure render resources are ready: recreate brushes when the render target changes, text formats when language/font changes
void UiTheme::EnsureResources(ID2D1RenderTarget* dc, IDWriteFactory* dwriteFactory,
                              HMODULE selfModule, const std::string& langCode) {
    if (!dc || !dwriteFactory) return;
    m_dwriteFactory = dwriteFactory;

    // 严格对齐 CrimsonDesert.exe 字形栅格化实证（0x1442a053d: FT_Load_Glyph(..., 0x8006 = FT_LOAD_NO_HINTING | FT_LOAD_NO_AUTOHINT | FT_LOAD_RENDER)）：
    // Strictly matches CrimsonDesert.exe glyph rasterization evidence (0x1442a053d: FT_Load_Glyph(..., 0x8006 = FT_LOAD_NO_HINTING | FT_LOAD_NO_AUTOHINT | FT_LOAD_RENDER)):
    // 使用无微调纯轮廓抗锯齿（DWRITE_RENDERING_MODE_OUTLINE, enhancedContrast=0.0, clearTypeLevel=0.0），
    // Use hinting-free outline antialiasing (DWRITE_RENDERING_MODE_OUTLINE, enhancedContrast=0.0, clearTypeLevel=0.0),
    // 消除 ClearType/网格对齐带来的笔画粗细跳变与锯齿，1:1 贴近游戏 FreeType 无微调灰阶覆盖率。
    // eliminating ClearType/grid-fitting stroke-width jumps and jaggies, 1:1 matching the game FreeType no-hinting grayscale coverage.
    if (!m_textRenderingParams) {
        dwriteFactory->CreateCustomRenderingParams(
            1.8f, 0.0f, 0.0f, DWRITE_PIXEL_GEOMETRY_FLAT,
            DWRITE_RENDERING_MODE_OUTLINE,
            &m_textRenderingParams);
    }

    // 首次创建或渲染目标变化时：重建画刷并配置抗锯齿
    // On first use or render-target change: recreate brushes and configure antialiasing
    if (m_dc != dc || !m_goldBrush) {
        m_dc = dc;
        // 图元逐图元抗锯齿 + 灰阶文本抗锯齿（不用 ClearType 子像素）
        // Per-primitive AA + grayscale text AA (no ClearType subpixel)
        dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        if (m_textRenderingParams) {
            dc->SetTextRenderingParams(m_textRenderingParams);
        }
        // 加载覆盖层图集等资源
        // Load overlay atlases and other resources
        OverlayAssets::Instance().LoadResources(dc, selfModule);
        CreateBrushes(dc);
    }

    const std::wstring family = FontLoader::Instance().ResolveFontFamilyForLanguage(langCode);
    IDWriteFontCollection* fontCol = FontLoader::Instance().GetFontCollection();
    // 语言、字体族、字体集变化或文本格式缺失时重建
    // Rebuild text formats when language, font family, or collection changes, or formats are missing
    if (m_lastLangCode != langCode || m_currentFontFamily != family || m_lastFontCollection != fontCol || !m_formatItem) {
        CreateTextFormats(dwriteFactory, langCode);
    }
}

// 带 2px 偏移阴影绘制文字（复刻游戏 CSS text-shadow，单次投影避免软件渲染卡顿）
// Draw text with a 2px-offset shadow (mirrors the game's CSS text-shadow; a single pass avoids software-render stutter)
void UiTheme::DrawTextShadowed(ID2D1RenderTarget* dc, const std::wstring& text,
                               IDWriteTextFormat* fmt, const D2D1_RECT_F& rect, ID2D1Brush* fg) const {
    if (!dc || !fmt || !fg || text.empty()) return;
    const auto len = static_cast<UINT32>(text.size());
    // 复刻 CdCommon_Font.css：text-shadow: 2px 2px 1px #181818（单次投影 + 主文字，避免软件目标每字 6 次 DrawText 卡顿）
    // Mirrors CdCommon_Font.css text-shadow: 2px 2px 1px #181818 (single shadow pass + main text, avoiding 6 DrawText calls per glyph on software targets)
    if (m_shadowBrush) {
        dc->DrawText(text.c_str(), len, fmt,
                     D2D1::RectF(rect.left + 2.0f, rect.top + 2.0f, rect.right + 2.0f, rect.bottom + 2.0f),
                     m_shadowBrush);
    }
    dc->DrawText(text.c_str(), len, fmt, rect, fg);
}

// [GameCSS] keyguide.css:27 text-stroke-width: 1; text-stroke-color: #00000066 + text-shadow: 2px 2px 1px #181818
// 仅用于底部按键提示等少量标签，绘制 4 向 1px 柔和暗描边与 2px 阴影，对齐游戏 UIRenderer2 文字描边表现
// [GameCSS] keyguide.css:27 text-stroke-width: 1; text-stroke-color: #00000066 + text-shadow: 2px 2px 1px #181818
// Used on the handful of bottom keyguide labels: draws a crisp 4-way 1px dark stroke + drop shadow matching UIRenderer2
void UiTheme::DrawTextStroked(ID2D1RenderTarget* dc, const std::wstring& text,
                              IDWriteTextFormat* fmt, const D2D1_RECT_F& rect,
                              ID2D1Brush* fg, bool shadow3) const {
    if (!dc || !fmt || !fg || text.empty()) return;
    const auto len = static_cast<UINT32>(text.size());
    if (m_strokeBrush) {
        static constexpr float kDirs[4][2] = { { -1.0f, 0.0f }, { 1.0f, 0.0f }, { 0.0f, -1.0f }, { 0.0f, 1.0f } };
        for (const auto& d : kDirs) {
            dc->DrawText(text.c_str(), len, fmt,
                         D2D1::RectF(rect.left + d[0], rect.top + d[1], rect.right + d[0], rect.bottom + d[1]),
                         m_strokeBrush);
        }
    }
    if (m_shadowBrush) {
        const float off = shadow3 ? 2.0f : 1.0f;
        dc->DrawText(text.c_str(), len, fmt,
                     D2D1::RectF(rect.left + off, rect.top + off, rect.right + off, rect.bottom + off),
                     m_shadowBrush);
    }
    dc->DrawText(text.c_str(), len, fmt, rect, fg);
}

// 用 DWrite 布局测量文本宽度；创建布局失败时按每字符 16px 估算
// Measure text width with a DWrite layout; fall back to 16px per character when layout creation fails
float UiTheme::MeasureTextWidth(const std::wstring& text, IDWriteTextFormat* fmt, float maxWidth) const {
    if (!m_dwriteFactory || !fmt || text.empty()) return 0.0f;
    IDWriteTextLayout* layout = nullptr;
    if (FAILED(m_dwriteFactory->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), fmt, maxWidth, 64.0f, &layout)) || !layout)
        // 回退估算：16px/字符
        // Fallback estimate: 16px per character
        return static_cast<float>(text.size()) * 16.0f;
    DWRITE_TEXT_METRICS metrics{};
    layout->GetMetrics(&metrics);
    layout->Release();
    return metrics.widthIncludingTrailingWhitespace;
}

// 画水平平滑渐隐线：两端各 24% 宽度分 8 步平滑衰减至透明，消除硬台阶断节，复刻 CSS mask-gradient
// Draw a smooth horizontal fade line: each 24% end tapers smoothly to transparent in 8 steps, eliminating hard step seams and matching CSS mask-gradient
void UiTheme::DrawHorizontalFadeLine(ID2D1RenderTarget* dc, float x, float y, float width,
                                     float height, const D2D1_COLOR_F& centerColor) const {
    if (!dc || !m_lineBrush || width <= 1.0f || height <= 0.0f) return;
    const float sx = std::floor(x);
    const float sy = std::floor(y);
    const float edgeW = std::floor(width * 0.24f);
    constexpr int kSteps = 8;
    if (edgeW >= static_cast<float>(kSteps)) {
        const float stepW = edgeW / static_cast<float>(kSteps);
        for (int i = 0; i < kSteps; ++i) {
            const float t = (static_cast<float>(i) + 0.5f) / static_cast<float>(kSteps);
            D2D1_COLOR_F c = centerColor;
            c.a *= t * t;
            m_lineBrush->SetColor(c);
            const float lx0 = sx + static_cast<float>(i) * stepW;
            const float lx1 = sx + static_cast<float>(i + 1) * stepW;
            dc->FillRectangle(D2D1::RectF(lx0, sy, lx1, sy + height), m_lineBrush);
            const float rx0 = sx + width - static_cast<float>(i + 1) * stepW;
            const float rx1 = sx + width - static_cast<float>(i) * stepW;
            dc->FillRectangle(D2D1::RectF(rx0, sy, rx1, sy + height), m_lineBrush);
        }
        m_lineBrush->SetColor(centerColor);
        dc->FillRectangle(D2D1::RectF(sx + edgeW, sy, sx + width - edgeW, sy + height), m_lineBrush);
    } else {
        m_lineBrush->SetColor(centerColor);
        dc->FillRectangle(D2D1::RectF(sx, sy, sx + width, sy + height), m_lineBrush);
    }
}

// 画竖直平滑渐隐线：前 60% 保持原色，底部 40% 分 8 步平滑衰减至透明
// Draw a smooth vertical fade line: top 60% keeps the base color, bottom 40% tapers smoothly to transparent in 8 steps
void UiTheme::DrawVerticalFadeLine(ID2D1RenderTarget* dc, float x, float y, float width,
                                   float height, const D2D1_COLOR_F& topColor) const {
    if (!dc || !m_lineBrush || height <= 1.0f || width <= 0.0f) return;
    const float sx = std::floor(x);
    const float sy = std::floor(y);
    const float solidH = std::floor(height * 0.60f);
    m_lineBrush->SetColor(topColor);
    dc->FillRectangle(D2D1::RectF(sx, sy, sx + width, sy + solidH), m_lineBrush);
    const float tailH = height - solidH;
    constexpr int kSteps = 8;
    if (tailH >= static_cast<float>(kSteps)) {
        const float stepH = tailH / static_cast<float>(kSteps);
        for (int i = 0; i < kSteps; ++i) {
            const float t = 1.0f - (static_cast<float>(i) + 0.5f) / static_cast<float>(kSteps);
            D2D1_COLOR_F c = topColor;
            c.a *= t * t;
            m_lineBrush->SetColor(c);
            const float y0 = sy + solidH + static_cast<float>(i) * stepH;
            const float y1 = sy + solidH + static_cast<float>(i + 1) * stepH;
            dc->FillRectangle(D2D1::RectF(sx, y0, sx + width, y1), m_lineBrush);
        }
    }
}

// 绘制水平点状渐隐装饰线（对齐 cdcommon.css:54 .common-decoline-dot-circle，直接调节白刷透明度零分配）
// Draw a horizontal dotted fade rule (aligned with cdcommon.css:54 .common-decoline-dot-circle, modulates cached white brush opacity with zero allocation)
void UiTheme::DrawHorizontalDottedRule(ID2D1RenderTarget* dc, float centerX, float y,
                                       float width, float baseAlpha) const {
    if (!dc || !m_whiteBrush || width <= 4.0f || baseAlpha <= 0.0f) return;
    const float halfW = width * 0.5f;
    const float fadeSpan = std::min(halfW * 0.45f, 220.0f);
    const float sy = std::floor(y);
    const float prevOp = m_whiteBrush->GetOpacity();
    constexpr float kStep = 6.0f;
    for (float dx = -halfW; dx <= halfW; dx += kStep) {
        const float distFromEdge = halfW - std::fabs(dx);
        const float edgeT = (fadeSpan > 1.0f) ? std::clamp(distFromEdge / fadeSpan, 0.0f, 1.0f) : 1.0f;
        const float a = baseAlpha * edgeT;
        if (a < 0.01f) continue;
        m_whiteBrush->SetOpacity(a);
        const float px = std::floor(centerX + dx);
        dc->FillRectangle(D2D1::RectF(px, sy, px + 2.0f, sy + 2.0f), m_whiteBrush);
    }
    m_whiteBrush->SetOpacity(prevOp);
}

} // namespace cmm::ui
