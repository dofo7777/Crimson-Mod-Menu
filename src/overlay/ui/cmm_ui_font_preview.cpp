#include "cmm_ui_font_preview.h"
#include "cmm_ui_text_shadow.h"
#include "../cmm_system_fonts.h"
#include "../cmm_font_loader.h"
#include "../../core/cmm_log.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace cmm::ui {
namespace {
using PreviewRenderer = FontPreviewPixels (*)(const FontPreviewRequest&);
#ifdef CMM_UNIT_TESTS
std::atomic<PreviewRenderer> g_renderer{nullptr};
#endif

// 位图上传失败后的最大重试次数与线性退避基准（毫秒）：第 n 次失败后等待 n 倍基准再重试
// Maximum bitmap-upload retry attempts and the linear backoff base (milliseconds): after the n-th
// failure the next retry waits n times the base
constexpr unsigned kMaxUploadAttempts = 5;
constexpr ULONGLONG kUploadRetryBackoffMs = 250;

std::string PreviewUtf8(const std::wstring& sample) {
    if (sample.empty()) return {};
    if (sample.size() > 4096) throw std::runtime_error("Font preview text exceeds bounds");
    const int length = static_cast<int>(sample.size());
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, sample.data(), length,
                                         nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) throw std::runtime_error("Invalid font preview text");
    std::string result(bytes, '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, sample.data(), length, result.data(), bytes, nullptr, nullptr))
        throw std::runtime_error("Font preview text conversion failed");
    return result;
}

// 按 UTF-8 字形簇位置换行，保留拉丁连字和从右向左文字的字形完整性。
// Wrap at UTF-8 shaping cluster boundaries, retaining ligatures and right-to-left glyph integrity.
size_t FitLine(std::string_view text, float width, const std::vector<rendering::PositionedGlyph>& glyphs) {
    if (glyphs.empty()) return text.size();
    std::vector<float> advance(text.size(), 0.f);
    std::vector<bool> begins(text.size(), false);
    for (const auto& glyph : glyphs) {
        if (glyph.cluster < advance.size()) {
            advance[glyph.cluster] += glyph.advance;
            begins[glyph.cluster] = true;
        }
    }
    float used = 0;
    size_t lastSpace = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        if (!begins[i]) continue;
        if (text[i] == ' ' || text[i] == '\t') lastSpace = i;
        used += advance[i];
        if (used > width && i > 0) return lastSpace > 0 ? lastSpace : i;
    }
    return text.size();
}

