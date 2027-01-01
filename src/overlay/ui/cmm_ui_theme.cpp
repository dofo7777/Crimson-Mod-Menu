// 覆盖层 UI 主题：gfx::Brush 与 gfx::TextFormat 的创建/释放、游戏原版配色（溯源见 GameCSS 注释）、
// 字体与抗锯齿设置、阴影文字与渐隐线绘制
// Overlay UI theme: creation/release of gfx brushes and gfx text formats, game-original palette (traced in
// GameCSS comments), font & antialiasing setup, shadowed text and fade-line drawing
#include "cmm_ui_theme.h"
#include "../cmm_font_loader.h"
#include "../cmm_font_stack.h"
#include "../cmm_overlay_assets.h"
#include "../../core/cmm_com_release.h"
#include "../../core/cmm_config.h"

#include <algorithm>
#include "rendering/cmm_gfx.h"
#ifdef CMM_UNIT_TESTS
#include <chrono>
#endif

namespace cmm::ui {

using gfx::BrushHolder;
using gfx::TextFormatHolder;
using gfx::TextLayoutHolder;
// [GameCSS] cdcommon_font.css:6-45 text-shadow 与 templatecommon.css:366 text-stroke；仅缓存装饰覆盖率，正文保留原绘制路径。
// [GameCSS] cdcommon_font.css:6-45 text-shadow and templatecommon.css:366 text-stroke; cache decorative coverage while preserving the foreground draw path.
// [GameCSS] cdcommon_font.css:6-45 的阴影与 templatecommon.css:366 的描边由绘制目标按字形覆盖率生成，
// 主题不再维护离屏遮罩缓存与 SSE 滤波。
// [GameCSS] cdcommon_font.css:6-45 shadows and templatecommon.css:366 strokes are produced by the drawing
// target from glyph coverage, so the theme keeps no off-screen mask cache or SSE filter.
;

// 字体、语言或目标改变时释放设备相关缓存，避免旧字形或跨目标位图复用。
// Release device-dependent caches on font, language, or target changes to avoid stale glyphs and cross-target bitmaps.


// [GameCSS] cdcommon_font.css:6 .font-title-main 与同文件正文类：偏移 2px，模糊采样间距 1px，颜色 #181818。
// [GameCSS] cdcommon_font.css:6 .font-title-main and body classes in the same file: 2px offset, 1px blur sampling distance, color #181818.
// [GameDXIL] font.dxil.txt:1570-1632 的阴影核为中心 1/4、边 1/8、角 1/16；只在缓存未命中时过滤覆盖率。
// [GameDXIL] font.dxil.txt:1570-1632 weights shadow samples by 1/4 at center, 1/8 on axes, and 1/16 at corners; filter coverage only on cache misses.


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
    SafeRelease(&m_strokeBrush);
    SafeRelease(&m_textDimBrush);
    SafeRelease(&m_dotGrayBrush);
    SafeRelease(&m_disabledBrush);
    SafeRelease(&m_backdropBrush);
    SafeRelease(&m_slotBgBrush);
    SafeRelease(&m_trackBgBrush);
    SafeRelease(&m_decoLineBrush);
    SafeRelease(&m_sliceFocusBrush);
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
}

// 释放全部文本格式
// Release all text formats
void UiTheme::ReleaseTextFormats() {
    {
        std::lock_guard<std::mutex> lock(m_valueFormatMutex);
        if (m_threadSafeValueLeft) {
            m_threadSafeValueLeft->Release();
            m_threadSafeValueLeft = nullptr;
        }
    }
    const auto release = [](gfx::TextFormat*& format) {
        if (format) {
            format->Release();
            format = nullptr;
        }
    };
    release(m_formatTab);
    release(m_formatSection);
    release(m_formatItem);
    release(m_formatValue);
    release(m_formatValueLeft);
    release(m_formatTable);
    release(m_formatDescTitle);
    release(m_formatDescBody);
    release(m_formatToastShort);
    release(m_formatToastPanel);
    release(m_formatToastTitle);
    release(m_formatToastEventTitle);
    release(m_formatToastEventBody);
    release(m_formatChartCaption);
    release(m_formatSmall);
    release(m_formatVersion);
    release(m_formatKnowledgeBody);
    release(m_formatKeyguide);
    release(m_formatInteractionKeyguide);
    release(m_formatModalTitle);
    release(m_formatModalBody);
    release(m_formatEdit);
    release(m_formatEditMultiline);
}


// 释放主题持有的全部画刷与文本样式资源并复位缓存状态
// Release every brush and text-format resource held by the theme and reset cached state
void UiTheme::Release() {
    {
        std::lock_guard<std::mutex> lock(m_valueFormatMutex);
        if (m_threadSafeValueLeft) {
            m_threadSafeValueLeft->Release();
            m_threadSafeValueLeft = nullptr;
        }
    }
    ClearLayoutCache();
    ReleaseBrushes();
    ReleaseTextFormats();
    m_dc = nullptr;
    m_lastLangCode.clear();
    m_fontRevision = 0;
}


