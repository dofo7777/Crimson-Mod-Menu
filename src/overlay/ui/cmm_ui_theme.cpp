// 覆盖层 UI 主题：D2D 画刷与 DWrite 文本格式的创建/释放、游戏原版配色（溯源见 GameCSS 注释）、字体与抗锯齿设置、阴影文字与渐隐线绘制
// Overlay UI theme: creation/release of D2D brushes and DWrite text formats, game-original palette (traced in GameCSS comments), font & antialiasing setup, shadowed text and fade-line drawing
#include "cmm_ui_theme.h"
#include "cmm_ui_text_shadow.h"
#include "cmm_ui_text_stroke.h"
#include "../cmm_font_loader.h"
#include "../cmm_overlay_assets.h"

#include <algorithm>
#include <new>
#include <wincodec.h>
#include <wrl/client.h>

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

// [GameCSS] cdcommon_font.css:6-45 text-shadow 与 templatecommon.css:366 text-stroke；仅缓存装饰覆盖率，正文保留原绘制路径。
// [GameCSS] cdcommon_font.css:6-45 text-shadow and templatecommon.css:366 text-stroke; cache decorative coverage while preserving the foreground draw path.
struct UiTheme::TextShadowCache {
    struct Entry {
        std::wstring text;
        Microsoft::WRL::ComPtr<IDWriteTextFormat> format;
        float width = 0.0f, height = 0.0f;
        float scaleX = 1.0f, scaleY = 1.0f, phaseX = 0.0f, phaseY = 0.0f;
        DWRITE_TEXT_ALIGNMENT alignment = DWRITE_TEXT_ALIGNMENT_LEADING;
        DWRITE_PARAGRAPH_ALIGNMENT paragraph = DWRITE_PARAGRAPH_ALIGNMENT_NEAR;
        DWRITE_WORD_WRAPPING wrapping = DWRITE_WORD_WRAPPING_WRAP;
        bool stroke = false;
        float fillColorAlpha = 1.0f;
        D2D1_COLOR_F color{};
        D2D1_POINT_2F offset{};
        D2D1_SIZE_F size{};
        Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap;
        size_t bytes = 0;
        uint64_t used = 0;
    };
    std::vector<Entry> entries;
    size_t bytes = 0;
    uint64_t clock = 0;
    ID2D1RenderTarget* owner = nullptr;
    Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
    Microsoft::WRL::ComPtr<IWICBitmap> scratch;
    Microsoft::WRL::ComPtr<ID2D1RenderTarget> scratchTarget;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> coverageBrush;
    UINT scratchWidth = 0, scratchHeight = 0;
};

// 字体、语言或目标改变时释放设备相关缓存，避免旧字形或跨目标位图复用。
// Release device-dependent caches on font, language, or target changes to avoid stale glyphs and cross-target bitmaps.
void UiTheme::ReleaseTextShadows() {
    delete m_textShadowCache;
    m_textShadowCache = nullptr;
}

