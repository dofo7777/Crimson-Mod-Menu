// 覆盖层图集资源加载与绘制：用 WIC 把 PNG 资源解码为 D2D 位图，并提供图集区域、平铺、染色与进度条绘制
// Overlay atlas loading and drawing: decode PNG resources to D2D bitmaps via WIC, plus atlas-region, tiled, tinted and gauge drawing
#include "cmm_overlay_assets.h"
#include "../resources/cmm_resource_ids.h"
#include "../core/cmm_log.h"

#include <wincodec.h>
#include <algorithm>
#include <cmath>

namespace cmm {

namespace {

// 安全释放 COM 指针并置空
// Safely release a COM pointer and null it out
template <typename T>
void SafeRelease(T** pp) {
    if (pp && *pp) {
        (*pp)->Release();
        *pp = nullptr;
    }
}

} // namespace

// 单例访问
// Singleton accessor
OverlayAssets& OverlayAssets::Instance() {
    static OverlayAssets s_instance;
    return s_instance;
}

// 从模块 RCDATA 资源加载图片并解码为 D2D 位图（WIC 管线：内存流、解码器、32bppPBGRA 转换、D2D 位图）
// Load an image from a module RCDATA resource and decode it to a D2D bitmap (WIC pipeline: memory stream, decoder, 32bppPBGRA convert, D2D bitmap)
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
    // 未显式传入模块时，解析出包含本代码的模块（UNCHANGED_REFCOUNT 不增加引用计数）
    // When no module is passed, resolve the module containing this code (UNCHANGED_REFCOUNT does not AddRef)
    if (!mod) {
        GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&OverlayAssets::Instance),
            &mod
        );
    }

    // 在模块中查找 RCDATA 资源
    // Find the RCDATA resource inside the module
    const HRSRC hRes = FindResourceW(mod, MAKEINTRESOURCEW(resourceId), RT_RCDATA);
    if (!hRes) {
        LogWarn("FindResourceW failed for resource %d (mod=0x%p, err=%lu)", resourceId, mod, GetLastError());
        return nullptr;
    }

    // 加载资源到内存
    // Load the resource into memory
    const HGLOBAL hLoaded = LoadResource(mod, hRes);
    if (!hLoaded) {
        LogWarn("LoadResource failed for resource %d (err=%lu)", resourceId, GetLastError());
        return nullptr;
    }

    // 取资源大小与锁定后的数据指针
    // Get the resource size and the locked data pointer
    const DWORD size = SizeofResource(mod, hRes);
    const void* pData = LockResource(hLoaded);
    if (!pData || size == 0) {
        LogWarn("LockResource failed or size=0 for resource %d (size=%lu)", resourceId, size);
        return nullptr;
    }

    // 用 WIC 内存流包装资源字节
    // Wrap the resource bytes in a WIC memory stream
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

    // 从流创建位图解码器
    // Create a bitmap decoder from the stream
    IWICBitmapDecoder* decoder = nullptr;
    hr = m_wicFactory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder);
    SafeRelease(&stream);
    if (FAILED(hr) || !decoder) {
        LogWarn("CreateDecoderFromStream failed: 0x%08X", hr);
        return nullptr;
    }

    // 取第 0 帧（PNG 只有一帧）
    // Get frame 0 (a PNG has a single frame)
    IWICBitmapFrameDecode* frame = nullptr;
    hr = decoder->GetFrame(0, &frame);
    SafeRelease(&decoder);
    if (FAILED(hr) || !frame) {
        LogWarn("GetFrame failed: 0x%08X", hr);
        return nullptr;
    }

    // 创建格式转换器，统一转成 D2D 要求的预乘 alpha 格式
    // Create a format converter to the premultiplied-alpha format D2D requires
    IWICFormatConverter* converter = nullptr;
    hr = m_wicFactory->CreateFormatConverter(&converter);
    if (FAILED(hr) || !converter) {
        LogWarn("CreateFormatConverter failed: 0x%08X", hr);
        SafeRelease(&frame);
        return nullptr;
    }

    // 转换为 32bppPBGRA（D2D 位图要求的预乘格式）
    // Convert to 32bppPBGRA (the premultiplied format D2D bitmaps require)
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

    // 由 WIC 位图创建 D2D 位图
    // Create the D2D bitmap from the WIC bitmap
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