// [GameCSS] cdcommon_font.css:10 .font-text-main：预览沿用 24px 白色正文和 2px 2px 1px #181818 阴影。
// [GameCSS] cdcommon_font.css:10 .font-text-main: previews retain 24px white text and the 2px 2px 1px #181818 shadow.
bool UiTheme::DrawIsolatedPreviewText(gfx::Surface* dc, gfx::TextFormat* format,
                                      const std::wstring& text, const gfx::Rect& bounds) {
    if (!dc || !format) return false;
    gfx::BrushHolder white;
    {
        gfx::Brush* raw = nullptr;
        if (!dc->CreateSolidColorBrush(gfx::MakeColor(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 1.0f), &raw))
            return false;
        white.reset(raw);
    }
    // [GameCSS] cdcommon_font.css:10 .font-text-main：预览沿用 24px 白色正文与 2px 2px 1px #181818 阴影。
    // [GameCSS] cdcommon_font.css:10 .font-text-main: previews keep the 24px white body and 2px 2px 1px #181818 shadow.
    // 预览使用独立排版，不进入渲染线程的共享缓存。
    // The preview lays out privately and does not enter the render thread's shared cache.
    gfx::Surface scratch;
    TextLayoutHolder layout(scratch.CreateTextLayout(text, format, bounds.Width(), bounds.Height()));
    if (!layout) return false;
    dc->DrawTextLayout({bounds.left, bounds.top}, layout.get(), white.get(), 1);
    return true;
}