// [GameCSS] cdcommon_font.css:6 .font-title-main 与同文件正文类：偏移 2px，模糊采样间距 1px，颜色 #181818。
// [GameCSS] cdcommon_font.css:6 .font-title-main and body classes in the same file: 2px offset, 1px blur sampling distance, color #181818.
// [GameDXIL] font.dxil.txt:1570-1632 的阴影核为中心 1/4、边 1/8、角 1/16；只在缓存未命中时过滤覆盖率。
// [GameDXIL] font.dxil.txt:1570-1632 weights shadow samples by 1/4 at center, 1/8 on axes, and 1/16 at corners; filter coverage only on cache misses.
bool UiTheme::DrawCachedTextMask(ID2D1RenderTarget* dc, const std::wstring& text,
                                IDWriteTextFormat* fmt, const D2D1_RECT_F& rect,
                                IDWriteTextLayout* existingLayout, bool stroke, float fillColorAlpha) const {
    ID2D1SolidColorBrush* maskBrush = stroke ? m_strokeBrush : m_shadowBrush;
    if (!dc || !fmt || !m_dwriteFactory || !maskBrush || text.empty()) return false;
    const D2D1_COLOR_F maskColor = maskBrush->GetColor();
    // [GameCSS] cdcommon_font.css:6 阴影偏移 2px；templatecommon.css:366 描边围绕原字形，不平移。
    // [GameCSS] cdcommon_font.css:6 offsets shadows by 2px; templatecommon.css:366 strokes surround the original glyph without translation.
    const float drawOffset = stroke ? 0.0f : 2.0f;
    D2D1_MATRIX_3X2_F transform{};
    dc->GetTransform(&transform);
    float dpiX = 96.0f, dpiY = 96.0f;
    dc->GetDpi(&dpiX, &dpiY);
    const float scaleX = transform._11 * dpiX / 96.0f;
    const float scaleY = transform._22 * dpiY / 96.0f;
    const float width = rect.right - rect.left, height = rect.bottom - rect.top;
    if (transform._12 != 0.0f || transform._21 != 0.0f ||
        !std::isfinite(scaleX) || !std::isfinite(scaleY) || scaleX <= 0.0f || scaleY <= 0.0f ||
        !std::isfinite(width) || !std::isfinite(height) || width <= 0.0f || height <= 0.0f)
        return false;
    const float originX = ((rect.left + drawOffset) * transform._11 + transform._31) * dpiX / 96.0f;
    const float originY = ((rect.top + drawOffset) * transform._22 + transform._32) * dpiY / 96.0f;
    if (!std::isfinite(originX) || !std::isfinite(originY)) return false;
    const float phaseX = originX - std::floor(originX), phaseY = originY - std::floor(originY);
    if (!m_textShadowCache) m_textShadowCache = new (std::nothrow) TextShadowCache;
    if (!m_textShadowCache) return false;
    auto& cache = *m_textShadowCache;
    if (cache.owner != dc) {
        cache.entries.clear();
        cache.bytes = 0;
        cache.owner = dc;
    }
    ++cache.clock;
    const auto drawEntry = [&](const TextShadowCache::Entry& entry) {
        const D2D1_RECT_F dest = D2D1::RectF(rect.left + drawOffset + entry.offset.x,
                                           rect.top + drawOffset + entry.offset.y,
                                           rect.left + drawOffset + entry.offset.x + entry.size.width,
                                           rect.top + drawOffset + entry.offset.y + entry.size.height);
        dc->DrawBitmap(entry.bitmap.Get(), dest, maskBrush->GetOpacity(), D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    };
    for (auto& entry : cache.entries) {
        if (entry.format.Get() == fmt && entry.width == width && entry.height == height &&
            entry.scaleX == scaleX && entry.scaleY == scaleY && entry.phaseX == phaseX && entry.phaseY == phaseY &&
            entry.alignment == fmt->GetTextAlignment() && entry.paragraph == fmt->GetParagraphAlignment() &&
            entry.wrapping == fmt->GetWordWrapping() && entry.text == text && entry.stroke == stroke &&
            entry.fillColorAlpha == fillColorAlpha && entry.color.r == maskColor.r && entry.color.g == maskColor.g &&
            entry.color.b == maskColor.b && entry.color.a == maskColor.a) {
            entry.used = cache.clock;
            drawEntry(entry);
            return true;
        }
    }

    using Microsoft::WRL::ComPtr;
    ComPtr<IDWriteTextLayout> layout = existingLayout;
    if (!layout && FAILED(m_dwriteFactory->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), fmt,
                                                           width, height, layout.GetAddressOf()))) return false;
    DWRITE_OVERHANG_METRICS overhang{};
    DWRITE_TEXT_METRICS metrics{};
    if (FAILED(layout->GetOverhangMetrics(&overhang)) || FAILED(layout->GetMetrics(&metrics))) return false;
    if (metrics.widthIncludingTrailingWhitespace <= 0.0f || metrics.height <= 0.0f) return true;
    // [GameCSS] cdcommon_font.css:6 的 1px 模糊需要四周透明留边；额外一像素承接双线性采样。
    // [GameCSS] cdcommon_font.css:6 requires transparent margins for the 1px blur; one extra pixel accommodates bilinear sampling.
    const float padX = stroke ? 2.0f : std::ceil(scaleX) + 1.0f;
    const float padY = stroke ? 2.0f : std::ceil(scaleY) + 1.0f;
    // 按实际文字边界裁剪缓存，避免编辑框 20000px 的布局高度生成无用的大位图。
    // Crop the cache to actual text bounds so a 20000px editor layout does not allocate an empty oversized bitmap.
    const float pixelLeft = std::floor((metrics.left - std::max(0.0f, overhang.left)) * scaleX + phaseX) - padX;
    const float pixelTop = std::floor((metrics.top - std::max(0.0f, overhang.top)) * scaleY + phaseY) - padY;
    const float pixelRight = std::ceil((metrics.left + metrics.widthIncludingTrailingWhitespace + std::max(0.0f, overhang.right)) * scaleX + phaseX) + padX;
    const float pixelBottom = std::ceil((metrics.top + metrics.height + std::max(0.0f, overhang.bottom)) * scaleY + phaseY) + padY;
    const float pixelWidth = pixelRight - pixelLeft, pixelHeight = pixelBottom - pixelTop;
    // 限制每项分配和总缓存占用；异常输入走原有阴影路径而不申请无限大小的表面。
    // Bound each allocation and the total cache; invalid input falls back to the existing shadow path without unbounded surfaces.
    constexpr size_t kCacheBytes = 16u * 1024u * 1024u;
    constexpr size_t kCacheEntries = 256;
    if (!std::isfinite(pixelWidth) || !std::isfinite(pixelHeight) ||
        pixelWidth <= 0.0f || pixelHeight <= 0.0f || pixelWidth > 8192.0f || pixelHeight > 8192.0f ||
        pixelWidth * pixelHeight > static_cast<float>(kCacheBytes / 4)) return false;
    const UINT pw = static_cast<UINT>(pixelWidth), ph = static_cast<UINT>(pixelHeight);
    if (!cache.wic && FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                             IID_PPV_ARGS(cache.wic.GetAddressOf())))) return false;
    if (!cache.scratchTarget || !cache.coverageBrush || !cache.scratch || cache.scratchWidth < pw || cache.scratchHeight < ph) {
        // 复用宽高分别增长的暂存表面，避免长窄文本与短高文本交替时反复重建；总面积仍有上限。
        // Grow scratch dimensions independently to avoid rebuilding for alternating wide and tall text while keeping a bounded total area.
        UINT scratchWidth = std::max(cache.scratchWidth, pw);
        UINT scratchHeight = std::max(cache.scratchHeight, ph);
        if (static_cast<size_t>(scratchWidth) * scratchHeight > kCacheBytes / 4) {
            scratchWidth = pw;
            scratchHeight = ph;
        }
        cache.coverageBrush.Reset();
        cache.scratchTarget.Reset();
        cache.scratch.Reset();
        cache.scratchWidth = scratchWidth;
        cache.scratchHeight = scratchHeight;
        ComPtr<ID2D1Factory> factory;
        dc->GetFactory(factory.GetAddressOf());
        if (FAILED(cache.wic->CreateBitmap(scratchWidth, scratchHeight, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad,
                                           cache.scratch.GetAddressOf())) || !factory) return false;
        const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        if (FAILED(factory->CreateWicBitmapRenderTarget(cache.scratch.Get(), props, cache.scratchTarget.GetAddressOf())) ||
            FAILED(cache.scratchTarget->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), cache.coverageBrush.GetAddressOf())))
            return false;
    }
    cache.scratchTarget->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    cache.scratchTarget->SetTextRenderingParams(m_textRenderingParams);
    cache.scratchTarget->SetTransform(D2D1::Matrix3x2F(scaleX, 0.0f, 0.0f, scaleY,
                                                    phaseX - pixelLeft, phaseY - pixelTop));
    cache.scratchTarget->BeginDraw();
    cache.scratchTarget->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    cache.scratchTarget->DrawTextLayout(D2D1::Point2F(0.0f, 0.0f), layout.Get(), cache.coverageBrush.Get());
    if (FAILED(cache.scratchTarget->EndDraw())) return false;
    std::vector<uint8_t> coverage(static_cast<size_t>(pw) * ph);
    {
        ComPtr<IWICBitmapLock> lock;
        const WICRect bounds{0, 0, static_cast<INT>(pw), static_cast<INT>(ph)};
        if (FAILED(cache.scratch->Lock(&bounds, WICBitmapLockRead, lock.GetAddressOf()))) return false;
        UINT stride = 0, bytes = 0;
        BYTE* data = nullptr;
        if (FAILED(lock->GetStride(&stride)) || FAILED(lock->GetDataPointer(&bytes, &data)) || !data ||
            bytes < static_cast<size_t>(ph - 1) * stride + static_cast<size_t>(pw) * 4) return false;
        for (UINT y = 0; y < ph; ++y)
            for (UINT x = 0; x < pw; ++x)
                coverage[static_cast<size_t>(y) * pw + x] = data[static_cast<size_t>(y) * stride + x * 4 + 3];
    }
    std::vector<uint8_t> filtered;
    if (stroke ? !DilateGameTextStrokeCoverage(coverage, pw, ph, filtered)
               : !FilterGameTextShadowCoverage(coverage, pw, ph, scaleX, scaleY, filtered)) return false;
    std::vector<uint8_t> pixels(filtered.size() * 4);
    for (size_t i = 0; i < filtered.size(); ++i) {
        // [GameDXIL] font.dxil.txt:886-899、954-956：正文覆盖描边；仅描边区域还乘正文颜色 alpha。
        // [GameDXIL] font.dxil.txt:886-899,954-956: foreground covers the stroke; stroke-only pixels also multiply the fill color alpha.
        const float fillFactor = stroke && coverage[i] == 0 ? fillColorAlpha : 1.0f;
        const auto byte = [](float v) { return static_cast<uint8_t>(std::clamp(std::lround(v), 0L, 255L)); };
        const uint8_t alpha = byte(filtered[i] * maskColor.a * fillFactor);
        pixels[i * 4] = byte(alpha * maskColor.b);
        pixels[i * 4 + 1] = byte(alpha * maskColor.g);
        pixels[i * 4 + 2] = byte(alpha * maskColor.r);
        pixels[i * 4 + 3] = alpha;
    }
    TextShadowCache::Entry entry;
    const auto props = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                                                              D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    if (FAILED(dc->CreateBitmap(D2D1::SizeU(pw, ph), pixels.data(), pw * 4, props, entry.bitmap.GetAddressOf())))
        return false;
    entry.text = text;
    entry.format = fmt;
    entry.width = width; entry.height = height;
    entry.scaleX = scaleX; entry.scaleY = scaleY;
    entry.phaseX = phaseX; entry.phaseY = phaseY;
    entry.alignment = fmt->GetTextAlignment(); entry.paragraph = fmt->GetParagraphAlignment();
    entry.wrapping = fmt->GetWordWrapping();
    entry.stroke = stroke; entry.fillColorAlpha = fillColorAlpha; entry.color = maskColor;
    entry.offset = D2D1::Point2F((pixelLeft - phaseX) / scaleX, (pixelTop - phaseY) / scaleY);
    entry.size = D2D1::SizeF(pixelWidth / scaleX, pixelHeight / scaleY);
    entry.bytes = pixels.size(); entry.used = cache.clock;
    while (!cache.entries.empty() && (cache.entries.size() >= kCacheEntries || cache.bytes + entry.bytes > kCacheBytes)) {
        const auto oldest = std::min_element(cache.entries.begin(), cache.entries.end(),
            [](const auto& a, const auto& b) { return a.used < b.used; });
        cache.bytes -= oldest->bytes;
        cache.entries.erase(oldest);
    }
    cache.bytes += entry.bytes;
    cache.entries.push_back(std::move(entry));
    drawEntry(cache.entries.back());
    return true;
}

