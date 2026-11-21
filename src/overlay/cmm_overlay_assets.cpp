#include "cmm_overlay_assets.h"
#include "../resources/cmm_resource_ids.h"
#include "../core/cmm_log.h"

#include <wincodec.h>
#include <algorithm>
#include <cmath>

namespace cmm {

namespace {

template <typename T>
void SafeRelease(T** pp) {
    if (pp && *pp) {
        (*pp)->Release();
        *pp = nullptr;
    }
}

} // namespace

OverlayAssets& OverlayAssets::Instance() {
    static OverlayAssets s_instance;
    return s_instance;
}

ID2D1Bitmap* OverlayAssets::LoadBitmapFromResource(ID2D1RenderTarget* dc, HMODULE module, int resourceId) {
    if (!dc) {
        LogWarn("LoadBitmapFromResource: dc is null");
        return nullptr;
    }
    if (!m_wicFactory) {
        LogWarn("LoadBitmapFromResource: m_wicFactory is null");
        return nullptr;
    }

    HMODULE mod = module;
    if (!mod) {
        GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&OverlayAssets::Instance),
            &mod
        );
    }

    const HRSRC hRes = FindResourceW(mod, MAKEINTRESOURCEW(resourceId), RT_RCDATA);
    if (!hRes) {
        LogWarn("FindResourceW failed for resource %d (mod=0x%p, err=%lu)", resourceId, mod, GetLastError());
        return nullptr;
    }

    const HGLOBAL hLoaded = LoadResource(mod, hRes);
    if (!hLoaded) {
        LogWarn("LoadResource failed for resource %d (err=%lu)", resourceId, GetLastError());
        return nullptr;
    }

    const DWORD size = SizeofResource(mod, hRes);
    const void* pData = LockResource(hLoaded);
    if (!pData || size == 0) {
        LogWarn("LockResource failed or size=0 for resource %d (size=%lu)", resourceId, size);
        return nullptr;
    }

    IWICStream* stream = nullptr;
    HRESULT hr = m_wicFactory->CreateStream(&stream);
    if (FAILED(hr) || !stream) {
        LogWarn("CreateStream failed: 0x%08X", hr);
        return nullptr;
    }

    hr = stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<void*>(pData)), size);
    if (FAILED(hr)) {
        LogWarn("InitializeFromMemory failed: 0x%08X", hr);
        SafeRelease(&stream);
        return nullptr;
    }

    IWICBitmapDecoder* decoder = nullptr;
    hr = m_wicFactory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder);
    SafeRelease(&stream);
    if (FAILED(hr) || !decoder) {
        LogWarn("CreateDecoderFromStream failed: 0x%08X", hr);
        return nullptr;
    }

    IWICBitmapFrameDecode* frame = nullptr;
    hr = decoder->GetFrame(0, &frame);
    SafeRelease(&decoder);
    if (FAILED(hr) || !frame) {
        LogWarn("GetFrame failed: 0x%08X", hr);
        return nullptr;
    }

    IWICFormatConverter* converter = nullptr;
    hr = m_wicFactory->CreateFormatConverter(&converter);
    if (FAILED(hr) || !converter) {
        LogWarn("CreateFormatConverter failed: 0x%08X", hr);
        SafeRelease(&frame);
        return nullptr;
    }

    hr = converter->Initialize(
        frame,
        GUID_WICPixelFormat32bppPBGRA,
        WICBitmapDitherTypeNone,
        nullptr,
        0.0f,
        WICBitmapPaletteTypeCustom
    );
    SafeRelease(&frame);
    if (FAILED(hr)) {
        LogWarn("converter Initialize failed: 0x%08X", hr);
        SafeRelease(&converter);
        return nullptr;
    }

    ID2D1Bitmap* bitmap = nullptr;
    hr = dc->CreateBitmapFromWicBitmap(converter, nullptr, &bitmap);
    SafeRelease(&converter);
    if (FAILED(hr) || !bitmap) {
        LogWarn("CreateBitmapFromWicBitmap failed: 0x%08X", hr);
        return nullptr;
    }

    LogInfo("Loaded atlas resource %d successfully (%ux%u)", resourceId, bitmap->GetPixelSize().width, bitmap->GetPixelSize().height);
    return bitmap;
}