// 按游戏原版 CSS 配色创建全部纯色画刷与 3 个渐变画刷
// Create all solid brushes from the game-original CSS palette plus 3 gradient brushes
void UiTheme::CreateBrushes(gfx::Surface* dc) {
    ReleaseBrushes();
    if (!dc) return;

    // [GameCSS] settingsview.css:36-44, tabbar.css:73-91, cdcommon_font.css:6-67, selection.css:23-28, gauge.css:16-17, cdcommon.css:154-183 画刷配色溯源
    // [GameCSS] settingsview.css:36-44, tabbar.css:73-91, cdcommon_font.css:6-67, selection.css:23-28, gauge.css:16-17, cdcommon.css:154-183 brush palette sources
    dc->CreateSolidColorBrush(gfx::MakeColor(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 1.0f), &m_goldBrush);         // [GameCSS] settingsview.css:36 #f9d598 金色主色
    // [GameCSS] settingsview.css:36 #f9d598 gold primary color
    dc->CreateSolidColorBrush(gfx::MakeColor(1.0f, 210.0f / 255.0f, 146.0f / 255.0f, 1.0f), &m_yellowBrush);                  // [GameCSS] tabbar.css:91, cdcommon_font.css:12 #ffd292 黄色强调
    // [GameCSS] tabbar.css:91, cdcommon_font.css:12 #ffd292 yellow accent
    dc->CreateSolidColorBrush(gfx::MakeColor(1.0f, 216.0f / 255.0f, 113.0f / 255.0f, 1.0f), &m_tabUnderlineBrush);            // [GameCSS] tabbar.css:73 #ffd871 页签下划线
    // [GameCSS] tabbar.css:73 #ffd871 tab underline
    dc->CreateSolidColorBrush(gfx::MakeColor(1.0f, 231.0f / 255.0f, 194.0f / 255.0f, 1.0f), &m_beigeBrush);                   // [GameCSS] cdcommon_font.css:11 #ffe7c2 米色
    // [GameCSS] cdcommon_font.css:11 #ffe7c2 beige
    dc->CreateSolidColorBrush(gfx::MakeColor(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.45f), &m_goldDimBrush);
    dc->CreateSolidColorBrush(gfx::MakeColor(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 0.08f), &m_focusWashBrush);
    dc->CreateSolidColorBrush(gfx::MakeColor(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 1.0f), &m_whiteBrush);        // [GameCSS] cdcommon_font.css:62 #f6f0f0 主白
    // [GameCSS] cdcommon_font.css:62 #f6f0f0 main white
    dc->CreateSolidColorBrush(gfx::MakeColor(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.70f), &m_whiteSoftBrush);   // [GameCSS] tabbar.css:85 opacity: 0.7 白色 70% 透明
    // [GameCSS] tabbar.css:85 opacity: 0.7 white at 0.7 opacity
    // [GameCSS] tabbar.css:75, cdcommon.css:157 #ffffff 纯白画刷
    // [GameCSS] tabbar.css:75, cdcommon.css:157 #ffffff pure white brush
    dc->CreateSolidColorBrush(gfx::MakeColor(1.0f, 1.0f, 1.0f, 1.0f), &m_pureWhiteBrush);
    // [GameCSS] cdcommon_font.css:6-45 text-shadow: 2px 2px 1px #181818 文字核心阴影画刷
    // [GameCSS] cdcommon_font.css:6-45 text-shadow: 2px 2px 1px #181818 text shadow core brush
    dc->CreateSolidColorBrush(gfx::MakeColor(24.0f / 255.0f, 24.0f / 255.0f, 24.0f / 255.0f, 1.0f), &m_shadowBrush);
    // 柔边阴影画刷已移除：它曾是九点模糊核上线前的四向低透明度伪模糊，核恢复后不再需要。
    // The soft shadow brush is removed: it was a four-way low-alpha fake blur from before the nine-tap kernel,
    // and is no longer needed now that the kernel is restored.
    // [GameCSS] templatecommon.css:366 .interaction-keyguide-text 的 #00000066 描边为 102/255 alpha。
    // [GameCSS] templatecommon.css:366 .interaction-keyguide-text uses a #00000066 stroke with alpha 102/255.
    dc->CreateSolidColorBrush(gfx::MakeColor(0.0f, 0.0f, 0.0f, 102.0f / 255.0f), &m_strokeBrush);
    // [GameCSS] settingsview.css:55 #acacac 次级文本灰画刷
    // [GameCSS] settingsview.css:55 #acacac secondary text gray brush
    dc->CreateSolidColorBrush(gfx::MakeColor(172.0f / 255.0f, 172.0f / 255.0f, 172.0f / 255.0f, 1.0f), &m_textDimBrush);
    // [GameCSS] selection.css:23 #9e9e9e 圆点灰画刷
    // [GameCSS] selection.css:23 #9e9e9e dot gray brush
    dc->CreateSolidColorBrush(gfx::MakeColor(158.0f / 255.0f, 158.0f / 255.0f, 158.0f / 255.0f, 1.0f), &m_dotGrayBrush);
    // [GameCSS] settingsview.css:44 + 实机截图禁用行文字对比度（清晰可读的柔和暗灰，不至于过暗）
    // [GameCSS] settingsview.css:44 + live screenshot disabled-row text contrast (legible muted gray)
    dc->CreateSolidColorBrush(gfx::MakeColor(112.0f / 255.0f, 110.0f / 255.0f, 108.0f / 255.0f, 1.0f), &m_disabledBrush);
    // [GameCSS] settingsview.css:57 #171717 (0.96 深度遮蔽底层游戏界面与暂停菜单) 背景遮罩画刷
    // [GameCSS] settingsview.css:57 #171717 (0.96 alpha deeply dims underlying game UI and pause menu) backdrop overlay brush
    dc->CreateSolidColorBrush(gfx::MakeColor(23.0f / 255.0f, 23.0f / 255.0f, 23.0f / 255.0f, 0.96f), &m_backdropBrush);
    // [GameCSS] settingsview.css:63 #252423 插槽背景画刷
    // [GameCSS] settingsview.css:63 #252423 slot background brush
    dc->CreateSolidColorBrush(gfx::MakeColor(37.0f / 255.0f, 36.0f / 255.0f, 35.0f / 255.0f, 0.65f), &m_slotBgBrush);
    // [GameCSS] settingsview.css:74 #1c1b1a 轨道背景画刷
    // [GameCSS] settingsview.css:74 #1c1b1a track background brush
    dc->CreateSolidColorBrush(gfx::MakeColor(26.0f / 255.0f, 25.0f / 255.0f, 24.0f / 255.0f, 0.88f), &m_trackBgBrush);
    // [GameCSS] cdcommon.css:46 #f6f0f0 装饰线画刷 24%
    // [GameCSS] cdcommon.css:46 #f6f0f0 deco line brush at 24% alpha
    dc->CreateSolidColorBrush(gfx::MakeColor(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 0.24f), &m_decoLineBrush);
    // [GameCSS] itemquickslotview2.css:326 #ItemSignalText.cpp-select #ffd9a8 轮盘聚焦标签画刷
    // [GameCSS] itemquickslotview2.css:326 #ItemSignalText.cpp-select #ffd9a8 brush for the focused wheel label
    dc->CreateSolidColorBrush(gfx::MakeColor(1.0f, 217.0f / 255.0f, 168.0f / 255.0f, 1.0f), &m_sliceFocusBrush);
    // [GameCSS] cdcommon.css vscroll-track 滚动条轨道画刷
    // [GameCSS] cdcommon.css vscroll-track scrollbar track brush
    dc->CreateSolidColorBrush(gfx::MakeColor(229.0f / 255.0f, 210.0f / 255.0f, 201.0f / 255.0f, 0.20f), &m_scrollTrackBrush);
    // [GameCSS] gauge.css:26 #6c6c6c 量规边框画刷
    // [GameCSS] gauge.css:26 #6c6c6c gauge border brush
    dc->CreateSolidColorBrush(gfx::MakeColor(108.0f / 255.0f, 108.0f / 255.0f, 108.0f / 255.0f, 1.0f), &m_gaugeBorderBrush);
    // [GameCSS] gauge.css:32 #f3f0e1 量规填充画刷
    // [GameCSS] gauge.css:32 #f3f0e1 gauge fill brush
    dc->CreateSolidColorBrush(gfx::MakeColor(243.0f / 255.0f, 240.0f / 255.0f, 225.0f / 255.0f, 1.0f), &m_gaugeFillBrush);
    // [GameCSS] gauge.css:18 #101010 量规槽底画刷
    // [GameCSS] gauge.css:18 #101010 gauge trough background brush
    dc->CreateSolidColorBrush(gfx::MakeColor(16.0f / 255.0f, 16.0f / 255.0f, 16.0f / 255.0f, 1.0f), &m_gaugeBackBrush);
    // [GameCSS] cdcommon.css:140 #353535 编辑框背景画刷
    // [GameCSS] cdcommon.css:140 #353535 edit box background brush
    dc->CreateSolidColorBrush(gfx::MakeColor(53.0f / 255.0f, 53.0f / 255.0f, 53.0f / 255.0f, 1.0f), &m_editBgBrush);
    // [GameCSS] cdcommon.css:142 #535353 编辑框边框画刷
    // [GameCSS] cdcommon.css:142 #535353 edit box border brush
    dc->CreateSolidColorBrush(gfx::MakeColor(83.0f / 255.0f, 83.0f / 255.0f, 83.0f / 255.0f, 1.0f), &m_editBorderBrush);
    // [GameCSS] cdcommon.css:144 #c8c8c8 编辑框文字画刷
    // [GameCSS] cdcommon.css:144 #c8c8c8 edit box text brush
    dc->CreateSolidColorBrush(gfx::MakeColor(200.0f / 255.0f, 200.0f / 255.0f, 200.0f / 255.0f, 1.0f), &m_editTextBrush);
    // 选区高亮画刷
    // Selection highlight brush
    dc->CreateSolidColorBrush(gfx::MakeColor(241.0f / 255.0f, 148.0f / 255.0f, 8.0f / 255.0f, 0.35f), &m_editSelBrush);
    // [GameCSS] cdcommon.css:160 #f19408 橙色强调画刷
    // [GameCSS] cdcommon.css:160 #f19408 orange accent brush
    dc->CreateSolidColorBrush(gfx::MakeColor(241.0f / 255.0f, 148.0f / 255.0f, 8.0f / 255.0f, 1.0f), &m_orangeBrush);
    // [GameCSS] settingsview.css:57 #171717 只读遮罩画刷 65%
    // [GameCSS] settingsview.css:57 #171717 read-only dim overlay brush at 65% alpha
    dc->CreateSolidColorBrush(gfx::MakeColor(23.0f / 255.0f, 23.0f / 255.0f, 23.0f / 255.0f, 0.65f), &m_dimOverlayBrush);
    // 取色板复用画刷
    // Color swatch reusable brush
    dc->CreateSolidColorBrush(gfx::MakeColor(1.0f, 1.0f, 1.0f, 1.0f), &m_swatchBrush);
    // 聚焦边框暗金颗粒画刷
    // Focused border dark-gold grain brush
    dc->CreateSolidColorBrush(gfx::MakeColor(88.0f / 255.0f, 62.0f / 255.0f, 28.0f / 255.0f, 0.85f), &m_borderDarkBrush);
    // 聚焦边框亮金高光颗粒画刷
    // Focused border bright-gold highlight grain brush
    dc->CreateSolidColorBrush(gfx::MakeColor(1.0f, 248.0f / 255.0f, 214.0f / 255.0f, 0.65f), &m_borderBrightBrush);
    // [GameCSS] itemlist.css:37 #eed6a6 聚焦墨色画刷
    // [GameCSS] itemlist.css:37 #eed6a6 focus ink brush
    dc->CreateSolidColorBrush(gfx::MakeColor(238.0f / 255.0f, 214.0f / 255.0f, 166.0f / 255.0f, 1.0f), &m_focusInkBrush);
    // [GameCSS] itemlist.css:40 #f1e9da 悬停斜纹淡化着色画刷
    // [GameCSS] itemlist.css:40 #f1e9da hover diagonal tint brush
    dc->CreateSolidColorBrush(gfx::MakeColor(241.0f / 255.0f, 233.0f / 255.0f, 218.0f / 255.0f, 1.0f), &m_hoverDiagTintBrush);
    // 分页点外框纯黑画刷
    // Page dot outline pure black brush
    dc->CreateSolidColorBrush(gfx::MakeColor(0.0f, 0.0f, 0.0f, 1.0f), &m_pureBlackBrush);
    dc->CreateSolidColorBrush(gfx::MakeColor(1.0f, 1.0f, 1.0f, 1.0f), &m_lineBrush);

    // [GameCSS] templatecommon.css:581 + gamecommon.css:1298 preset-horizontal-keyguide-bg：
    // 顶部平滑 4 次方指数衰减（_linearGradientMaskFalloff: 4.0）的底部渐隐带（零逐帧分配）。
    // 5 个停靠点与游戏原生渐变集合一致，绘制时逐段线性插值。
    // [GameCSS] templatecommon.css:581 + gamecommon.css:1298 preset-horizontal-keyguide-bg: the bottom fade band with a
    // fourth-power falloff (zero per-frame allocation). The five stops match the game's gradient collection and are
    // interpolated span by span when drawn.
    {
        const gfx::GradientStop stops[5] = {
            {0.00f, gfx::MakeColor(20.0f / 255.0f, 21.0f / 255.0f, 22.0f / 255.0f, 0.00f)},
            {0.35f, gfx::MakeColor(20.0f / 255.0f, 21.0f / 255.0f, 22.0f / 255.0f, 0.05f)},
            {0.62f, gfx::MakeColor(20.0f / 255.0f, 21.0f / 255.0f, 22.0f / 255.0f, 0.20f)},
            {0.82f, gfx::MakeColor(20.0f / 255.0f, 21.0f / 255.0f, 22.0f / 255.0f, 0.50f)},
            {1.00f, gfx::MakeColor(20.0f / 255.0f, 21.0f / 255.0f, 22.0f / 255.0f, 0.86f)}
        };
        gfx::Brush* raw = nullptr;
        if (dc->CreateLinearGradientBrush(stops[0].color, stops[4].color,
                                          gfx::MakePoint(0.0f, 0.0f), gfx::MakePoint(0.0f, 260.0f), &raw)) {
            raw->SetStops(stops, 5);
            m_bottomFadeBrush = raw;
        }
    }

}