FontPreviewPixels RasterizeFontPreview(const FontPreviewRequest& request) {
    using rendering::NativeFont;
    std::vector<std::uint8_t> gameBytes;
    std::wstring family = request.family;
    const bool game = family == L"Game" || (family == L"Auto" && request.allowGameFont);
    if (game) FontLoader::Instance().CopyGameFontBytes(family, gameBytes, request.language);
    if (gameBytes.empty() && (family == L"Game" || family == L"Auto"))
        family = FontLoader::Instance().GetFallbackFontFamily(request.language);
    auto font = gameBytes.empty() ? OpenInstalledFont(family) : NativeFont::Open(std::move(gameBytes));
    if (!font) font = OpenInstalledFont(FontLoader::Instance().GetFallbackFontFamily(request.language));
    if (!font) font = OpenInstalledFont({});
    if (!font) throw std::runtime_error("Font preview face unavailable");

    // [GameCSS] cdcommon_font.css:10 .font-text-main 使用 24 逻辑像素和两像素阴影。
    // [GameCSS] cdcommon_font.css:10 .font-text-main uses a 24 logical pixel face and a two-pixel shadow offset.
    constexpr float fontSize = 24.f;
    constexpr float shadowOffset = 2.f;
    const float padX = std::ceil(4.f * request.scaleX);
    const float padY = std::ceil(4.f * request.scaleY);
    const float pixelWidth = std::ceil(request.width * request.scaleX) + 2 * padX + 1;
    const float pixelHeight = std::ceil(request.height * request.scaleY) + 2 * padY + 1;
    const float fontPixels = fontSize * request.scaleY;
    if (!std::isfinite(pixelWidth) || !std::isfinite(pixelHeight) || !std::isfinite(fontPixels) ||
        pixelWidth < 1 || pixelHeight < 1 || pixelWidth > 8192 || pixelHeight > 8192 ||
        pixelWidth * pixelHeight > 8 * 1024 * 1024 || fontPixels < 1 || fontPixels > 512)
        throw std::runtime_error("Font preview exceeds bitmap limits");

    FontPreviewPixels result;
    result.width = static_cast<UINT>(pixelWidth);
    result.height = static_cast<UINT>(pixelHeight);
    result.offsetX = -(padX + request.phaseX) / request.scaleX;
    result.offsetY = -(padY + request.phaseY) / request.scaleY;
    result.pixels.resize(size_t(result.width) * result.height * 4);
    const auto text = PreviewUtf8(request.sample);
    std::string_view remaining(text);
    const float stretchX = request.scaleX / request.scaleY;
    const float baseline0 = padY + request.phaseY + fontPixels;
    const float lineHeight = fontPixels * 1.25f;
    const int clipLeft = static_cast<int>(std::floor(padX + request.phaseX));
    const int clipTop = static_cast<int>(std::floor(padY + request.phaseY));
    const int clipRight = static_cast<int>(std::ceil(padX + request.phaseX + request.width * request.scaleX));
    const int clipBottom = static_cast<int>(std::ceil(padY + request.phaseY + request.height * request.scaleY));
    std::vector<rendering::PositionedGlyph> glyphs;
    // [GameCSS] cdcommon_font.css:10 .font-text-main 先合成正文覆盖率，整段共用一张阴影遮罩。
    // [GameCSS] cdcommon_font.css:10 .font-text-main combines body coverage into one mask for the preview shadow.
    std::vector<std::uint8_t> coverage(size_t(result.width) * result.height);
    auto paint = [&](const rendering::GlyphMask& mask, int left, int top) {
        const int width = static_cast<int>(std::ceil(mask.width * stretchX));
        const int x0 = (std::max)(clipLeft, left);
        const int y0 = (std::max)(clipTop, top);
        const int x1 = (std::min)(left + width, clipRight);
        const int y1 = (std::min)(top + static_cast<int>(mask.height), clipBottom);
        if (x0 >= x1 || y0 >= y1) return;
        for (int y = y0; y < y1; ++y) {
            auto* dst = coverage.data() + size_t(y) * result.width;
            for (int x = x0; x < x1; ++x) {
                const auto sourceX = (std::min)(mask.width - 1, static_cast<unsigned>((x - left) / stretchX));
                const unsigned alpha = mask.coverage[size_t(y-top) * mask.width + sourceX];
                dst[x] = static_cast<BYTE>(alpha + (dst[x] * (255 - alpha) + 127) / 255);
            }
        }
    };
    for (float baseline = baseline0; !remaining.empty() && baseline - fontPixels < float(clipBottom); baseline += lineHeight) {
        const auto breakAt = remaining.find_first_of("\r\n");
        auto line = remaining.substr(0, breakAt);
        if (!font->ShapeLine(line, fontPixels, glyphs)) throw std::runtime_error("Font preview shaping failed");
        const auto fit = FitLine(line, request.width * request.scaleY, glyphs);
        if (fit < line.size()) {
            line = line.substr(0, fit);
            if (!font->ShapeLine(line, fontPixels, glyphs)) throw std::runtime_error("Font preview wrap failed");
            remaining.remove_prefix(fit);
            while (!remaining.empty() && (remaining.front() == ' ' || remaining.front() == '\t')) remaining.remove_prefix(1);
        } else if (breakAt != std::string_view::npos) {
            const bool crlf = remaining[breakAt] == '\r' && breakAt + 1 < remaining.size() && remaining[breakAt+1] == '\n';
            remaining.remove_prefix(breakAt + (crlf ? 2 : 1));
        } else {
            remaining = {};
        }
        for (const auto& glyph : glyphs) {
            rendering::GlyphMask mask;
            if (!font->Rasterize(glyph.index, fontPixels, mask) || !mask.width || !mask.height) continue;
            const float x = padX + request.phaseX + (glyph.x + mask.left) * stretchX;
            const float y = baseline + glyph.y - mask.top;
            paint(mask, static_cast<int>(std::round(x)), static_cast<int>(std::round(y)));
        }
    }
    // [GameCSS] cdcommon_font.css:10 .font-text-main text-shadow 为 2px 2px 1px #181818，按设备缩放后线性采样。
    // [GameCSS] cdcommon_font.css:10 .font-text-main text-shadow: 2px 2px 1px #181818, sampled linearly at device scale.
    std::vector<std::uint8_t> shadow;
    if (!FilterGameTextShadowCoverage(coverage, result.width, result.height, request.scaleX, request.scaleY, shadow))
        throw std::runtime_error("Font preview shadow filtering failed");
    const float dx = shadowOffset * request.scaleX, dy = shadowOffset * request.scaleY;
    const auto ix = static_cast<UINT>(dx), iy = static_cast<UINT>(dy);
    const float fx = dx - ix, fy = dy - iy;
    for (UINT y = 0; y < result.height; ++y) {
        for (UINT x = 0; x < result.width; ++x) {
            const size_t i = size_t(y) * result.width + x;
            const unsigned body = coverage[i];
            unsigned behind = 0;
            if (x >= ix && y >= iy) {
                const size_t j = size_t(y - iy) * result.width + x - ix;
                const auto row = [&](size_t k) {
                    return shadow[k] * (1.f - fx) + (x > ix ? shadow[k - 1] * fx : 0.f);
                };
                const float alpha = row(j) * (1.f - fy) + (y > iy ? row(j - result.width) * fy : 0.f);
                behind = static_cast<unsigned>(std::lround(alpha * (255 - body) / 255.f));
            }
            auto* dst = result.pixels.data() + i * 4;
            dst[0] = dst[1] = dst[2] = static_cast<BYTE>(body + (24 * behind + 127) / 255);
            dst[3] = static_cast<BYTE>(body + behind);
        }
    }
    return result;
}
}

