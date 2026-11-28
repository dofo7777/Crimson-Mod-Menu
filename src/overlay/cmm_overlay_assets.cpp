// 覆盖层图集资源加载与绘制：用 WIC 把 PNG 资源解码为 D2D 位图，并提供图集区域、平铺、染色与进度条绘制
// Overlay atlas loading and drawing: decode PNG resources to D2D bitmaps via WIC, plus atlas-region, tiled, tinted and gauge drawing
#include "cmm_overlay_assets.h"
#include "../resources/cmm_resource_ids.h"
#include "../core/cmm_log.h"

#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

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

    // 若当前渲染目标下的资源已加载过，直接返回避免重复解码
    // If resources are already loaded on the same render target, return immediately to avoid re-decoding
    if (m_initialized && m_loadedDc == dc) {
        return true;
    }

    // 渲染目标切换时先释放旧资源
    // Release previous resources when switching render targets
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
    // 平铺槽位顺序：与 DrawTiled 内的 slot 映射一一对应
    // Tile slot order: matches the slot mapping inside DrawTiled one to one
    const SpriteId tileIds[kTileSlotCount] = {
        SpriteId::Pattern_Noise01,
        SpriteId::Pattern_Diagonal01Alpha,
        SpriteId::Pattern_Diagonal02,
        SpriteId::Tile_Noise_Dark,
        SpriteId::Tile_Noise_GaugeBack,
        SpriteId::Tile_Band_Diag
    };
    // 严格对齐 CSS background-size：
    // Strictly match the CSS background-size values:
    // - Pattern_Diagonal01Alpha (60px 源图): itemlist.css:40 background-size: 30px 30px (scale 0.5), tint #f1e9da
    // - Pattern_Diagonal01Alpha (60px source): [GameCSS] itemlist.css:40 background-size: 30px 30px (scale 0.5), tint #f1e9da
    // - Pattern_Diagonal02 (60px 源图): itemlist.css:30 background-size: 64px 64px (scale 64/60), tint #f9d598
    // - Pattern_Diagonal02 (60px source): [GameCSS] itemlist.css:30 background-size: 64px 64px (scale 64/60), tint #f9d598
    // - Tile_Noise_Dark / GaugeBack (256px 源图): 128px (scale 0.5)
    // - Tile_Noise_Dark / GaugeBack (256px source): [GameCSS] CSS tile 128px (scale 0.5)
    // - Tile_Band_Diag (60px 源图): settingsview.css:77 background-size: 60px 60px (scale 1.0)
    // - Tile_Band_Diag (60px source): [GameCSS] settingsview.css:77 background-size: 60px 60px (scale 1.0)
    // 各平铺的缩放系数，与上方 CSS background-size 一一对应
    // Per-tile scale factors, one-to-one with the CSS background-size values above
    // [GameCSS] cdcommon.css:9 #MainMenuDimmed 未指定 background-size，cd_common_pattern_noise_01 以原始 256px (scale 1.0) 平铺
    // [GameCSS] cdcommon.css:9 #MainMenuDimmed omits background-size, so cd_common_pattern_noise_01 tiles at native 256px (scale 1.0)
    const float tileScales[kTileSlotCount] = { 1.0f, 0.5f, 64.0f / 60.0f, 1.0f, 0.5f, 1.0f };
    // 逐个生成平铺位图并创建对应的位图画刷
    // Generate each tile bitmap and create its bitmap brush
    for (std::size_t i = 0; i < kTileSlotCount; ++i) {
        const SpriteInfo info = GetSpriteInfo(tileIds[i]);
        // 斜纹图案按 CSS 主题色染色（正片叠底效果）
        // Diagonal patterns are tinted with the CSS theme color (multiply-blend look)
        if (tileIds[i] == SpriteId::Pattern_Diagonal01Alpha) {
            m_tiles[i] = CreateTintedTileBitmap(dc, info.atlas, info.rect,
                                                D2D1::ColorF(241.0f / 255.0f, 233.0f / 255.0f, 218.0f / 255.0f, 1.0f)); // #f1e9da
        } else if (tileIds[i] == SpriteId::Pattern_Diagonal02) {
            m_tiles[i] = CreateTintedTileBitmap(dc, info.atlas, info.rect,
                                                D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f, 1.0f)); // #f9d598
        } else {
            // 其余平铺原样裁剪，不做染色
            // Other tiles are cropped as-is, without tinting
            m_tiles[i] = CreateTileBitmap(dc, info.atlas, info.rect);
        }
        if (m_tiles[i]) {
            m_tileBrushes[i] = nullptr;
            dc->CreateBitmapBrush(m_tiles[i], &m_tileBrushes[i]);
            if (m_tileBrushes[i]) {
                // 画刷使用 WRAP 环绕平铺加线性插值
                // Brush: WRAP extend mode for tiling plus linear interpolation
                m_tileBrushes[i]->SetExtendModeX(D2D1_EXTEND_MODE_WRAP);
                m_tileBrushes[i]->SetExtendModeY(D2D1_EXTEND_MODE_WRAP);
                m_tileBrushes[i]->SetInterpolationMode(D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                // scale 不为 1 时，通过画刷变换实现 background-size 缩放
                // When scale != 1, apply the background-size scale through the brush transform
                if (i < std::size(tileScales) && tileScales[i] != 1.0f) {
                    m_tileBrushes[i]->SetTransform(D2D1::Matrix3x2F::Scale(tileScales[i], tileScales[i]));
                }
            }
        }
    }

    // 预生成页签激活半圆斜纹暖金平铺画刷（tabbar.css: diagonal_01_alpha × #ffe7c4, background-size 35px）
    // Pre-generate the warm-gold diagonal tiled brush for the active-tab half-circle glow ([GameCSS] tabbar.css: diagonal_01_alpha × #ffe7c4, background-size 35px)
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
                // 按 CSS background-size 35px 计算画刷缩放
                // Compute the brush scale from the CSS background-size of 35px
                const float sc = 35.0f / std::max(1.0f, dinfo.rect.right - dinfo.rect.left);
                m_tabGlowBrush->SetTransform(D2D1::Matrix3x2F::Scale(sc, sc));
            }
        }
    }

    // 预生成聚焦行金边颗粒材质画刷（对齐 itemlist.css:311 preset-list-item-focus-line：读取 Pattern_Noise01 绿通道作为 _4wayMask）
    // Pre-generate focused-row gold grain border brush (itemlist.css:311 preset-list-item-focus-line: sample Pattern_Noise01 green channel as _4wayMask)
    {
        const SpriteInfo ninfo = GetSpriteInfo(SpriteId::Pattern_Noise01);
        const int nw = static_cast<int>(ninfo.rect.right - ninfo.rect.left);
        const int nh = static_cast<int>(ninfo.rect.bottom - ninfo.rect.top);
        std::vector<std::uint8_t> noiseBg;
        if (nw > 0 && nh > 0 && mod) {
            if (HRSRC hRes = FindResourceW(mod, MAKEINTRESOURCEW(IDR_TEX_PATTERN_00), RT_RCDATA)) {
                const DWORD sz = SizeofResource(mod, hRes);
                HGLOBAL hLoaded = LoadResource(mod, hRes);
                const void* pData = hLoaded ? LockResource(hLoaded) : nullptr;
                IWICStream* stream = nullptr;
                IWICBitmapDecoder* decoder = nullptr;
                IWICBitmapFrameDecode* frame = nullptr;
                IWICFormatConverter* conv = nullptr;
                if (pData && sz > 0 &&
                    SUCCEEDED(m_wicFactory->CreateStream(&stream)) && stream &&
                    SUCCEEDED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<void*>(pData)), sz)) &&
                    SUCCEEDED(m_wicFactory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) && decoder &&
                    SUCCEEDED(decoder->GetFrame(0, &frame)) && frame &&
                    SUCCEEDED(m_wicFactory->CreateFormatConverter(&conv)) && conv &&
                    SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0f, WICBitmapPaletteTypeCustom))) {
                    noiseBg.resize(static_cast<std::size_t>(nw) * static_cast<std::size_t>(nh) * 4u);
                    WICRect wr{ static_cast<INT>(ninfo.rect.left), static_cast<INT>(ninfo.rect.top), nw, nh };
                    if (FAILED(conv->CopyPixels(&wr, static_cast<UINT>(nw * 4), static_cast<UINT>(noiseBg.size()), noiseBg.data()))) {
                        noiseBg.clear();
                    }
                }
                SafeRelease(&conv);
                SafeRelease(&frame);
                SafeRelease(&decoder);
                SafeRelease(&stream);
            }
        }

        if (!noiseBg.empty()) {
            const UINT stride = static_cast<UINT>(nw * 4);
            const D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

            // 1) 聚焦行 4px 金边：_4wayMaskRatio: 0.5 调制 #f9d598（alpha 0.45..1.0，保留颗粒明暗对比）
            // 1) Focused-row 4px gold border: _4wayMaskRatio 0.5 modulates #f9d598 (alpha 0.45..1.0)
            std::vector<std::uint8_t> goldPx(noiseBg.size());
            // 2) 滚动条滑块：Pattern_Noise01 × #f6f0f0 正片叠底
            // 2) Scrollbar thumb: Pattern_Noise01 x #f6f0f0 multiply
            std::vector<std::uint8_t> thumbPx(noiseBg.size());
            // 3) 真实噪点颗粒层：RGB 亮度转预乘 alpha 颗粒
            // 3) True noise grain pass: green-channel luminance mapped to premultiplied alpha grain
            std::vector<std::uint8_t> grainPx(noiseBg.size());

            for (std::size_t p = 0; p < noiseBg.size(); p += 4) {
                const float g = static_cast<float>(noiseBg[p + 1]) / 255.0f;
                const float n = std::clamp((g - 0.62f) / 0.34f, 0.0f, 1.0f);

                const float goldA = 0.60f + 0.40f * n;
                goldPx[p + 0] = static_cast<std::uint8_t>(std::lround(170.0f * goldA)); // 提亮暖奶油金 (#fae0aa) 对齐实机 RGB(175,161,135)
                goldPx[p + 1] = static_cast<std::uint8_t>(std::lround(224.0f * goldA));
                goldPx[p + 2] = static_cast<std::uint8_t>(std::lround(250.0f * goldA));
                goldPx[p + 3] = static_cast<std::uint8_t>(std::lround(255.0f * goldA));

                const float thumbMul = 0.52f + 0.48f * n;
                thumbPx[p + 0] = static_cast<std::uint8_t>(std::lround(240.0f * thumbMul));
                thumbPx[p + 1] = static_cast<std::uint8_t>(std::lround(240.0f * thumbMul));
                thumbPx[p + 2] = static_cast<std::uint8_t>(std::lround(246.0f * thumbMul));
                thumbPx[p + 3] = 255u;

                const std::uint8_t gn = static_cast<std::uint8_t>(std::lround(255.0f * n));
                grainPx[p + 0] = gn;
                grainPx[p + 1] = gn;
                grainPx[p + 2] = gn;
                grainPx[p + 3] = gn;
            }

            if (SUCCEEDED(dc->CreateBitmap(D2D1::SizeU(nw, nh), goldPx.data(), stride, props, &m_goldBorderTile)) && m_goldBorderTile) {
                dc->CreateBitmapBrush(m_goldBorderTile, &m_goldBorderBrush);
                if (m_goldBorderBrush) {
                    m_goldBorderBrush->SetExtendModeX(D2D1_EXTEND_MODE_WRAP);
                    m_goldBorderBrush->SetExtendModeY(D2D1_EXTEND_MODE_WRAP);
                    m_goldBorderBrush->SetInterpolationMode(D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                    m_goldBorderBrush->SetTransform(D2D1::Matrix3x2F::Scale(0.5f, 0.5f));
                }
            }
            if (SUCCEEDED(dc->CreateBitmap(D2D1::SizeU(nw, nh), thumbPx.data(), stride, props, &m_scrollThumbTile)) && m_scrollThumbTile) {
                dc->CreateBitmapBrush(m_scrollThumbTile, &m_scrollThumbBrush);
                if (m_scrollThumbBrush) {
                    m_scrollThumbBrush->SetExtendModeX(D2D1_EXTEND_MODE_WRAP);
                    m_scrollThumbBrush->SetExtendModeY(D2D1_EXTEND_MODE_WRAP);
                    m_scrollThumbBrush->SetInterpolationMode(D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                    const float sc = 100.0f / std::max(1.0f, static_cast<float>(nw));
                    m_scrollThumbBrush->SetTransform(D2D1::Matrix3x2F::Scale(sc, sc));
                }
            }
            if (SUCCEEDED(dc->CreateBitmap(D2D1::SizeU(nw, nh), grainPx.data(), stride, props, &m_noiseGrainTile)) && m_noiseGrainTile) {
                dc->CreateBitmapBrush(m_noiseGrainTile, &m_noiseGrainBrush);
                if (m_noiseGrainBrush) {
                    m_noiseGrainBrush->SetExtendModeX(D2D1_EXTEND_MODE_WRAP);
                    m_noiseGrainBrush->SetExtendModeY(D2D1_EXTEND_MODE_WRAP);
                    m_noiseGrainBrush->SetInterpolationMode(D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                }
            }
        }
    }

    // 标记初始化完成并记录当前渲染目标
    // Mark initialization as complete and record current render target
    m_loadedDc = dc;
    m_initialized = true;
    return true;
}

// 从图集中裁剪子图并用 tint 染色（FillOpacityMask），生成可平铺的染色小图块
// Crop a sub-rect from the atlas and tint it via FillOpacityMask, producing a tileable tinted bitmap
ID2D1Bitmap* OverlayAssets::CreateTintedTileBitmap(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src, D2D1_COLOR_F tint) {
    const auto idx = static_cast<std::size_t>(atlas);
    if (!dc || idx >= m_atlases.size() || !m_atlases[idx]) return nullptr;
    const float tw = src.right - src.left;
    const float th = src.bottom - src.top;
    // 子图至少要有 1x1 像素
    // The sub-rect must be at least 1x1 px
    if (tw < 1.0f || th < 1.0f) return nullptr;

    // 创建与子图同尺寸的兼容渲染目标
    // Create a compatible render target matching the sub-rect size
    ID2D1BitmapRenderTarget* rt = nullptr;
    const D2D1_SIZE_F desired = D2D1::SizeF(tw, th);
    if (FAILED(dc->CreateCompatibleRenderTarget(&desired, nullptr, nullptr,
                                                 D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS_NONE, &rt)) || !rt) {
        return nullptr;
    }
    // 纯色刷用作遮罩填充的颜色
    // The solid brush provides the fill color for the opacity mask
    ID2D1SolidColorBrush* brush = nullptr;
    rt->CreateSolidColorBrush(tint, &brush);
    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    if (brush) {
        rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
        const D2D1_RECT_F dst = D2D1::RectF(0.0f, 0.0f, tw, th);
        // 以图集的 alpha 通道作为遮罩，用 tint 颜色填充
        // Use the atlas alpha channel as the mask and fill with the tint color
        rt->FillOpacityMask(m_atlases[idx], brush, D2D1_OPACITY_MASK_CONTENT_GRAPHICS, &dst, &src);
        brush->Release();
    }
    rt->EndDraw();
    ID2D1Bitmap* tile = nullptr;
    rt->GetBitmap(&tile);
    rt->Release();
    return tile;
}

// 从图集中裁剪子图，生成可平铺小图块（不染色）
// Crop a sub-rect from the atlas into a tileable bitmap (no tint)
ID2D1Bitmap* OverlayAssets::CreateTileBitmap(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src) {
    const auto idx = static_cast<std::size_t>(atlas);
    if (!dc || idx >= m_atlases.size() || !m_atlases[idx]) return nullptr;
    const float tw = src.right - src.left;
    const float th = src.bottom - src.top;
    if (tw < 1.0f || th < 1.0f) return nullptr;

    // 创建同尺寸的兼容位图渲染目标，把图集子图画进去即得到平铺小图块
    // Create a compatible render target the size of the sub-rect; drawing the atlas region into it yields the tile bitmap
    ID2D1BitmapRenderTarget* rt = nullptr;
    const D2D1_SIZE_F desired = D2D1::SizeF(tw, th);
    if (FAILED(dc->CreateCompatibleRenderTarget(&desired, nullptr, nullptr,
                                                 D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS_NONE, &rt)) || !rt) {
        return nullptr;
    }
    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    // 只绘制源子图区域（src），目标铺满整个小图块
    // Draw only the source sub-rect (src), filling the whole tile as dest
    rt->DrawBitmap(m_atlases[idx], D2D1::RectF(0.0f, 0.0f, tw, th), 1.0f,
                   D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, &src);
    rt->EndDraw();
    ID2D1Bitmap* tile = nullptr;
    rt->GetBitmap(&tile);
    rt->Release();
    return tile;
}

// 释放全部图集位图、平铺画刷与 WIC 工厂，并复位初始化标志
// Release all atlas bitmaps, tile brushes and the WIC factory, and reset the initialized flag
void OverlayAssets::ReleaseResources() {
    // 先释放图集位图
    // Release the atlas bitmaps first
    for (ID2D1Bitmap*& bmp : m_atlases) {
        SafeRelease(&bmp);
    }
    SafeRelease(&m_noiseGrainBrush);
    SafeRelease(&m_noiseGrainTile);
    SafeRelease(&m_scrollThumbBrush);
    SafeRelease(&m_scrollThumbTile);
    SafeRelease(&m_goldBorderBrush);
    SafeRelease(&m_goldBorderTile);
    SafeRelease(&m_tabGlowBrush);
    SafeRelease(&m_tabGlowTile);
    for (ID2D1BitmapBrush*& b : m_tileBrushes) {
        SafeRelease(&b);
    }
    for (ID2D1Bitmap*& bmp : m_tiles) {
        SafeRelease(&bmp);
    }
    SafeRelease(&m_wicFactory);
    m_loadedDc = nullptr;
    m_initialized = false;
}

// 把图集的指定子区域绘制到目标矩形
// Draw a sub-rect of an atlas into the dest rect
void OverlayAssets::DrawAtlasRegion(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src, const D2D1_RECT_F& dest, float opacity) {
    if (!dc) return;
    const auto idx = static_cast<std::size_t>(atlas);
    if (idx >= m_atlases.size() || !m_atlases[idx]) return;
    dc->DrawBitmap(m_atlases[idx], dest, opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, &src);
}

// 用预生成的平铺画刷填充目标矩形
// Fill the dest rect with the pre-generated tile brush
void OverlayAssets::DrawTiled(ID2D1RenderTarget* dc, SpriteId tile, const D2D1_RECT_F& dest, float opacity) {
    if (!dc) return;
    int slot = -1;
    // SpriteId 到平铺槽位的映射
    // Map the SpriteId to its tile slot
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
    // 临时把透明度叠加到画刷上，绘制后恢复，避免污染画刷状态
    // Temporarily multiply the opacity into the brush, then restore it so the brush state is untouched
    const float old = brush->GetOpacity();
    brush->SetOpacity(old * opacity);
    dc->FillRectangle(dest, brush);
    brush->SetOpacity(old);
}

// 获取预创建平铺画刷（如 Pattern_Diagonal01Alpha 等）
// Get pre-created tile brush (e.g. Pattern_Diagonal01Alpha)
ID2D1BitmapBrush* OverlayAssets::GetTileBrush(SpriteId tile) const {
    int slot = -1;
    switch (tile) {
        case SpriteId::Pattern_Noise01:         slot = 0; break;
        case SpriteId::Pattern_Diagonal01Alpha: slot = 1; break;
        case SpriteId::Pattern_Diagonal02:      slot = 2; break;
        case SpriteId::Tile_Noise_Dark:         slot = 3; break;
        case SpriteId::Tile_Noise_GaugeBack:    slot = 4; break;
        case SpriteId::Tile_Band_Diag:          slot = 5; break;
        default: return nullptr;
    }
    return (slot >= 0 && static_cast<std::size_t>(slot) < kTileSlotCount) ? m_tileBrushes[slot] : nullptr;
}

// 把图集中的单个精灵绘制到目标矩形
// Draw a single sprite from an atlas into the dest rect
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

// 用 tint 画刷以精灵 alpha 遮罩染色绘制
// Draw a sprite tinted with the given brush through its alpha mask
void OverlayAssets::DrawSpriteTinted(ID2D1RenderTarget* dc, SpriteId id, const D2D1_RECT_F& dest, ID2D1Brush* tint) {
    if (!dc || !tint || id == SpriteId::None) return;
    const SpriteInfo info = GetSpriteInfo(id);
    const auto idx = static_cast<std::size_t>(info.atlas);
    if (idx >= m_atlases.size() || !m_atlases[idx]) return;
    const D2D1_ANTIALIAS_MODE prev = dc->GetAntialiasMode();
    // FillOpacityMask 要求非抗锯齿模式，绘制后恢复原模式
    // FillOpacityMask requires non-antialiased mode; the previous mode is restored afterwards
    dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    dc->FillOpacityMask(m_atlases[idx], tint, D2D1_OPACITY_MASK_CONTENT_GRAPHICS, &dest, &info.rect);
    dc->SetAntialiasMode(prev);
}

// 绘制 5px 高的进度条：边框、噪点底、填充条与游标，严格对齐 gauge.css
// Draw the 5px-high gauge: border, noise back, fill bar and cursor, strictly aligned with gauge.css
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
    // 进度收敛到 [0,1]
    // Clamp progress into [0, 1]
    progress = std::clamp(progress, 0.0f, 1.0f);

    const float w = dest.right - dest.left;
    if (w <= 0.0f) return;

    // 严格对齐 gauge.css：.common-gauge-bar-wrap height:5px; .common-gauge-bar-back border:1px solid #6c6c6c (border-box)
    // [GameCSS] gauge.css: strictly align .common-gauge-bar-wrap height:5px; .common-gauge-bar-back border:1px solid #6c6c6c (border-box)
    // 像素对齐避免半像素模糊
    // Pixel-align to avoid half-pixel blur
    const float left   = std::floor(dest.left);
    const float right  = std::floor(dest.right);
    const float top    = std::floor(dest.top);
    const float bottom = top + 5.0f;
    const D2D1_RECT_F outer = D2D1::RectF(left, top, right, bottom);
    const D2D1_RECT_F inner = D2D1::RectF(left + 1.0f, top + 1.0f, right - 1.0f, bottom - 1.0f);
    if (borderBrush) dc->FillRectangle(outer, borderBrush);
    DrawTiled(dc, SpriteId::Tile_Noise_GaugeBack, inner, 1.0f);

    // .common-gauge-bar-front：#f3f0e1 噪点填充
    // [GameCSS] gauge.css: .common-gauge-bar-front fill #f3f0e1 with noise overlay
    if (progress > 0.0f) {
        // 填充宽度按进度取整，避免半像素边缘
        // Floor the fill width by progress to avoid half-pixel edges
        const float fillW = std::floor((inner.right - inner.left) * progress);
        if (fillW > 0.0f) {
            const D2D1_RECT_F front = D2D1::RectF(inner.left, inner.top, inner.left + fillW, inner.bottom);
            if (fillBrush) dc->FillRectangle(front, fillBrush);
            DrawTiled(dc, SpriteId::Pattern_Noise01, front, 0.16f);
        }
    }

    // .common-slider-gauge-bar-sub-tip：cd_common_slider_cursor00 11x19，垂直居中于 5px 轨
    // [GameCSS] gauge.css: .common-slider-gauge-bar-sub-tip uses cd_common_slider_cursor00 11x19, vertically centered on the 5px track
    // 游标水平位置跟随进度，垂直方向向上偏移 7px 以居中于 5px 轨道
    // Cursor x follows progress; shifted up 7px to center on the 5px track
    const float cx = std::floor(left + (right - left) * progress);
    const float cursorTop = std::floor(top - 7.0f);
    DrawSprite(dc, SpriteId::Common00_SliderCursor, D2D1::RectF(cx - 5.0f, cursorTop, cx + 6.0f, cursorTop + 19.0f), 1.0f);
}

} // namespace cmm