// 按起止 Y 动态调整底部渐变画刷的起止点
// Dynamically adjust the bottom fade brush's start and end points
gfx::Brush* UiTheme::BottomFadeBrush(float startY, float bottomY) const noexcept {
    if (m_bottomFadeBrush) {
        m_bottomFadeBrush->SetStartPoint(gfx::MakePoint(0.0f, startY));
        m_bottomFadeBrush->SetEndPoint(gfx::MakePoint(0.0f, bottomY));
    }
    return m_bottomFadeBrush;
}

// 按底边 Y 动态调整底部渐变画刷的起止点（260px 指数衰减暗化带）
// Re-align the bottom fade brush's start/end points to bottomY (260px exponential darkening band)
gfx::Brush* UiTheme::BottomFadeBrush(float bottomY) const noexcept {
    return BottomFadeBrush(bottomY - 260.0f, bottomY);
}

// 按语言解析字体并创建全部 gfx 文本样式（字号、对齐、换行、行距与字体栈）
// Resolve the font for the language and create every gfx text format (size, alignment, wrapping, leading, stack)
void UiTheme::CreateTextFormats(const std::string& langCode) {
    ++m_textFormatRevision;
    ClearLayoutCache();
    ReleaseTextFormats();
    // 样式按引用持有字体栈；本帧的共享引用保证语言切换淘汰缓存时字面不会被释放。
    // Styles hold the stack by reference; this frame's shared reference keeps the faces alive when a language
    // switch evicts the cache entry.
    const auto fonts = FontStackCache::Instance().Get(langCode);
    if (!fonts || !fonts->Size()) return;
    m_lastLangCode = langCode;

    // 按游戏 CSS 的字号、对齐与行距一次性建好样式（不低于当前最小字号下限，且按需同步行距避免换行重叠）；字体面由语言字体栈逐字选择。
    // Build every style once with game CSS sizes, alignment and leading (clamped up to the active minimum font size, scaling leading proportionally when enlarged); the language stack picks faces per glyph.
    const float minFontSize = static_cast<float>(std::clamp(m_minFontSize, 15, 24));
    const auto make = [&](float size, gfx::TextAlign align, gfx::ParagraphAlign paragraph, gfx::TextWrap wrap,
                          float lineHeight = 0.0f) {
        TextFormatHolder format = gfx::CreateTextFormat();
        if (!format) return static_cast<gfx::TextFormat*>(nullptr);
        const float effectiveSize = (std::max)(size, minFontSize);
        format->SetFontSize(effectiveSize);
        format->SetTextAlignment(align);
        format->SetParagraphAlignment(paragraph);
        format->SetWordWrapping(wrap);
        if (lineHeight > 0.0f) {
            const float effectiveLeading = effectiveSize > size
                ? lineHeight * (effectiveSize / size)
                : lineHeight;
            format->SetLineSpacing(effectiveLeading, 0.0f);
        }
        format->SetFonts(fonts);
        return format.release();
    };
    constexpr auto kLeading = gfx::TextAlign::Leading;
    constexpr auto kCenter = gfx::TextAlign::Center;
    constexpr auto kTrailing = gfx::TextAlign::Trailing;
    constexpr auto kNear = gfx::ParagraphAlign::Near;
    constexpr auto kMiddle = gfx::ParagraphAlign::Center;
    constexpr auto kWrap = gfx::TextWrap::Wrap;
    constexpr auto kNoWrap = gfx::TextWrap::None;
    constexpr auto kEmergency = gfx::TextWrap::EmergencyBreak;

    // [GameHTML] tabbar.thtml:234 #QuickSlotHeaderText font-text-sub-white；[GameCSS] cdcommon_font.css:19：18px 常规字重。
    // [GameHTML] tabbar.thtml:234 and [GameCSS] cdcommon_font.css:19: 18px at normal weight.
    m_formatTab = make(18.0f, kCenter, kMiddle, kWrap);
    m_formatSection = make(24.0f, kLeading, kMiddle, kWrap);
    // [GameHTML] selection.thtml:96,100,156,159 名称与选项值使用 font-text-minor-white；[GameCSS] cdcommon_font.css:26 字号 19px。
    // [GameHTML] selection.thtml:96,100,156,159 and [GameCSS] cdcommon_font.css:26: 19px labels and values.
    m_formatItem = make(19.0f, kLeading, kMiddle, kNoWrap);
    m_formatValue = make(19.0f, kCenter, kMiddle, kNoWrap);
    m_formatValueLeft = make(19.0f, kLeading, kMiddle, kNoWrap);
    // [GameCSS] settingsview.css:64 的自动高度扩展为可换行表格。
    // [GameCSS] settingsview.css:64 extends the automatic height to a wrapping table.
    m_formatTable = make(19.0f, kLeading, kMiddle, kEmergency);
    m_formatDescTitle = make(24.0f, kLeading, kNear, kWrap);
    // [GameHTML] settingsview.html:270 #SettingOptionDesc 使用 font-text-caption-white；[GameCSS] cdcommon_font.css:34 字号 17px。
    // [GameHTML] settingsview.html:270 and [GameCSS] cdcommon_font.css:34: 17px description body.
    m_formatDescBody = make(17.0f, kLeading, kNear, kWrap, 26.0f);
    m_formatSmall = make(15.5f, kLeading, kMiddle, kWrap);
    // [GameCSS] settingsview.html:47 #VersionWrap 明确使用 font-size:15px。
    // [GameCSS] settingsview.html:47 #VersionWrap explicitly uses 15px.
    m_formatVersion = make(15.0f, kTrailing, kMiddle, kNoWrap);
    // [GameCSS] knowledgepanel2.css:174 未声明行距，保留字体自然度量。
    // [GameCSS] knowledgepanel2.css:174 declares no leading, so the natural metrics stay.
    m_formatKnowledgeBody = make(15.0f, kLeading, kNear, kWrap);
    // [GameHTML] keyguide.thtml:63 #KeyGuideButtonText 使用 font-text-sub-white；[GameCSS] cdcommon_font.css:19 字号 18px。
    // [GameHTML] keyguide.thtml:63 and [GameCSS] cdcommon_font.css:19: 18px keyguide labels.
    m_formatKeyguide = make(18.0f, kLeading, kMiddle, kNoWrap);
    // [GameHTML] keyguide.thtml:591 .interaction-keyguide-text 使用 font-text-caption-white；[GameCSS] cdcommon_font.css:34 字号 17px。
    // [GameHTML] keyguide.thtml:591 and [GameCSS] cdcommon_font.css:34: 17px interaction prompts.
    m_formatInteractionKeyguide = make(17.0f, kLeading, kMiddle, kNoWrap);
    // [GameHTML] modalmessage.thtml:28,31；[GameCSS] cdcommon_font.css:12,26：24px 黄色标题，19px 白色正文。
    // [GameHTML] modalmessage.thtml:28,31 and [GameCSS] cdcommon_font.css:12,26: 24px title, 19px body.
    m_formatModalTitle = make(24.0f, kCenter, kMiddle, kWrap);
    m_formatModalBody = make(19.0f, kCenter, kMiddle, kWrap);
    m_formatEdit = make(15.0f, kLeading, kMiddle, kNoWrap);
    // [GameCSS] cdcommon_font.css:34 .font-text-caption-white 为 17px；多行输入沿用该字号并单独设置行距。
    // [GameCSS] cdcommon_font.css:34 .font-text-caption-white is 17px; multiline inputs reuse it with their own leading.
    m_formatEditMultiline = make(17.0f, kLeading, kNear, kWrap, 26.0f);

    // [GameHTML] alertsystemoverview.html:57 与 alertsystemview.html:773,775；[GameCSS] cdcommon_font.css:14,23,34。
    // [GameHTML] alertsystemoverview.html:57, alertsystemview.html:773,775; [GameCSS] cdcommon_font.css:14,23,34.
    m_formatToastShort = make(17.0f, kCenter, kNear, kNoWrap);
    m_formatToastPanel = make(21.0f, kLeading, kNear, kEmergency, 23.0f);
    m_formatToastTitle = make(18.0f, kLeading, kNear, kNoWrap);
    // [GameHTML] alertsystemview.html:1035,1043；[GameCSS] cdcommon_font.css:12,26：事件标题 24px 金色，正文 19px 白色。
    // [GameHTML] alertsystemview.html:1035,1043; [GameCSS] cdcommon_font.css:12,26: 24px event title, 19px body.
    m_formatToastEventTitle = make(24.0f, kLeading, kNear, kEmergency, 25.0f);
    m_formatToastEventBody = make(19.0f, kLeading, kNear, kEmergency, 21.0f);
    // [GameCSS] settingsview.html:47 的 15px 用于授权扩展图例，保持左对齐。
    // [GameCSS] settingsview.html:47 uses 15px for the authorised extension legend, left aligned.
    m_formatChartCaption = make(15.0f, kLeading, kNear, kNoWrap);

    // 窗口线程读取值字体快照做单行测量，与渲染线程的格式互不干预。
    // The window thread reads the value-font snapshot for single-line measurement, independently of the render formats.
    {
        std::lock_guard<std::mutex> lock(m_valueFormatMutex);
        if (m_threadSafeValueLeft) m_threadSafeValueLeft->Release();
        m_threadSafeValueLeft = m_formatValueLeft;
        if (m_threadSafeValueLeft) m_threadSafeValueLeft->AddRef();
    }
}