void DrawFontPreview(FontPreviewState& state, gfx::Surface* dc,
                     FontPreviewRequest request, const gfx::Rect& bounds, bool frozen) {
    if (!dc || request.width <= 0 || request.height <= 0) return;
    const gfx::Matrix transform = dc->GetTransform();
    float dpiX = 96, dpiY = 96;
    dc->GetDpi(&dpiX, &dpiY);
    request.scaleX = transform.m11 * dpiX / 96;
    request.scaleY = transform.m22 * dpiY / 96;
    if (!std::isfinite(request.scaleX) || !std::isfinite(request.scaleY) || request.scaleX <= 0 || request.scaleY <= 0) return;
    const float originX = (bounds.left * transform.m11 + transform.dx) * dpiX / 96;
    const float originY = (bounds.top * transform.m22 + transform.dy) * dpiY / 96;
    request.phaseX = originX - std::floor(originX);
    request.phaseY = originY - std::floor(originY);
    if (!frozen && request != state.request) { state = {}; state.request = request; }
    if (!frozen && !state.task) {
        PreviewRenderer render = &RasterizeFontPreview;
#ifdef CMM_UNIT_TESTS
        if (const auto substitute = g_renderer.load(std::memory_order_acquire)) render = substitute;
#endif
        state.task = SubmitBackgroundTask<FontPreviewPixels>(BackgroundLane::FontPreview, BackgroundApartment::Mta,
            [request, render] {
                try { return render(request); }
                catch (...) { LogWarn("Font preview could not be prepared"); throw; }
            });
    }
    if (state.target != dc) {
        state.target = dc;
        state.bitmap.Reset();
        state.uploadAttempted = false;
        state.uploadAttempts = 0;
        state.nextUploadTick = 0;
    }
    const auto* pixels = state.task ? state.task->Get() : nullptr;
    if (pixels && !state.uploadAttempted && state.uploadAttempts < kMaxUploadAttempts &&
        GetTickCount64() >= state.nextUploadTick) {
        // 仅在创建成功后标记已上传；失败时记录错误并按线性退避有限次重试，避免一次设备资源创建失败让预览永久空白
        // Mark uploaded only after successful creation; on failure log the error and retry a bounded number
        // of times with linear backoff so one device-resource failure does not leave the preview blank forever
        // 预览像素为预乘 BGRA，跨距固定为每像素四字节。
        // Preview pixels are premultiplied BGRA with a fixed four-byte pitch.
        if (dc->CreateBitmap(pixels->width, pixels->height, pixels->pixels.data(), pixels->width * 4, &state.bitmap)) {
            state.uploadAttempted = true;
        } else {
            ++state.uploadAttempts;
            state.nextUploadTick = GetTickCount64() + kUploadRetryBackoffMs * state.uploadAttempts;
            LogWarn("Font preview bitmap upload failed (attempt %u)", state.uploadAttempts);
        }
    }
    if (state.bitmap && pixels) {
        // [GameCSS] settingsview.css:35 .setting-desc-wrap：在原详情区域绘制已完成预览，保留阴影留边及模态层透明度。
        // [GameCSS] settingsview.css:35 .setting-desc-wrap: draw completed previews in the existing details region, preserving shadow padding and modal layer opacity.
        const float left = bounds.left + pixels->offsetX, top = bounds.top + pixels->offsetY;
        dc->DrawBitmap(state.bitmap.Get(), gfx::MakeRect(left, top, left + pixels->width / state.request.scaleX,
            top + pixels->height / state.request.scaleY), 1.0f);
    }
}

#ifdef CMM_UNIT_TESTS
void SetFontPreviewRendererForTests(PreviewRenderer render) { g_renderer.store(render, std::memory_order_release); }
#endif
}