// 释放全部画刷
// Release all brushes
void UiTheme::ReleaseBrushes() {
    ReleaseTextShadows();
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
    ReleaseTextShadows();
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
    SafeRelease(&m_formatModalTitle);
    SafeRelease(&m_formatModalBody);
    SafeRelease(&m_formatEdit);
    SafeRelease(&m_formatEditMultiline);
}

// 释放主题持有的全部 D2D/DWrite 资源并复位缓存状态
// Release every D2D/DWrite resource held by the theme and reset cached state
void UiTheme::Release() {
    m_layouts.clear();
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
    dc->CreateSolidColorBrush(D2D1::ColorF(24.0f / 255.0f, 24.0f / 255.0f, 24.0f / 255.0f, 1.0f), &m_shadowBrush);
    // [GameCSS] cdcommon_font.css:6-45 text-shadow: 2px 2px 1px #181818 文字柔边阴影画刷
    // [GameCSS] cdcommon_font.css:6-45 text-shadow: 2px 2px 1px #181818 text shadow soft brush
    dc->CreateSolidColorBrush(D2D1::ColorF(24.0f / 255.0f, 24.0f / 255.0f, 24.0f / 255.0f, 0.145f), &m_shadowSoftBrush);
    // [GameCSS] templatecommon.css:366 .interaction-keyguide-text 的 #00000066 描边为 102/255 alpha。
    // [GameCSS] templatecommon.css:366 .interaction-keyguide-text uses a #00000066 stroke with alpha 102/255.
    dc->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 102.0f / 255.0f), &m_strokeBrush);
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
        // 暖金聚焦遮罩断点：0.34 -> 0.08（实机截图左缘 RGB(117,106,84) -> 中部 RGB(89,82,66) -> 右缘 RGB(64,60,51)）
        // Warm-gold focus mask stops: alpha 0.34 -> 0.08 (matches live left RGB(117,106,84) -> mid RGB(89,82,66) -> right RGB(64,60,51))
        D2D1_GRADIENT_STOP stops[2] = {
            { 0.0f, D2D1::ColorF(238.0f / 255.0f, 214.0f / 255.0f, 166.0f / 255.0f, 0.34f) },
            { 1.0f, D2D1::ColorF(238.0f / 255.0f, 214.0f / 255.0f, 166.0f / 255.0f, 0.08f) }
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
    m_layouts.clear();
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

    // 有游戏字体时用常规字重；缺失时仅项目大标题回退为粗体。
    // Use normal weight with the game font; only project headings fall back to bold when it is missing.
    const DWRITE_FONT_WEIGHT titleW = useCol ? DWRITE_FONT_WEIGHT_NORMAL : DWRITE_FONT_WEIGHT_BOLD;

    // [GameHTML] tabbar.thtml:234 #QuickSlotHeaderText font-text-sub-white；[GameCSS] cdcommon_font.css:19：18px 常规字重。
    // [GameHTML] tabbar.thtml:234 #QuickSlotHeaderText font-text-sub-white; [GameCSS] cdcommon_font.css:19: 18px normal weight.
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 18.0f, L"", &m_formatTab);
    dwriteFactory->CreateTextFormat(fontName, useCol, titleW, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 24.0f, L"", &m_formatSection);
    // [GameHTML] selection.thtml:96,100,156,159 名称与选项值使用 font-text-minor-white；[GameCSS] cdcommon_font.css:26 字号 19px。
    // [GameHTML] selection.thtml:96,100,156,159 labels and option values use font-text-minor-white; [GameCSS] cdcommon_font.css:26 sets font-size:19px.
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 19.0f, L"", &m_formatItem);
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 19.0f, L"", &m_formatValue);
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 19.0f, L"", &m_formatValueLeft);
    dwriteFactory->CreateTextFormat(fontName, useCol, titleW, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 24.0f, L"", &m_formatDescTitle);
    // [GameHTML] settingsview.html:270 #SettingOptionDesc 使用 font-text-caption-white；[GameCSS] cdcommon_font.css:34 字号 17px。
    // [GameHTML] settingsview.html:270 #SettingOptionDesc uses font-text-caption-white; [GameCSS] cdcommon_font.css:34 sets font-size:17px.
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 17.0f, L"", &m_formatDescBody);
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 15.5f, L"", &m_formatSmall);
    // [GameCSS] settingsview.html:47 #VersionWrap 明确使用 font-size:15px。
    // [GameCSS] settingsview.html:47 #VersionWrap explicitly uses font-size:15px.
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 15.0f, L"", &m_formatVersion);
    // [GameHTML] keyguide.thtml:63 #KeyGuideButtonText 使用 font-text-sub-white；[GameCSS] cdcommon_font.css:19 字号 18px。
    // [GameHTML] keyguide.thtml:63 #KeyGuideButtonText uses font-text-sub-white; [GameCSS] cdcommon_font.css:19 sets font-size:18px.
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 18.0f, L"", &m_formatKeyguide);
    // [GameHTML] modalmessage.thtml:28,31；[GameCSS] cdcommon_font.css:12,26：24px 黄色标题，19px 白色正文。
    // [GameHTML] modalmessage.thtml:28,31; [GameCSS] cdcommon_font.css:12,26: 24px yellow title and 19px white message.
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 24.0f, L"", &m_formatModalTitle);
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 19.0f, L"", &m_formatModalBody);
    for (auto* format : {m_formatModalTitle,m_formatModalBody}) if (format) {
        format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        format->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    }
    dwriteFactory->CreateTextFormat(fontName, useCol, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 15.0f, L"", &m_formatEdit);
    // [GameCSS] cdcommon_font.css:34 .font-text-caption-white 为 17px；项目多行输入沿用该字号，行距另行设置。
    // [GameCSS] cdcommon_font.css:34 .font-text-caption-white is 17px; project multiline inputs reuse this size with separately configured line spacing.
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
        // [GameHTML] settingsview.html:270 未声明正文行距；暂留项目现有 26px 行高、20px 基线，原生布局仍待取证。
        // [GameHTML] settingsview.html:270 does not specify body line spacing; retain the existing project 26px line height and 20px baseline pending native layout evidence.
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

    // [GameEXE] PE 6B07E5E9，RVA 0x440F377/0x440F38E：FT_Load_Glyph flags=0x8006，禁用 hinting 并生成灰阶字形。
    // [GameEXE] PE 6B07E5E9, RVA 0x440F377/0x440F38E: FT_Load_Glyph flags=0x8006 disable hinting and render grayscale glyphs.
    // 保留既有 DWrite OUTLINE 参数；它避免 ClearType，但尚未证明与游戏 FreeType 覆盖率或 gamma 逐像素相等。
    // Retain the existing DWrite OUTLINE parameters; they avoid ClearType but do not establish pixel-identical FreeType coverage or gamma.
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