// 共享设备无关的画刷，语言或字体变化时重建文本格式
// Share device-independent brushes and rebuild text formats for font or language changes.
void UiTheme::EnsureResources(gfx::Surface* dc, HMODULE selfModule, const std::string& langCode) {
    // 语言或游戏字体修订变化时重建格式；切换绘制目标时保留图集标识。
    // Rebuild formats when the language or game-font revision changes; preserve atlas identities when switching batches.
    const auto revision = FontLoader::Instance().GameFontRevision();
    const int minFontSize = GetEffectiveMinFontSize();
    if (dc && (m_dc != dc || !m_goldBrush)) {
        m_dc = dc;
        // 图元逐图元抗锯齿；文字始终以灰阶覆盖率合成。
        // Per-primitive antialiasing for shapes; text is always composited from grayscale coverage.
        dc->SetAntialiasMode(false);
        OverlayAssets::Instance().LoadResources(dc, selfModule);
        if (!m_goldBrush) CreateBrushes(dc);
    }
    if (m_lastLangCode != langCode || m_fontRevision != revision || m_minFontSize != minFontSize || !m_formatItem) {
        m_fontRevision = revision;
        m_minFontSize = minFontSize;
        CreateTextFormats(langCode);
    }
}


// [GameCSS] cdcommon_font.css:6-45 text-shadow:2px 2px 1px #181818；缓存模糊阴影后绘制原有正文。
// [GameCSS] cdcommon_font.css:6-45 text-shadow:2px 2px 1px #181818; draw a cached blurred shadow before the unchanged foreground.
void UiTheme::DrawTextShadowed(gfx::Surface* dc, const std::wstring& text,
                               gfx::TextFormat* fmt, const gfx::Rect& rect, gfx::Brush* fg) const {
    if (!dc || !fmt || !fg || text.empty()) return;
    TextLayoutHolder layout(AcquireTextLayout(text, fmt, rect.Width(), rect.Height()));
    if (!layout) return;
    // 装饰位 1：2px 偏移、九点模糊核的 #181818 阴影加正文。
    // Decoration 1: the 2px-offset #181818 shadow with the nine-tap blur kernel, plus the body.
    dc->DrawTextLayout({rect.left, rect.top}, layout.get(), fg, 1);
}