// 加载全部图集位图与预裁剪平铺画刷
// Load all atlas bitmaps and pre-cropped tile brushes
bool OverlayAssets::LoadResources(ID2D1RenderTarget* dc, HMODULE module) {
    if (!dc) return false;

    // 先释放旧资源，保证重复调用安全
    // Release previous resources first so repeated calls are safe
    ReleaseResources();

    // 首次调用时创建 WIC 工厂
    // Create the WIC factory on first use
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
    // 未显式传入模块时，解析出包含本代码的模块
    // When no module is passed, resolve the module containing this code
    if (!mod) {
        GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&OverlayAssets::Instance),
            &mod
        );
    }

    // 13 个图集资源 ID，顺序必须与 AtlasId 枚举一致（下方 static_assert 校验）
    // 13 atlas resource IDs; the order must match the AtlasId enum (checked by the static_assert below)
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

    // 编译期校验：资源数组数量与 AtlasId::Count 一致
    // Compile-time check: resource array size matches AtlasId::Count
    static_assert(sizeof(resIds) / sizeof(resIds[0]) == static_cast<std::size_t>(AtlasId::Count));

    // 依次解码每个图集位图
    // Decode each atlas bitmap in turn
    for (std::size_t i = 0; i < m_atlases.size(); ++i) {
        m_atlases[i] = LoadBitmapFromResource(dc, mod, resIds[i]);
        if (!m_atlases[i]) {
            LogWarn("Failed to load atlas index %zu (res %d)", i, resIds[i]);
        }
    }

    // 预裁剪平铺小图块（噪点 / 斜纹 / 预乘材质），供 DrawTiled 使用
    // Pre-crop tiled tile bitmaps (noise / diagonal / premultiplied materials) for DrawTiled
    // 前 3 个：原样平铺（1 CSS px = 1 纹理 px）
    // First 3: tiled 1:1 (1 CSS px = 1 texture px)
    // 后 3 个：预乘 tile（CPU multiply），256 噪点在 CSS 中平铺 128px（.common-decoline-noise 128px），故 scale 0.5
    // Last 3: premultiplied tiles (CPU-side multiply); the 256px noise is tiled at 128px in CSS (.common-decoline-noise 128px), hence scale 0.5
    const SpriteId tileIds[kTileSlotCount] = {
        SpriteId::Pattern_Noise01,
        SpriteId::Pattern_Diagonal01Alpha,
        SpriteId::Pattern_Diagonal02,
        SpriteId::Tile_Noise_Dark,
        SpriteId::Tile_Noise_GaugeBack,
        SpriteId::Tile_Band_Diag
    };
    // 严格对齐 CSS background-size：
    // - Pattern_Diagonal01Alpha (60px 源图): itemlist.css:40 background-size: 30px 30px (scale 0.5), tint #f1e9da
    // - Pattern_Diagonal02 (60px 源图): itemlist.css:30 background-size: 64px 64px (scale 64/60), tint #f9d598
    // - Tile_Noise_Dark / GaugeBack (256px 源图): 128px (scale 0.5)
    // - Tile_Band_Diag (60px 源图): settingsview.css:77 background-size: 60px 60px (scale 1.0)
    const float tileScales[kTileSlotCount] = { 1.0f, 0.5f, 64.0f / 60.0f, 0.5f, 0.5f, 1.0f };
    for (std::size_t i = 0; i < kTileSlotCount; ++i) {
        const SpriteInfo info = GetSpriteInfo(tileIds[i]);
        if (tileIds[i] == SpriteId::Pattern_Diagonal01Alpha) {
            m_tiles[i] = CreateTintedTileBitmap(dc, info.atlas, info.rect,
                                                D2D1::ColorF(241.0f / 255.0f, 233.0f / 255.0f, 218.0f / 255.0f, 1.0f)); // #f1e9da
        } else if (tileIds[i] == SpriteId::Pattern_Diagonal02) {
            m_tiles[i] = CreateTintedTileBitmap(dc, info.atlas, info.rect,
                                                D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 1.0f)); // #f9d598
        } else {
            m_tiles[i] = CreateTileBitmap(dc, info.atlas, info.rect);
        }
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

void OverlayAssets::DrawAtlasRegion(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src, const D2D1_RECT_F& dest, float opacity) {
    if (!dc) return;
    const auto idx = static_cast<std::size_t>(atlas);
    if (idx >= m_atlases.size() || !m_atlases[idx]) return;
    dc->DrawBitmap(m_atlases[idx], dest, opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, &src);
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