// [GameCSS] cdcommon_font.css:6-45 text-shadow:2px 2px 1px #181818；缓存模糊阴影后绘制原有正文。
// [GameCSS] cdcommon_font.css:6-45 text-shadow:2px 2px 1px #181818; draw a cached blurred shadow before the unchanged foreground.
void UiTheme::DrawTextShadowed(ID2D1RenderTarget* dc, const std::wstring& text,
                               IDWriteTextFormat* fmt, const D2D1_RECT_F& rect, ID2D1Brush* fg) const {
    if (!dc || !fmt || !fg || text.empty()) return;
    const auto len = static_cast<UINT32>(text.size());
    if (auto* layout = AcquireTextLayout(text, fmt, rect.right - rect.left, rect.bottom - rect.top)) {
        DrawTextShadowOnly(dc, text, fmt, rect, layout);
        dc->DrawTextLayout(D2D1::Point2F(rect.left, rect.top), layout, fg);
        layout->Release();
    }
}

// [GameCSS] cdcommon_font.css:6,26 的 2px 2px 1px #181818；编辑框可复用与命中测试相同的布局。
// [GameCSS] cdcommon_font.css:6,26 specify 2px 2px 1px #181818; editors may reuse the layout used for hit testing.
void UiTheme::DrawTextShadowOnly(ID2D1RenderTarget* dc, const std::wstring& text,
                                 IDWriteTextFormat* fmt, const D2D1_RECT_F& rect,
                                 IDWriteTextLayout* layout) const {
    if (!dc || !fmt || text.empty()) return;
    // [GameCSS] cdcommon_font.css:6 的 2px 偏移；资源失败时保留基础投影，正常路径使用原生九点阴影核。
    // [GameCSS] cdcommon_font.css:6 specifies a 2px offset; retain a basic shadow on resource failure, otherwise use the native nine-tap kernel.
    if (!DrawCachedTextMask(dc, text, fmt, rect, layout) && m_shadowBrush) {
        if (layout) {
            dc->DrawTextLayout(D2D1::Point2F(rect.left + 2.0f, rect.top + 2.0f), layout, m_shadowBrush);
        } else {
            dc->DrawText(text.c_str(), static_cast<UINT32>(text.size()), fmt,
                         D2D1::RectF(rect.left + 2.0f, rect.top + 2.0f, rect.right + 2.0f, rect.bottom + 2.0f),
                         m_shadowBrush);
        }
    }
}