// [GameCSS] cdcommon_font.css:6,26 的 2px 2px 1px #181818；编辑框可复用与命中测试相同的布局。
// [GameCSS] cdcommon_font.css:6,26 specify 2px 2px 1px #181818; editors may reuse the layout used for hit testing.
void UiTheme::DrawTextShadowOnly(gfx::Surface* dc, const std::wstring& text,
                                 gfx::TextFormat* fmt, const gfx::Rect& rect,
                                 gfx::TextLayoutView* layout) const {
    if (!dc || !fmt || text.empty()) return;
    TextLayoutHolder owned;
    if (!layout) {
        owned.reset(AcquireTextLayout(text, fmt, rect.Width(), rect.Height()));
        layout = owned.get();
    }
    if (!layout) return;
    gfx::BrushHolder shadow;
    {
        gfx::Brush* raw = nullptr;
        if (m_shadowBrush) {
            shadow.reset(m_shadowBrush);
            shadow->AddRef();
        } else if (!dc->CreateSolidColorBrush(gfx::MakeColor(24.0f / 255.0f, 24.0f / 255.0f, 24.0f / 255.0f, 1.0f), &raw)) {
            return;
        } else {
            shadow.reset(raw);
        }
    }
    // 装饰位 4：只画阴影（九点模糊核），正文由调用方另行绘制。
    // Decoration 4: the shadow alone (nine-tap blur kernel); the caller draws the body separately.
    dc->DrawTextLayout({rect.left, rect.top}, layout, shadow.get(), 4);
}


