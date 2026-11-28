#include "cmm_ui_fourway.h"

namespace cmm::ui::shader {

bool FourWayBorderRenderer::Initialize(IWICImagingFactory* wic, HMODULE module, int resourceId) {
    Reset();
    if (!wic || !module) return false;
    const auto resource = FindResourceW(module, MAKEINTRESOURCEW(resourceId), RT_RCDATA);
    if (!resource) return false;
    const DWORD size = SizeofResource(module, resource);
    const auto loaded = LoadResource(module, resource);
    auto* bytes = loaded ? static_cast<BYTE*>(LockResource(loaded)) : nullptr;
    if (!bytes || !size) return false;
    Microsoft::WRL::ComPtr<IWICStream> stream;
    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(bytes, size)) ||
        FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                     nullptr, 0.0, WICBitmapPaletteTypeCustom)) ||
        FAILED(converter->GetSize(&m_noiseWidth, &m_noiseHeight))) return false;
    // [GameCSS] gamecommon.css:958-959；[GameMaterial] uimaterialparameters.xml:2：完整 material_noise_common，sRGB=false，仅取绿色。
    // [GameCSS] gamecommon.css:958-959; [GameMaterial] uimaterialparameters.xml:2: full material_noise_common, sRGB=false, green channel only.
    if (m_noiseWidth != 1024 || m_noiseHeight != 1024) return false;
    std::vector<std::uint8_t> pixels(std::size_t(m_noiseWidth) * m_noiseHeight * 4);
    if (FAILED(converter->CopyPixels(nullptr, m_noiseWidth * 4, static_cast<UINT>(pixels.size()), pixels.data()))) return false;
    m_green.resize(std::size_t(m_noiseWidth) * m_noiseHeight);
    for (std::size_t i = 0; i < m_green.size(); ++i) m_green[i] = pixels[i * 4 + 1];
    m_wic = wic;
    return true;
}

void FourWayBorderRenderer::Reset() {
    for (auto& cached : m_cache) cached = CachedBorder{};
    m_wic.Reset();
    m_green.clear();
    m_noiseWidth = m_noiseHeight = 0;
    m_clock = m_surfaceBuildCount = 0;
}