// [GameCSS] templatecommon.css:366 .interaction-keyguide-text 的 1px 描边；[GameDXIL] font.dxil.txt:747-825 以九邻域最大值生成描边。
// [GameCSS] templatecommon.css:366 .interaction-keyguide-text uses a 1px stroke; [GameDXIL] font.dxil.txt:747-825 generates it from the nine-neighbor maximum.
void UiTheme::DrawTextStroked(ID2D1RenderTarget* dc, const std::wstring& text,
                              IDWriteTextFormat* fmt, const D2D1_RECT_F& rect,
                              ID2D1Brush* fg, bool shadow3) const {
    if (!dc || !fmt || !fg || text.empty()) return;
    const auto len = static_cast<UINT32>(text.size());
    // [GameEXE] PE 6B07E5E9 RVA 0x4401DF0/0x4401EB3 先提交阴影，再提交正文与描边；保留已验证的阴影核。
    // [GameEXE] PE 6B07E5E9 RVA 0x4401DF0/0x4401EB3 submit shadow before fill and stroke; preserve the verified shadow kernel.
    (void)shadow3;
    DrawTextShadowOnly(dc, text, fmt, rect);
    float fillColorAlpha = 1.0f;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> fillBrush;
    if (SUCCEEDED(fg->QueryInterface(IID_PPV_ARGS(fillBrush.GetAddressOf()))))
        fillColorAlpha = fillBrush->GetColor().a;
    // [GameDXIL] font.dxil.txt:886-899：单次描边层在正文下方，使贡献自然成为 (1-fillAlpha)*maxCoverage*strokeAlpha。
    // [GameDXIL] font.dxil.txt:886-899: one stroke layer below the fill yields (1-fillAlpha)*maxCoverage*strokeAlpha.
    if (!DrawCachedTextMask(dc, text, fmt, rect, nullptr, true, fillColorAlpha) && m_strokeBrush) {
        // 设备资源创建失败或非轴对齐变换才保留旧绘制回退，正常路径不会重复叠加四份描边。
        // Retain the old drawing fallback only for resource failures or non-axis-aligned transforms; the normal path does not alpha-over four stroke copies.
        static constexpr float kDirs[4][2] = { { -1.0f, 0.0f }, { 1.0f, 0.0f }, { 0.0f, -1.0f }, { 0.0f, 1.0f } };
        for (const auto& d : kDirs) {
            dc->DrawText(text.c_str(), len, fmt,
                         D2D1::RectF(rect.left + d[0], rect.top + d[1], rect.right + d[0], rect.bottom + d[1]),
                         m_strokeBrush);
        }
    }
    dc->DrawText(text.c_str(), len, fmt, rect, fg);
}