// [GameCSS] templatecommon.css:366 .interaction-keyguide-text 的 1px 描边；[GameDXIL] font.dxil.txt:747-825 以九邻域最大值生成描边。
// [GameCSS] templatecommon.css:366 .interaction-keyguide-text uses a 1px stroke; [GameDXIL] font.dxil.txt:747-825 generates it from the nine-neighbor maximum.
void UiTheme::DrawTextStroked(gfx::Surface* dc, const std::wstring& text,
                              gfx::TextFormat* fmt, const gfx::Rect& rect,
                              gfx::Brush* fg, bool shadow3, float strokeAlpha) const {
    if (!dc || !fmt || !fg || text.empty()) return;
    (void)shadow3;
    TextLayoutHolder layout(AcquireTextLayout(text, fmt, rect.Width(), rect.Height()));
    if (!layout) return;
    // [GameCSS] templatecommon.css:366：阴影、1px 描边与正文共用一次排版；装饰位 3 按阴影、描边、正文的次序绘制。
    // 描边 alpha 透传给绘制目标：九邻域膨胀核按 strokeAlpha 着色，0 表示不描边。
    // [GameCSS] templatecommon.css:366: shadow, 1px stroke and body share one layout; decoration 3 draws shadow,
    // stroke, body. The stroke alpha travels to the drawing target: the nine-neighbour dilation kernel is tinted
    // with strokeAlpha, and 0 disables the stroke.
    dc->DrawTextLayout({rect.left, rect.top}, layout.get(), fg, 3, strokeAlpha);
}


// 通过绘制目标排版并缓存布局；创建失败返回空指针，调用方按无文字处理
// Lay out through the drawing target and cache the result; a failed creation returns null and the caller draws no text
gfx::TextLayoutView* UiTheme::AcquireTextLayout(const std::wstring& text, gfx::TextFormat* format,
                                                float width, float height) const {
    if (!format || text.empty()) return nullptr;
    const auto align = format->GetTextAlignment();
    const auto paragraph = format->GetParagraphAlignment();
    const auto wrap = format->GetWordWrapping();
    const bool cacheable = width > 0.0f && height > 0.0f;
    if (cacheable) {
        const LayoutKey key{text, format, width, height, align, paragraph, wrap};
#ifdef CMM_UNIT_TESTS
        ++CacheCountersForTests().layoutHits;
#endif
        const auto found = m_layoutIndex.find(key);
        if (found != m_layoutIndex.end()) {
            auto* layout = found->second->layout;
            layout->AddRef();
            return layout;
        }
    }
#ifdef CMM_UNIT_TESTS
    ++CacheCountersForTests().layoutMisses;
#endif
    // 排版在绘制目标上创建，字体栈由文本样式携带。
    // The layout is created through the drawing target; the text style carries the font stack.
    gfx::Surface scratch;
    auto* layout = scratch.CreateTextLayout(text, format, width, height);
    if (!layout) return nullptr;
    if (!cacheable) return layout;

    LayoutEntry entry;
    entry.text = text;
    entry.format = format;
    entry.layout = layout;
    entry.width = width;
    entry.height = height;
    entry.align = align;
    entry.paragraph = paragraph;
    entry.wrap = wrap;
    if (m_layouts.size() >= 1024) {
        const auto& oldest = m_layouts.back();
        m_layoutIndex.erase(LayoutKey{oldest.text, oldest.format, oldest.width, oldest.height,
                                      oldest.align, oldest.paragraph, oldest.wrap});
        if (oldest.layout) oldest.layout->Release();
        m_layouts.pop_back();
    }
    m_layouts.push_front(std::move(entry));
    const auto& stored = m_layouts.front();
    m_layoutIndex.emplace(LayoutKey{stored.text, stored.format, stored.width, stored.height,
                                    stored.align, stored.paragraph, stored.wrap}, m_layouts.begin());
    layout->AddRef();
    return layout;
}


std::size_t UiTheme::LayoutKeyHash::operator()(const LayoutKey& key) const noexcept {
    std::size_t value = std::hash<std::wstring_view>{}(key.text);
    const auto mix = [&](std::size_t part) { value ^= part + 0x9e3779b97f4a7c15ull + (value << 6) + (value >> 2); };
    mix(std::hash<const void*>{}(key.format));
    mix(std::hash<float>{}(key.width));
    mix(std::hash<float>{}(key.height));
    mix(static_cast<std::size_t>(key.align) | (static_cast<std::size_t>(key.paragraph) << 8) |
        (static_cast<std::size_t>(key.wrap) << 16));
    return value;
}


// [GameCSS] cdcommon_font.css:6-45：使用实际字体排版度量，并共享缓存。
// [GameCSS] cdcommon_font.css:6-45: measure the actual font layout using the shared cache.
float UiTheme::MeasureTextWidth(const std::wstring& text, gfx::TextFormat* fmt, float maxWidth) const {
    if (!fmt || text.empty()) return 0.0f;
    TextLayoutHolder layout(AcquireTextLayout(text, fmt, maxWidth, 64.0f));
    if (!layout) return 0.0f;
    return layout->GetMetrics().widthIncludingTrailingWhitespace;
}