bool FourWayBorderRenderer::Draw(ID2D1RenderTarget* dc, const D2D1_RECT_F& bounds,
                                 float instanceOpacity, const FourWayMaskParams& params) {
    if (!dc || !m_wic || m_green.empty()) return false;
    D2D1_MATRIX_3X2_F world{};
    dc->GetTransform(&world);
    float dpiX = 96.0f, dpiY = 96.0f;
    dc->GetDpi(&dpiX, &dpiY);
    const auto buffer = dc->GetPixelSize();
    if (!buffer.width || !buffer.height || dpiX <= 0.0f || dpiY <= 0.0f) return false;
    const auto physical = D2D1::Matrix3x2F(world._11, world._12, world._21, world._22, world._31, world._32)
        * D2D1::Matrix3x2F::Scale(dpiX / 96.0f, dpiY / 96.0f);
    const std::array<D2D1_POINT_2F, 4> corners{{
        physical.TransformPoint(D2D1::Point2F(bounds.left, bounds.top)),
        physical.TransformPoint(D2D1::Point2F(bounds.right, bounds.top)),
        physical.TransformPoint(D2D1::Point2F(bounds.right, bounds.bottom)),
        physical.TransformPoint(D2D1::Point2F(bounds.left, bounds.bottom))
    }};
    float left = corners[0].x, top = corners[0].y, right = left, bottom = top;
    for (const auto& p : corners) {
        left = std::min(left, p.x); top = std::min(top, p.y);
        right = std::max(right, p.x); bottom = std::max(bottom, p.y);
    }
    const auto screenBounds = D2D1::RectF(left, top, right, bottom);
    left = std::clamp(std::floor(left) - 1.0f, 0.0f, static_cast<float>(buffer.width));
    top = std::clamp(std::floor(top) - 1.0f, 0.0f, static_cast<float>(buffer.height));
    right = std::clamp(std::ceil(right) + 1.0f, 0.0f, static_cast<float>(buffer.width));
    bottom = std::clamp(std::ceil(bottom) + 1.0f, 0.0f, static_cast<float>(buffer.height));
    if (right <= left || bottom <= top) return true;
    const UINT width = static_cast<UINT>(right - left), height = static_cast<UINT>(bottom - top);
    const std::array<float, 14> key{{bounds.left, bounds.top, bounds.right, bounds.bottom,
        world._11, world._12, world._21, world._22, world._31, world._32,
        static_cast<float>(buffer.width), static_cast<float>(buffer.height), dpiX, dpiY}};
    auto slot = std::find_if(m_cache.begin(), m_cache.end(), [&](const auto& entry) {
        return entry.valid && entry.target == dc && entry.geometryKey == key;
    });
    if (slot == m_cache.end()) slot = std::min_element(m_cache.begin(), m_cache.end(),
        [](const auto& a, const auto& b) { return a.used < b.used; });
    auto& cached = *slot;
    cached.used = ++m_clock;
    if (cached.target != dc || cached.width != width || cached.height != height ||
        !cached.coverage || !cached.scratch || !cached.white || !cached.output) {
        cached.valid = false;
        cached.target = nullptr; cached.width = cached.height = 0;
        cached.output.Reset(); cached.white.Reset(); cached.scratch.Reset(); cached.coverage.Reset();
        Microsoft::WRL::ComPtr<ID2D1Factory> factory;
        dc->GetFactory(&factory);
        const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        if (FAILED(m_wic->CreateBitmap(width, height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &cached.coverage)) ||
            FAILED(factory->CreateWicBitmapRenderTarget(cached.coverage.Get(), props, &cached.scratch)) ||
            FAILED(cached.scratch->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &cached.white)) ||
            FAILED(dc->CreateBitmap(D2D1::SizeU(width, height), nullptr, 0,
                D2D1::BitmapProperties(props.pixelFormat, 96.0f, 96.0f), &cached.output))) return false;
        cached.target = dc; cached.width = width; cached.height = height;
        ++m_surfaceBuildCount;
        cached.coveragePixels.resize(std::size_t(width) * height * 4);
        cached.pixels.resize(cached.coveragePixels.size());
        cached.coverageValues.resize(std::size_t(width) * height);
        cached.removal.resize(std::size_t(width) * height);
    }
    const bool geometryChanged = !cached.valid || key != cached.geometryKey;
    const bool noiseChanged = geometryChanged || !(params == cached.params);
    if (geometryChanged) {
        // [GameCSS] templatecommon.css:1514；[GameDXIL] fourway.dxil.txt:1632-1668：常规等比视口使用原生 2px AA，不能用 D2D 全覆盖描边替代。
        // [GameCSS] templatecommon.css:1514; [GameDXIL] fourway.dxil.txt:1632-1668: use native 2px AA for the uniform viewport, not a fully covered D2D stroke.
        const bool nativeCoverage = physical._12 == 0.0f && physical._21 == 0.0f && physical._11 > 0.0f &&
            physical._11 == physical._22 && bounds.right - bounds.left >= 4.0f && bounds.bottom - bounds.top >= 4.0f;
        if (nativeCoverage) {
            for (UINT y = 0; y < height; ++y) for (UINT x = 0; x < width; ++x) {
                cached.coverageValues[std::size_t(y) * width + x] = SampleNativeFocusBorderCoverage(
                    screenBounds, left + x + 0.5f, top + y + 0.5f, physical._11);
            }
        } else {
            cached.scratch->BeginDraw();
            cached.scratch->Clear(D2D1::ColorF(0, 0, 0, 0));
            cached.scratch->SetTransform(physical * D2D1::Matrix3x2F::Translation(-left, -top));
            // [GameCSS] templatecommon.css:1514：border-box 4px、外圆角 3px；描边中心内缩 2px，中心圆角 1px。
            // [GameCSS] templatecommon.css:1514: 4px border-box, outer radius 3px; inset the stroke center 2px with center radius 1px.
            // 非等比、旋转与微小节点保留 D2D 回退；这些路径不宣称与原生覆盖率完全一致。
            // Keep D2D fallback for nonuniform, rotated and tiny nodes; those paths do not claim native coverage equivalence.
            const auto center = D2D1::RectF(bounds.left + 2.0f, bounds.top + 2.0f, bounds.right - 2.0f, bounds.bottom - 2.0f);
            cached.scratch->DrawRoundedRectangle(D2D1::RoundedRect(center, 1.0f, 1.0f), cached.white.Get(), 4.0f);
            if (FAILED(cached.scratch->EndDraw()) || FAILED(cached.coverage->CopyPixels(nullptr, width * 4,
                static_cast<UINT>(cached.coveragePixels.size()), cached.coveragePixels.data()))) { cached.valid = false; return false; }
            for (std::size_t i = 0; i < cached.coverageValues.size(); ++i)
                cached.coverageValues[i] = cached.coveragePixels[i * 4 + 3] / 255.0f;
        }
    }
    if (noiseChanged) {
        // [GameCSS] gamecommon.css:960 _useScreenUV:1；[DXIL] fourway.dxil.txt:2748-2752：使用完整 buffer 像素中心，不减逻辑容器原点。
        // [GameCSS] gamecommon.css:960 _useScreenUV:1; [DXIL] fourway.dxil.txt:2748-2752: use full-buffer pixel centers without subtracting the logical container origin.
        for (UINT y = 0; y < height; ++y) for (UINT x = 0; x < width; ++x) {
            const auto i = std::size_t(y) * width + x;
            cached.removal[i] = cached.coverageValues[i] > 0.0f ? SampleFourWayRemoval(Noise(),
                (left + x + 0.5f) / buffer.width, (top + y + 0.5f) / buffer.height, params) : 0.0f;
        }
    }
    if (noiseChanged || instanceOpacity != cached.opacity) {
        for (std::size_t i = 0; i < cached.removal.size(); ++i) {
            const float a = ComposeFourWayAlpha(cached.coverageValues[i],
                instanceOpacity, cached.removal[i], params.originalMaskRatio);
            // [GameCSS] templatecommon.css:1514 #f9d598；最终结果仅预乘一次，不再额外乘动画透明度。
            // [GameCSS] templatecommon.css:1514 #f9d598; premultiply the final result once, without multiplying animation opacity again.
            cached.pixels[i * 4] = static_cast<std::uint8_t>(std::lround(152.0f * a));
            cached.pixels[i * 4 + 1] = static_cast<std::uint8_t>(std::lround(213.0f * a));
            cached.pixels[i * 4 + 2] = static_cast<std::uint8_t>(std::lround(249.0f * a));
            cached.pixels[i * 4 + 3] = static_cast<std::uint8_t>(std::lround(255.0f * a));
        }
        if (FAILED(cached.output->CopyFromMemory(nullptr, cached.pixels.data(), width * 4))) { cached.valid = false; return false; }
        cached.geometryKey = key; cached.params = params; cached.opacity = instanceOpacity; cached.valid = true;
    }
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    const auto dest = D2D1::RectF(left * 96.0f / dpiX, top * 96.0f / dpiY,
                                right * 96.0f / dpiX, bottom * 96.0f / dpiY);
    dc->DrawBitmap(cached.output.Get(), dest, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    dc->SetTransform(world);
    return true;
}

}