// 用 DWrite 布局测量文本宽度；创建布局失败时按每字符 16px 估算
// Measure text width with a DWrite layout; fall back to 16px per character when layout creation fails
IDWriteTextLayout* UiTheme::AcquireTextLayout(const std::wstring& text, IDWriteTextFormat* format, float width, float height) const {
    if (!format || !m_dwriteFactory) return nullptr;
    const auto align = format->GetTextAlignment();
    const auto paragraph = format->GetParagraphAlignment();
    const auto wrap = format->GetWordWrapping();
    for (auto& entry : m_layouts) {
        if (entry.format.Get() == format && entry.width == width && entry.height == height &&
            entry.align == align && entry.paragraph == paragraph && entry.wrap == wrap && entry.text == text) {
            entry.used = ++m_layoutClock;
            entry.layout->AddRef();
            return entry.layout.Get();
        }
    }
    LayoutEntry entry{};
    entry.text = text; entry.format = format; entry.width = width; entry.height = height;
    entry.align = align; entry.paragraph = paragraph; entry.wrap = wrap; entry.used = ++m_layoutClock;
    if (FAILED(m_dwriteFactory->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), format, width, height, &entry.layout))) return nullptr;
    auto* layout = entry.layout.Get();
    layout->AddRef();
    if (m_layouts.size() < 256) m_layouts.push_back(std::move(entry));
    else *std::min_element(m_layouts.begin(), m_layouts.end(), [](const auto& a, const auto& b) { return a.used < b.used; }) = std::move(entry);
    return layout;
}

// [GameCSS] cdcommon_font.css:6-45：使用实际字体排版度量，并共享缓存。
// [GameCSS] cdcommon_font.css:6-45: measure the actual font layout using the shared cache.
float UiTheme::MeasureTextWidth(const std::wstring& text, IDWriteTextFormat* fmt, float maxWidth) const {
    if (!m_dwriteFactory || !fmt || text.empty()) return 0.0f;
    IDWriteTextLayout* layout = AcquireTextLayout(text, fmt, maxWidth, 64.0f);
    if (!layout) return 0.0f;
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