bool UiTheme::HasValueFormatThreadSafe() const {
    std::lock_guard<std::mutex> lock(m_valueFormatMutex);
    return m_threadSafeValueLeft != nullptr;
}


bool UiTheme::MeasureValueTextWidthThreadSafe(const std::wstring& text, float maxWidth, float& outWidth) const {
    gfx::TextFormat* format = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_valueFormatMutex);
        format = m_threadSafeValueLeft;
        if (format) format->AddRef();
    }
    if (!format) return false;
    TextFormatHolder holder(format);
    if (text.empty()) {
        outWidth = 0.0f;
        return true;
    }
    // 线程内独立排版，不触碰渲染线程的布局缓存。
    // Lay out privately on this thread without touching the render thread's layout cache.
    gfx::Surface scratch;
    TextLayoutHolder layout(scratch.CreateTextLayout(text, format, maxWidth, 64.0f));
    if (!layout) return false;
    outWidth = layout->GetMetrics().widthIncludingTrailingWhitespace;
    return true;
}


// 画水平平滑渐隐线：两端各 24% 宽度分 8 步平滑衰减至透明，消除硬台阶断节，复刻 CSS mask-gradient
// Draw a smooth horizontal fade line: each 24% end tapers smoothly to transparent in 8 steps, eliminating hard step seams and matching CSS mask-gradient
void UiTheme::DrawHorizontalFadeLine(gfx::Surface* dc, float x, float y, float width,
                                     float height, const gfx::Color& centerColor) const {
    if (!dc || !m_lineBrush || width <= 1.0f || height <= 0.0f) return;
    const float sx = std::floor(x);
    const float sy = std::floor(y);
    const float edgeW = std::floor(width * 0.24f);
    constexpr int kSteps = 8;
    if (edgeW >= static_cast<float>(kSteps)) {
        const float stepW = edgeW / static_cast<float>(kSteps);
        for (int i = 0; i < kSteps; ++i) {
            const float t = (static_cast<float>(i) + 0.5f) / static_cast<float>(kSteps);
            gfx::Color c = centerColor;
            c.a *= t * t;
            m_lineBrush->SetColor(c);
            const float lx0 = sx + static_cast<float>(i) * stepW;
            const float lx1 = sx + static_cast<float>(i + 1) * stepW;
            dc->FillRectangle(gfx::MakeRect(lx0, sy, lx1, sy + height), m_lineBrush);
            const float rx0 = sx + width - static_cast<float>(i + 1) * stepW;
            const float rx1 = sx + width - static_cast<float>(i) * stepW;
            dc->FillRectangle(gfx::MakeRect(rx0, sy, rx1, sy + height), m_lineBrush);
        }
        m_lineBrush->SetColor(centerColor);
        dc->FillRectangle(gfx::MakeRect(sx + edgeW, sy, sx + width - edgeW, sy + height), m_lineBrush);
    } else {
        m_lineBrush->SetColor(centerColor);
        dc->FillRectangle(gfx::MakeRect(sx, sy, sx + width, sy + height), m_lineBrush);
    }
}

// [GameCSS] templatecommon.css:366 .interaction-keyguide-text：25px 行高、白色文字及 1px 黑色描边。
// [GameCSS] templatecommon.css:366 .interaction-keyguide-text: a 25px line height, white text and a 1px black stroke.
void UiTheme::DrawInteractionKeyguideText(gfx::Surface* dc, const std::wstring& text,
                                          const gfx::Rect& rect, bool stroked) const {
    // [GameCSS] templatecommon.css:366 text-stroke-color: #00000066，透明度 102。
    // [GameCSS] templatecommon.css:366 text-stroke-color: #00000066, alpha 102.
    DrawTextStroked(dc, text, m_formatInteractionKeyguide, rect, m_whiteBrush, false,
                    stroked ? 102.0f / 255.0f : 0.0f);
}

// 画竖直平滑渐隐线：前 60% 保持原色，底部 40% 分 8 步平滑衰减至透明
// Draw a smooth vertical fade line: top 60% keeps the base color, bottom 40% tapers smoothly to transparent in 8 steps
void UiTheme::DrawVerticalFadeLine(gfx::Surface* dc, float x, float y, float width,
                                   float height, const gfx::Color& topColor) const {
    if (!dc || !m_lineBrush || height <= 1.0f || width <= 0.0f) return;
    const float sx = std::floor(x);
    const float sy = std::floor(y);
    const float solidH = std::floor(height * 0.60f);
    m_lineBrush->SetColor(topColor);
    dc->FillRectangle(gfx::MakeRect(sx, sy, sx + width, sy + solidH), m_lineBrush);
    const float tailH = height - solidH;
    constexpr int kSteps = 8;
    if (tailH >= static_cast<float>(kSteps)) {
        const float stepH = tailH / static_cast<float>(kSteps);
        for (int i = 0; i < kSteps; ++i) {
            const float t = 1.0f - (static_cast<float>(i) + 0.5f) / static_cast<float>(kSteps);
            gfx::Color c = topColor;
            c.a *= t * t;
            m_lineBrush->SetColor(c);
            const float y0 = sy + solidH + static_cast<float>(i) * stepH;
            const float y1 = sy + solidH + static_cast<float>(i + 1) * stepH;
            dc->FillRectangle(gfx::MakeRect(sx, y0, sx + width, y1), m_lineBrush);
        }
    }
}


} // namespace cmm::ui