bool OverlayAssets::LoadResources(ID2D1RenderTarget* dc, HMODULE module) {
    if (!dc) return false;

    ReleaseResources();

    if (!m_wicFactory) {
        HRESULT hr = CoCreateInstance(
            CLSID_WICImagingFactory,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&m_wicFactory)
        );
        if (FAILED(hr) || !m_wicFactory) {
            LogWarn("CoCreateInstance WICImagingFactory failed: 0x%08X", hr);
            return false;
        }
    }

    HMODULE mod = module;
    if (!mod) {
        GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&OverlayAssets::Instance),
            &mod
        );
    }

    const int resIds[] = {
        IDR_TEX_COMMON_BG_00,
        IDR_TEX_KEYGUIDE_00,
        IDR_TEX_KEYGUIDE_01,
        IDR_TEX_ICON_COMMON_00,
        IDR_TEX_ITEMSLOT_00,
        IDR_TEX_PATTERN_00,
        IDR_TEX_MAINMENU_DIMMED,
        IDR_TEX_CURSOR_DEFAULT,
        IDR_TEX_COMMON_00,
        IDR_TEX_NOISE_DARK,
        IDR_TEX_NOISE_GAUGEBACK,
        IDR_TEX_DIAG_BAND,
        IDR_TEX_INK_ROW
    };

    static_assert(sizeof(resIds) / sizeof(resIds[0]) == static_cast<std::size_t>(AtlasId::Count));

    for (std::size_t i = 0; i < m_atlases.size(); ++i) {
        m_atlases[i] = LoadBitmapFromResource(dc, mod, resIds[i]);
        if (!m_atlases[i]) {
            LogWarn("Failed to load atlas index %zu (res %d)", i, resIds[i]);
        }
    }

    // 预裁剪平铺小图块（噪点 / 斜纹 / 预乘材质），供 DrawTiled 使用
    // 前 3 个：原样平铺（1 CSS px = 1 纹理 px）
    // 后 3 个：预乘 tile（CPU multiply），256 噪点在 CSS 中平铺 128px（.common-decoline-noise 128px），故 scale 0.5
    const SpriteId tileIds[kTileSlotCount] = {
        SpriteId::Pattern_Noise01,
        SpriteId::Pattern_Diagonal01Alpha,
        SpriteId::Pattern_Diagonal02,
        SpriteId::Tile_Noise_Dark,
        SpriteId::Tile_Noise_GaugeBack,
        SpriteId::Tile_Band_Diag
    };
    const float tileScales[kTileSlotCount] = { 1.0f, 1.0f, 1.0f, 0.5f, 0.5f, 1.0f };
    for (std::size_t i = 0; i < kTileSlotCount; ++i) {
        const SpriteInfo info = GetSpriteInfo(tileIds[i]);
        m_tiles[i] = CreateTileBitmap(dc, info.atlas, info.rect);
        if (m_tiles[i]) {
            m_tileBrushes[i] = nullptr;
            dc->CreateBitmapBrush(m_tiles[i], &m_tileBrushes[i]);
            if (m_tileBrushes[i]) {
                m_tileBrushes[i]->SetExtendModeX(D2D1_EXTEND_MODE_WRAP);
                m_tileBrushes[i]->SetExtendModeY(D2D1_EXTEND_MODE_WRAP);
                m_tileBrushes[i]->SetInterpolationMode(D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                if (i < std::size(tileScales) && tileScales[i] != 1.0f) {
                    m_tileBrushes[i]->SetTransform(D2D1::Matrix3x2F::Scale(tileScales[i], tileScales[i]));
                }
            }
        }
    }

    // 预生成页签激活半圆斜纹暖金平铺画刷（tabbar.css: diagonal_01_alpha × #ffe7c4, background-size 35px）
    {
        const SpriteInfo dinfo = GetSpriteInfo(SpriteId::Pattern_Diagonal01Alpha);
        m_tabGlowTile = CreateTintedTileBitmap(dc, dinfo.atlas, dinfo.rect,
                                               D2D1::ColorF(1.0f, 231.0f / 255.0f, 196.0f / 255.0f, 1.0f));
        if (m_tabGlowTile) {
            dc->CreateBitmapBrush(m_tabGlowTile, &m_tabGlowBrush);
            if (m_tabGlowBrush) {
                m_tabGlowBrush->SetExtendModeX(D2D1_EXTEND_MODE_WRAP);
                m_tabGlowBrush->SetExtendModeY(D2D1_EXTEND_MODE_WRAP);
                m_tabGlowBrush->SetInterpolationMode(D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                const float sc = 35.0f / std::max(1.0f, dinfo.rect.right - dinfo.rect.left);
                m_tabGlowBrush->SetTransform(D2D1::Matrix3x2F::Scale(sc, sc));
            }
        }
    }

    // 设置行水墨边缘遮罩（ItemSlot00 y=1..158，无左渐隐，用于斜纹带/悬停/聚焦的光照轮廓裁剪）
    m_inkMaskBitmap = CreateTileBitmap(dc, AtlasId::ItemSlot00, D2D1::RectF(1.0f, 1.0f, 1001.0f, 158.0f));
    if (m_inkMaskBitmap) {
        dc->CreateBitmapBrush(m_inkMaskBitmap, &m_inkMaskBrush);
        if (m_inkMaskBrush) {
            m_inkMaskBrush->SetExtendModeX(D2D1_EXTEND_MODE_CLAMP);
            m_inkMaskBrush->SetExtendModeY(D2D1_EXTEND_MODE_CLAMP);
            m_inkMaskBrush->SetInterpolationMode(D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
    }

    // 顶部页签半圆光晕遮罩（CommonBg_CircleHalf01: 254x127）
    const SpriteInfo halfInfo = GetSpriteInfo(SpriteId::CommonBg_CircleHalf01);
    m_circleHalfMaskBitmap = CreateTileBitmap(dc, halfInfo.atlas, halfInfo.rect);
    if (m_circleHalfMaskBitmap) {
        dc->CreateBitmapBrush(m_circleHalfMaskBitmap, &m_circleHalfMaskBrush);
        if (m_circleHalfMaskBrush) {
            m_circleHalfMaskBrush->SetExtendModeX(D2D1_EXTEND_MODE_CLAMP);
            m_circleHalfMaskBrush->SetExtendModeY(D2D1_EXTEND_MODE_CLAMP);
            m_circleHalfMaskBrush->SetInterpolationMode(D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
    }

    m_initialized = true;
    return true;
}

ID2D1Bitmap* OverlayAssets::CreateTintedTileBitmap(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src, D2D1_COLOR_F tint) {
    const auto idx = static_cast<std::size_t>(atlas);
    if (!dc || idx >= m_atlases.size() || !m_atlases[idx]) return nullptr;
    const float tw = src.right - src.left;
    const float th = src.bottom - src.top;
    if (tw < 1.0f || th < 1.0f) return nullptr;

    ID2D1BitmapRenderTarget* rt = nullptr;
    const D2D1_SIZE_F desired = D2D1::SizeF(tw, th);
    if (FAILED(dc->CreateCompatibleRenderTarget(&desired, nullptr, nullptr,
                                                 D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS_NONE, &rt)) || !rt) {
        return nullptr;
    }
    ID2D1SolidColorBrush* brush = nullptr;
    rt->CreateSolidColorBrush(tint, &brush);
    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    if (brush) {
        rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
        const D2D1_RECT_F dst = D2D1::RectF(0.0f, 0.0f, tw, th);
        rt->FillOpacityMask(m_atlases[idx], brush, D2D1_OPACITY_MASK_CONTENT_GRAPHICS, &dst, &src);
        brush->Release();
    }
    rt->EndDraw();
    ID2D1Bitmap* tile = nullptr;
    rt->GetBitmap(&tile);
    rt->Release();
    return tile;
}

ID2D1Bitmap* OverlayAssets::CreateTileBitmap(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src) {
    const auto idx = static_cast<std::size_t>(atlas);
    if (!dc || idx >= m_atlases.size() || !m_atlases[idx]) return nullptr;
    const float tw = src.right - src.left;
    const float th = src.bottom - src.top;
    if (tw < 1.0f || th < 1.0f) return nullptr;

    // 创建同尺寸的兼容位图渲染目标，把图集子图画进去即得到平铺小图块
    ID2D1BitmapRenderTarget* rt = nullptr;
    const D2D1_SIZE_F desired = D2D1::SizeF(tw, th);
    if (FAILED(dc->CreateCompatibleRenderTarget(&desired, nullptr, nullptr,
                                                 D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS_NONE, &rt)) || !rt) {
        return nullptr;
    }
    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    rt->DrawBitmap(m_atlases[idx], D2D1::RectF(0.0f, 0.0f, tw, th), 1.0f,
                   D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, &src);
    rt->EndDraw();
    ID2D1Bitmap* tile = nullptr;
    rt->GetBitmap(&tile);
    rt->Release();
    return tile;
}

void OverlayAssets::ReleaseResources() {
    SafeRelease(&m_circleHalfMaskBrush);
    SafeRelease(&m_circleHalfMaskBitmap);
    SafeRelease(&m_inkMaskBrush);
    SafeRelease(&m_inkMaskBitmap);
    for (ID2D1Bitmap*& bmp : m_atlases) {
        SafeRelease(&bmp);
    }
    SafeRelease(&m_tabGlowBrush);
    SafeRelease(&m_tabGlowTile);
    for (ID2D1BitmapBrush*& b : m_tileBrushes) {
        SafeRelease(&b);
    }
    for (ID2D1Bitmap*& bmp : m_tiles) {
        SafeRelease(&bmp);
    }
    SafeRelease(&m_wicFactory);
    m_initialized = false;
}

ID2D1BitmapBrush* OverlayAssets::GetInkMaskBrush(const D2D1_RECT_F& dest) {
    if (!m_inkMaskBrush || dest.right <= dest.left || dest.bottom <= dest.top) return nullptr;
    const float sx = (dest.right - dest.left) / 1000.0f;
    const float sy = (dest.bottom - dest.top) / 157.0f;
    m_inkMaskBrush->SetTransform(
        D2D1::Matrix3x2F::Scale(sx, sy) * D2D1::Matrix3x2F::Translation(dest.left, dest.top));
    return m_inkMaskBrush;
}

ID2D1BitmapBrush* OverlayAssets::GetCircleHalfMaskBrush(const D2D1_RECT_F& dest) {
    if (!m_circleHalfMaskBrush || dest.right <= dest.left || dest.bottom <= dest.top) return nullptr;
    const float sx = (dest.right - dest.left) / 254.0f;
    const float sy = (dest.bottom - dest.top) / 127.0f;
    m_circleHalfMaskBrush->SetTransform(
        D2D1::Matrix3x2F::Scale(sx, sy) * D2D1::Matrix3x2F::Translation(dest.left, dest.top));
    return m_circleHalfMaskBrush;
}

void OverlayAssets::DrawAtlasRegion(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src, const D2D1_RECT_F& dest, float opacity) {
    if (!dc) return;
    const auto idx = static_cast<std::size_t>(atlas);
    if (idx >= m_atlases.size() || !m_atlases[idx]) return;
    dc->DrawBitmap(m_atlases[idx], dest, opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, &src);
}

void OverlayAssets::DrawAtlasRegionTinted(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src, const D2D1_RECT_F& dest, ID2D1Brush* tint) {
    if (!dc || !tint) return;
    const auto idx = static_cast<std::size_t>(atlas);
    if (idx >= m_atlases.size() || !m_atlases[idx]) return;
    const D2D1_ANTIALIAS_MODE prev = dc->GetAntialiasMode();
    dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED); // FillOpacityMask 要求非抗锯齿模式
    dc->FillOpacityMask(m_atlases[idx], tint, D2D1_OPACITY_MASK_CONTENT_GRAPHICS, &dest, &src);
    dc->SetAntialiasMode(prev);
}

void OverlayAssets::DrawTiled(ID2D1RenderTarget* dc, SpriteId tile, const D2D1_RECT_F& dest, float opacity) {
    if (!dc) return;
    int slot = -1;
    switch (tile) {
        case SpriteId::Pattern_Noise01:         slot = 0; break;
        case SpriteId::Pattern_Diagonal01Alpha: slot = 1; break;
        case SpriteId::Pattern_Diagonal02:      slot = 2; break;
        case SpriteId::Tile_Noise_Dark:         slot = 3; break;
        case SpriteId::Tile_Noise_GaugeBack:    slot = 4; break;
        case SpriteId::Tile_Band_Diag:          slot = 5; break;
        default: return;
    }
    if (slot < 0 || static_cast<std::size_t>(slot) >= kTileSlotCount) return;
    ID2D1BitmapBrush* brush = m_tileBrushes[slot];
    if (!brush) return;
    const float old = brush->GetOpacity();
    brush->SetOpacity(old * opacity);
    dc->FillRectangle(dest, brush);
    brush->SetOpacity(old);
}

void OverlayAssets::DrawSprite(ID2D1RenderTarget* dc, SpriteId id, const D2D1_RECT_F& dest, float opacity) {
    if (!dc || id == SpriteId::None) return;
    const SpriteInfo info = GetSpriteInfo(id);
    const auto atlasIdx = static_cast<std::size_t>(info.atlas);
    if (atlasIdx >= m_atlases.size() || !m_atlases[atlasIdx]) return;

    dc->DrawBitmap(
        m_atlases[atlasIdx],
        dest,
        opacity,
        D2D1_BITMAP_INTERPOLATION_MODE_LINEAR,
        &info.rect
    );
}

void OverlayAssets::DrawSpriteTinted(ID2D1RenderTarget* dc, SpriteId id, const D2D1_RECT_F& dest, ID2D1Brush* tint) {
    if (!dc || !tint || id == SpriteId::None) return;
    const SpriteInfo info = GetSpriteInfo(id);
    const auto idx = static_cast<std::size_t>(info.atlas);
    if (idx >= m_atlases.size() || !m_atlases[idx]) return;
    const D2D1_ANTIALIAS_MODE prev = dc->GetAntialiasMode();
    dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED); // FillOpacityMask 要求非抗锯齿模式
    dc->FillOpacityMask(m_atlases[idx], tint, D2D1_OPACITY_MASK_CONTENT_GRAPHICS, &dest, &info.rect);
    dc->SetAntialiasMode(prev);
}


void OverlayAssets::DrawDecoLine(ID2D1RenderTarget* dc, const D2D1_RECT_F& dest, float opacity) {
    if (!dc) return;
    DrawSprite(dc, SpriteId::CommonBg_DecoGradientRight01, dest, opacity);
}

void OverlayAssets::DrawSliderTrack(
    ID2D1RenderTarget* dc,
    const D2D1_RECT_F& dest,
    float progress,
    ID2D1SolidColorBrush* fillBrush,
    ID2D1SolidColorBrush* trackBrush
) {
    if (!dc) return;

    progress = std::clamp(progress, 0.0f, 1.0f);
    const float cy = (dest.top + dest.bottom) * 0.5f;
    const float trackH = 2.0f; // cdcommon.css .builtin_range_track: height 2px #999

    // 轨道
    if (trackBrush) {
        dc->FillRectangle(D2D1::RectF(dest.left, cy - trackH * 0.5f, dest.right, cy + trackH * 0.5f), trackBrush);
    }

    // 进度填充（左段稍亮）
    if (progress > 0.001f && fillBrush) {
        dc->FillRectangle(D2D1::RectF(dest.left, cy - trackH * 0.5f, dest.left + (dest.right - dest.left) * progress, cy + trackH * 0.5f), fillBrush);
    }

    // 滑块：.builtin_range_thumb 20x14 #f19408 radius 3px
    if (fillBrush) {
        const float thumbW = 20.0f;
        const float thumbH = 14.0f;
        const float thumbX = dest.left + (dest.right - dest.left) * progress - thumbW * 0.5f;
        dc->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(thumbX, cy - thumbH * 0.5f, thumbX + thumbW, cy + thumbH * 0.5f), 3.0f, 3.0f),
            fillBrush);
    }
}

void OverlayAssets::DrawGauge(
    ID2D1RenderTarget* dc,
    const D2D1_RECT_F& dest,
    float progress,
    ID2D1SolidColorBrush* fillBrush,
    ID2D1SolidColorBrush* borderBrush,
    ID2D1SolidColorBrush* backBrush
) {
    if (!dc) return;
    (void)fillBrush;
    (void)backBrush;
    progress = std::clamp(progress, 0.0f, 1.0f);

    const float w = dest.right - dest.left;
    if (w <= 0.0f) return;

    // 严格对齐 gauge.css：.common-gauge-bar-wrap height:5px; .common-gauge-bar-back border:1px solid #6c6c6c (border-box)
    // 像素对齐避免半像素模糊
    const float left   = std::floor(dest.left);
    const float right  = std::floor(dest.right);
    const float top    = std::floor(dest.top);
    const float bottom = top + 5.0f;
    const D2D1_RECT_F outer = D2D1::RectF(left, top, right, bottom);
    const D2D1_RECT_F inner = D2D1::RectF(left + 1.0f, top + 1.0f, right - 1.0f, bottom - 1.0f);
    if (borderBrush) dc->FillRectangle(outer, borderBrush);
    DrawTiled(dc, SpriteId::Tile_Noise_GaugeBack, inner, 1.0f);

    // .common-gauge-bar-front：#f3f0e1 噪点填充
    if (progress > 0.0f) {
        const float fillW = std::floor((inner.right - inner.left) * progress);
        if (fillW > 0.0f) {
            const D2D1_RECT_F front = D2D1::RectF(inner.left, inner.top, inner.left + fillW, inner.bottom);
            if (fillBrush) dc->FillRectangle(front, fillBrush);
            DrawTiled(dc, SpriteId::Pattern_Noise01, front, 0.16f);
        }
    }

    // .common-slider-gauge-bar-sub-tip：cd_common_slider_cursor00 11x19，垂直居中于 5px 轨
    const float cx = std::floor(left + (right - left) * progress);
    const float cursorTop = std::floor(top - 7.0f);
    DrawSprite(dc, SpriteId::Common00_SliderCursor, D2D1::RectF(cx - 5.0f, cursorTop, cx + 6.0f, cursorTop + 19.0f), 1.0f);
}

} // namespace cmm
