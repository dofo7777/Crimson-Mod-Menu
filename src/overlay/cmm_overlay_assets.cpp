// 覆盖层图集资源加载与绘制：用 WIC 把 PNG 资源解码为 D2D 位图，并提供图集区域、平铺、染色与进度条绘制
// Overlay atlas loading and drawing: decode PNG resources to D2D bitmaps via WIC, plus atlas-region, tiled, tinted and gauge drawing
#include "cmm_overlay_assets.h"
#include "../resources/cmm_resource_ids.h"
#include "../core/cmm_log.h"
#include "ui/cmm_ui_texture.h"
#include "ui/cmm_ui_mask_gradient.h"

#include <wincodec.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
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

    m_resourceModule = mod;

    // 图集资源 ID 顺序必须与 AtlasId 枚举一致（下方 static_assert 校验）。
    // Atlas resource IDs must match the AtlasId enum order (checked by the static_assert below).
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
        IDR_TEX_INK_ROW,
        IDR_TEX_FUNCTION_ICONS,
        IDR_TEX_ITEMQUICKSLOT_03,
        IDR_TEX_ABOUT_ICON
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

    // [GameCSS] gamecommon.css:949-960：专用 material_noise_common 纹理内嵌于模块，初始化四向金边缓存。
    // [GameCSS] gamecommon.css:949-960: embed the dedicated material_noise_common texture and initialize the four-way border cache.
    if (!m_fourWayBorder.Initialize(m_wicFactory, mod, IDR_TEX_MATERIAL_NOISE_COMMON)) {
        LogWarn("Failed to initialize native four-way material noise");
    }

    // [GameCSS] cdcommon.css:75,78：滑块使用 noise_00 原始 100px 平铺及 #f6f0f0 multiply，不能用 noise_01 阈值替代。
    // [GameCSS] cdcommon.css:75,78: thumbs use native 100px noise_00 tiles multiplied by #f6f0f0, without a noise_01 threshold substitute.
    m_scrollThumbTile = CreateTintedTileBitmap(dc, AtlasId::Pattern00, GetSpriteInfo(SpriteId::Pattern_Noise00).rect,
        D2D1::ColorF(246.0f / 255.0f, 240.0f / 255.0f, 240.0f / 255.0f, 1.0f));
    if (m_scrollThumbTile && SUCCEEDED(dc->CreateBitmapBrush(m_scrollThumbTile, &m_scrollThumbBrush))) {
        m_scrollThumbBrush->SetExtendModeX(D2D1_EXTEND_MODE_WRAP);
        m_scrollThumbBrush->SetExtendModeY(D2D1_EXTEND_MODE_WRAP);
        m_scrollThumbBrush->SetInterpolationMode(D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }

    // 保留现有背景颗粒资源；金边及滚动条不再从该经验映射生成。
    // Retain the existing backdrop grain resource; borders and scrollbars no longer use this empirical mapping.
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

            // 3) 真实噪点颗粒层：RGB 亮度转预乘 alpha 颗粒
            // 3) True noise grain pass: green-channel luminance mapped to premultiplied alpha grain
            std::vector<std::uint8_t> grainPx(noiseBg.size());

            for (std::size_t p = 0; p < noiseBg.size(); p += 4) {
                const float g = static_cast<float>(noiseBg[p + 1]) / 255.0f;
                const float n = std::clamp((g - 0.62f) / 0.34f, 0.0f, 1.0f);

                const std::uint8_t gn = static_cast<std::uint8_t>(std::lround(255.0f * n));
                grainPx[p + 0] = gn;
                grainPx[p + 1] = gn;
                grainPx[p + 2] = gn;
                grainPx[p + 3] = gn;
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

    // [GameXML] cd_common_bg_00.xml:18-19、cd_common_pattern_00.xml:9,18,20、cd_hud_itemquickslot_03.xml:11：只在初始化解码。
    // [GameXML] cd_common_bg_00.xml:18-19, cd_common_pattern_00.xml:9,18,20, cd_hud_itemquickslot_03.xml:11: decode only during initialization.
    const auto half = GetSpriteInfo(SpriteId::CommonBg_CircleHalf01).rect;
    const auto diagonal = GetSpriteInfo(SpriteId::Pattern_Diagonal01Alpha).rect;
    ui::ReadUiTextureCrop(m_wicFactory, mod, IDR_TEX_COMMON_BG_00, {513, 914, 128, 64}, m_nativeGlowPixels[0]);
    ui::ReadUiTextureCrop(m_wicFactory, mod, IDR_TEX_PATTERN_00, {756, 197, 64, 64}, m_nativeGlowPixels[1]);
    ui::ReadUiTextureCrop(m_wicFactory, mod, IDR_TEX_COMMON_BG_00,
        {int(half.left), int(half.top), int(half.right-half.left), int(half.bottom-half.top)}, m_nativeGlowPixels[2]);
    ui::ReadUiTextureCrop(m_wicFactory, mod, IDR_TEX_PATTERN_00, {756, 131, 64, 64}, m_nativeGlowPixels[3]);
    ui::ReadUiTextureCrop(m_wicFactory, mod, IDR_TEX_PATTERN_00,
        {int(diagonal.left), int(diagonal.top), int(diagonal.right-diagonal.left), int(diagonal.bottom-diagonal.top)}, m_nativeGlowPixels[4]);
    ui::ReadUiTextureCrop(m_wicFactory, mod, IDR_TEX_ITEMQUICKSLOT_03, {815, 693, 200, 200}, m_nativeGlowPixels[5]);
    // [GameCSS] cdcommon.css:46 common-decoline-noise；[GameXML] cd_common_pattern_00.xml:40：noise_02_alpha 按原始 128px 平铺。
    // [GameCSS] cdcommon.css:46 common-decoline-noise; [GameXML] cd_common_pattern_00.xml:40: tile noise_02_alpha at its native 128px size.
    ui::ReadUiTextureCrop(m_wicFactory, mod, IDR_TEX_PATTERN_00, {756, 1, 128, 128}, m_nativeGlowPixels[6]);
    // [GameXML] cd_common_pattern_00.xml:5,38；[GameCSS] templatecommon.css:2856、cdcommon.css:54：原始噪声与圆点纹理。
    // [GameXML] cd_common_pattern_00.xml:5,38; [GameCSS] templatecommon.css:2856, cdcommon.css:54: original noise and circle-dot textures.
    ui::ReadUiTextureCrop(m_wicFactory,mod,IDR_TEX_PATTERN_00,{1,1,256,256},m_nativeGlowPixels[7]);
    ui::ReadUiTextureCrop(m_wicFactory,mod,IDR_TEX_PATTERN_00,{105,1016,36,6},m_nativeGlowPixels[8]);
    // [GameHTML] settingsview.html:55,59,66,69；[GameCSS] templatecommon.css:1535：三层共用真实墨纹，斜纹保留源 RGB。
    // [GameHTML] settingsview.html:55,59,66,69; [GameCSS] templatecommon.css:1535: all three layers use the real ink texture, retaining diagonal source RGB.
    // [GameTexture] texture/cd_itemslot_00.xml:2 为 1,162,1000,102；texture/cd_common_pattern_00.xml:17 为 818,379,60,60。
    // [GameTexture] texture/cd_itemslot_00.xml:2 is 1,162,1000,102; texture/cd_common_pattern_00.xml:17 is 818,379,60,60.
    ui::ReadUiTextureCrop(m_wicFactory,mod,IDR_TEX_ITEMSLOT_00,{1,162,1000,102},m_nativeGlowPixels[9]);
    ui::ReadUiTextureCrop(m_wicFactory,mod,IDR_TEX_PATTERN_00,{818,379,60,60},m_nativeGlowPixels[10]);
    const auto nativeProps = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    // [GameCSS] keyguide.css:336：一次预乘，绘制图标时复用，不影响计时器的白色进度纹理。
    // [GameCSS] keyguide.css:336: precompute multiply once for icons without affecting the timer's white progress texture.
    for (unsigned i=0; i<2; ++i) {
        ui::UiTexturePixels source;
        if (ui::ReadUiTextureCrop(m_wicFactory,mod,i==0 ? IDR_TEX_KEYGUIDE_00 : IDR_TEX_KEYGUIDE_01,{0,0,1024,1024},source)) {
            std::vector<std::uint8_t> pixels;
            ui::MultiplyUiTexture(source,D2D1::ColorF(246.0f/255,240.0f/255,240.0f/255,1),pixels);
            dc->CreateBitmap(D2D1::SizeU(1024,1024),pixels.data(),4096,nativeProps,&m_keyIconAtlases[i]);
        }
    }

    m_nativeGlowScratch.reserve(1024 * 160 * 4);
    dc->CreateLayer(&m_progressLayer);
    ID2D1Factory* factory = nullptr;
    dc->GetFactory(&factory);
    // [GameHTML] keyguide.thtml:54 fillmode=clockwise：缓存单位圆扇区，不在帧内分配几何或画刷。
    // [GameHTML] keyguide.thtml:54 fillmode=clockwise: cache unit-circle sectors without allocating geometry or brushes per frame.
    if (factory) for (unsigned degree = 1; degree < 360; ++degree) {
        ID2D1GeometrySink* sink = nullptr;
        if (SUCCEEDED(factory->CreatePathGeometry(&m_progressWedges[degree])) &&
            SUCCEEDED(m_progressWedges[degree]->Open(&sink))) {
            const float angle = degree * 0.01745329252f;
            sink->BeginFigure(D2D1::Point2F(.5f, .5f), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLine(D2D1::Point2F(.5f, -.5f));
            sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(.5f + std::sin(angle), .5f - std::cos(angle)),
                D2D1::SizeF(1, 1), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, degree > 180 ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
            sink->Release();
        }
    }
    SafeRelease(&factory);

    // 标记初始化完成并记录当前渲染目标
    // Mark initialization as complete and record current render target
    m_loadedDc = dc;
    m_initialized = true;
    return true;
}

// [GameCSS] templatecommon.css:1538,4398 background-blend-mode:multiply：保留斜纹 RGB，不再只读 alpha。
// [GameCSS] templatecommon.css:1538,4398 background-blend-mode:multiply: preserve diagonal RGB rather than using alpha alone.
ID2D1Bitmap* OverlayAssets::CreateTintedTileBitmap(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src, D2D1_COLOR_F tint) {
    if (!dc || atlas != AtlasId::Pattern00) return nullptr;
    ui::UiTexturePixels source;
    const WICRect crop{static_cast<INT>(src.left), static_cast<INT>(src.top),
                       static_cast<INT>(src.right - src.left), static_cast<INT>(src.bottom - src.top)};
    if (!ui::ReadUiTextureCrop(m_wicFactory, m_resourceModule, IDR_TEX_PATTERN_00, crop, source)) return nullptr;
    std::vector<std::uint8_t> pixels;
    ui::MultiplyUiTexture(source, tint, pixels);
    ID2D1Bitmap* tile = nullptr;
    const auto props = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(dc->CreateBitmap(D2D1::SizeU(source.width, source.height), pixels.data(), source.width * 4, props, &tile))) return nullptr;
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
    for (auto& cache : m_nativeGlowCache) { SafeRelease(&cache.bitmap); cache = {}; }
    m_nativeSurfaceBuilds = m_nextGlowCache = 0;
    for (auto& pixels : m_nativeGlowPixels) pixels = {};
    for (auto*& wedge : m_progressWedges) SafeRelease(&wedge);
    SafeRelease(&m_progressLayer);
    for (auto*& atlas : m_keyIconAtlases) SafeRelease(&atlas);
    // 先释放图集位图
    // Release the atlas bitmaps first
    for (ID2D1Bitmap*& bmp : m_atlases) {
        SafeRelease(&bmp);
    }
    SafeRelease(&m_noiseGrainBrush);
    SafeRelease(&m_noiseGrainTile);
    SafeRelease(&m_scrollThumbBrush);
    SafeRelease(&m_scrollThumbTile);
    m_fourWayBorder.Reset();
    SafeRelease(&m_tabGlowBrush);
    SafeRelease(&m_tabGlowTile);
    for (ID2D1BitmapBrush*& b : m_tileBrushes) {
        SafeRelease(&b);
    }
    for (ID2D1Bitmap*& bmp : m_tiles) {
        SafeRelease(&bmp);
    }
    SafeRelease(&m_wicFactory);
    m_resourceModule = nullptr;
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

void OverlayAssets::DrawKeyIconRegion(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src, const D2D1_RECT_F& dest, float opacity) {
    const int index = atlas == AtlasId::Keyguide00 ? 0 : atlas == AtlasId::Keyguide01 ? 1 : -1;
    if (dc && index >= 0 && m_keyIconAtlases[index]) dc->DrawBitmap(m_keyIconAtlases[index],dest,opacity,D2D1_BITMAP_INTERPOLATION_MODE_LINEAR,&src);
    else DrawAtlasRegion(dc,atlas,src,dest,opacity);
}

void OverlayAssets::DrawKeyProgress(ID2D1RenderTarget* dc, const D2D1_RECT_F& icon, bool pad, float progress) {
    if (!dc) return;
    // [GameCSS] keyguide.css:364-376：居中放大到图标的 120%，背景和进度使用各输入设备的原图。
    // [GameCSS] keyguide.css:364-376: center at 120% of the icon and use each input device's original background and fill.
    const float dx = (icon.right-icon.left) * .1f, dy = (icon.bottom-icon.top) * .1f;
    const D2D1_RECT_F r{icon.left-dx, icon.top-dy, icon.right+dx, icon.bottom+dy};
    DrawSprite(dc, pad ? SpriteId::PadProgressBg : SpriteId::KeyProgressBg, r);
    if (progress <= 0) return;
    const auto bar = pad ? SpriteId::PadProgressBar : SpriteId::KeyProgressBar;
    if (progress >= 1) { DrawSprite(dc, bar, r); return; }
    const auto degree = std::clamp(static_cast<unsigned>(progress * 360), 1u, 359u);
    if (!m_progressWedges[degree] || !m_progressLayer) return;
    const auto transform = D2D1::Matrix3x2F::Scale(r.right-r.left, r.bottom-r.top) * D2D1::Matrix3x2F::Translation(r.left, r.top);
    dc->PushLayer(D2D1::LayerParameters(r, m_progressWedges[degree], D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, transform), m_progressLayer);
    DrawSprite(dc, bar, r);
    dc->PopLayer();
}

void OverlayAssets::DrawNativeGlow(ID2D1RenderTarget* dc, NativeGlow kind, const D2D1_RECT_F& bounds, float opacity, float maskOffsetX) {
    if (!dc || opacity <= 0 || bounds.right <= bounds.left || bounds.bottom <= bounds.top) return;
    const UINT width = std::clamp(UINT(std::ceil(bounds.right-bounds.left)), 1u, dc->GetMaximumBitmapSize()-2);
    const UINT height = std::clamp(UINT(std::ceil(bounds.bottom-bounds.top)), 1u, dc->GetMaximumBitmapSize()-2);
    const UINT uploadWidth = width+2, uploadHeight = height+2;
    GlowCache* cache = nullptr;
    for (auto& c : m_nativeGlowCache) if (c.width == width && c.height == height && c.kind == kind && c.maskOffsetX == maskOffsetX) { cache = &c; break; }
    if (!cache) {
        // 动画仅改变自身缓存；LRU 保留本帧仍在使用的静态材质，避免 8 槽轮换造成全帧反复合成。
        // Animation replaces only cold entries; LRU retains static materials used this frame instead of thrashing an eight-slot ring.
        cache = &*std::min_element(m_nativeGlowCache.begin(),m_nativeGlowCache.end(),
            [](const auto& a,const auto& b) { return a.used<b.used; });
        if (!cache->bitmap || uploadWidth>cache->capacityWidth || uploadHeight>cache->capacityHeight) {
            const UINT capacityWidth=std::min(dc->GetMaximumBitmapSize(),std::max(cache->capacityWidth,(uploadWidth+63u)&~63u));
            const UINT capacityHeight=std::min(dc->GetMaximumBitmapSize(),std::max(cache->capacityHeight,(uploadHeight+31u)&~31u));
            SafeRelease(&cache->bitmap);
            const auto props=D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED));
            if (FAILED(dc->CreateBitmap(D2D1::SizeU(capacityWidth,capacityHeight),nullptr,0,props,&cache->bitmap))) { cache->width=0; return; }
            cache->capacityWidth=capacityWidth;cache->capacityHeight=capacityHeight;
        }
        ++m_nativeSurfaceBuilds;
        // [GameCSS] keyguide.css:319、tabbar.css:68,77,80：线性采样预乘 RGBA，遮罩只乘覆盖率，颜色仅做指定的 multiply。
        // [GameCSS] keyguide.css:319, tabbar.css:68,77,80: sample premultiplied RGBA linearly, multiply coverage by masks and color only by the specified tint.
        auto sample = [](const ui::UiTexturePixels& p, float u, float v, bool wrap) {
            std::array<float, 4> out{};
            if (p.bgra.empty() || (!wrap && (u < 0 || v < 0 || u >= 1 || v >= 1))) return out;
            const float x = u*p.width-.5f, y = v*p.height-.5f;
            const int ix = int(std::floor(x)), iy = int(std::floor(y));
            for (int j=0; j<2; ++j) for (int i=0; i<2; ++i) {
                const auto coord = [wrap](int a, int n) { return wrap ? (a%n+n)%n : std::clamp(a,0,n-1); };
                const auto offset = (std::size_t(coord(iy+j,p.height))*p.width+coord(ix+i,p.width))*4;
                const float weight = (i ? x-ix : 1-(x-ix))*(j ? y-iy : 1-(y-iy));
                const float alpha = p.bgra[offset+3]/255.0f;
                for (int c=0; c<3; ++c) out[c] += p.bgra[offset+c]/255.0f*alpha*weight;
                out[3] += alpha*weight;
            }
            return out;
        };
        m_nativeGlowScratch.resize(std::size_t(uploadWidth)*uploadHeight*4);
        // [GameCSS] templatecommon.css:2856,2962-2967：弹窗背景 100px、顶点线 250px，其余装饰线 200px 渐隐。
        // [GameCSS] templatecommon.css:2856,2962-2967: modal edges fade over 100px, top dots over 250px and other rules over 200px.
        const float fadeWidth = kind==NativeGlow::ModalBackground ? 100.0f : kind==NativeGlow::ModalDotsTop ? 250.0f :
            kind>=NativeGlow::ModalLine ? 200.0f : kind==NativeGlow::TabLine ? 20.0f : kind==NativeGlow::TabFocusLine ? 30.0f : 60.0f;
        auto gradient = ui::shader::QuantizeMaskGradient(ui::shader::MaskGradientDirection::Vertical,
            float(width), float(height), 1.0f, fadeWidth);
        // [GameHTML] settingsview.html:66,68；[GameCSS] templatecommon.css:1535：按节点自身宽度量化渐变，不复用全局坐标画刷。
        // [GameHTML] settingsview.html:66,68; [GameCSS] templatecommon.css:1535: quantize gradients against each node's width instead of a global-coordinate brush.
        if (kind==NativeGlow::RowBase)
            gradient=ui::shader::QuantizeMaskGradient(ui::shader::MaskGradientDirection::Left,float(width),float(height),1,{}, {},1,.6f);
        else if (kind==NativeGlow::RowDiagonal)
            gradient=ui::shader::QuantizeMaskGradient(ui::shader::MaskGradientDirection::Right,float(width),float(height),1,600,100,1,.3f);
        else if (kind==NativeGlow::RowFocus)
            gradient=ui::shader::QuantizeMaskGradient(ui::shader::MaskGradientDirection::Right,float(width),float(height),1,635.625366f,1,.5f,.1f);
        // [GameHTML] settingsview.html:35 的原生行宽为 1000；窄虚拟键是项目扩展，复用该模板归一化渐变。
        // [GameHTML] settingsview.html:35 sets native rows to 1000; compact virtual keys are a project extension reusing that template's normalized gradient.
        // 原生有符号宽度打包的溢出行为未确认；不得把不支持的宽度变成全透明按钮。
        // Native signed-width packing overflow is unverified; unsupported widths must not turn buttons fully transparent.
        if (!gradient && kind==NativeGlow::RowDiagonal)
            gradient=ui::shader::QuantizeMaskGradient(ui::shader::MaskGradientDirection::Right,1000,float(height),1,600,100,1,.3f);
        else if (!gradient && kind==NativeGlow::RowFocus)
            gradient=ui::shader::QuantizeMaskGradient(ui::shader::MaskGradientDirection::Right,1000,float(height),1,635.625366f,1,.5f,.1f);
        for (UINT y=0; y<height; ++y) for (UINT x=0; x<width; ++x) {
            const float px=x+.5f, py=y+.5f;
            std::array<float,4> color{};
            float mask=1;
            if (kind == NativeGlow::Keyguide || kind == NativeGlow::TabHover) {
                const bool key = kind == NativeGlow::Keyguide;
                color = sample(m_nativeGlowPixels[key ? 0 : 2],px/width,py/height,false);
                const float size = key ? 40.0f : 35.0f;
                mask = key && py>=40 ? 0 : sample(m_nativeGlowPixels[key ? 1 : 3],(px+maskOffsetX)/size,py/size,true)[3];
            } else if (kind == NativeGlow::TabFocus) {
                color = sample(m_nativeGlowPixels[4],px/35,py/35,true);
                color[0] *= 196.0f/255; color[1] *= 231.0f/255;
                mask = sample(m_nativeGlowPixels[2],(px-10)/180,py/40,false)[3];
            } else if (kind == NativeGlow::TabLight) {
                color = sample(m_nativeGlowPixels[5],px/240,(py-80)/160,false);
                color[0] *= 175.0f/255; color[1] *= 229.0f/255;
            } else if (kind>=NativeGlow::RowBase) {
                // [GameHTML] settingsview.html:66,69；[GameCSS] templatecommon.css:1535：背景使用墨纹 RGBA，斜纹使用墨纹 alpha 作遮罩。
                // [GameHTML] settingsview.html:66,69; [GameCSS] templatecommon.css:1535: backgrounds use ink RGBA, while the diagonal uses ink alpha as its mask.
                const auto ink=sample(m_nativeGlowPixels[9],px/width,py/height,false);
                const bool diagonal=kind==NativeGlow::RowDiagonal, focus=kind==NativeGlow::RowFocus;
                color=diagonal ? sample(m_nativeGlowPixels[10],px/60,py/60,true) : ink;
                color[0]*=(diagonal ? 54.0f : focus ? 166.0f : 35.0f)/255;
                color[1]*=(diagonal ? 59.0f : focus ? 214.0f : 36.0f)/255;
                color[2]*=(diagonal ? 63.0f : focus ? 238.0f : 37.0f)/255;
                mask=(diagonal ? ink[3] : 1.0f)*(gradient ? ui::shader::SampleMaskGradient(*gradient,px/width,py/height) : 0);
            } else if (kind>=NativeGlow::ModalBackground) {
                // [GameCSS] cdcommon.css:46,54,116：噪声 256px、装饰噪声 128px、圆点 18×3px；保留 multiply。
                // [GameCSS] cdcommon.css:46,54,116: 256px noise, 128px rule noise and 18x3px dots, preserving multiply.
                const bool background=kind==NativeGlow::ModalBackground;
                const bool dots=kind==NativeGlow::ModalDotsTop || kind==NativeGlow::ModalDotsBottom;
                color=sample(m_nativeGlowPixels[background ? 7 : dots ? 8 : 6],px/(background ? 256 : dots ? 18 : 128),py/(dots ? 3 : background ? 256 : 128),true);
                color[0]*=(background ? 44.0f : 240.0f)/255;
                color[1]*=(background ? 42.0f : 240.0f)/255;
                color[2]*=(background ? 41.0f : 246.0f)/255;
                mask=gradient ? ui::shader::SampleMaskGradient(*gradient,px/width,py/height) : 0;
            } else {
                // [GameCSS] tabbar.css:66,73：装饰线沿两端分别以 60px、20px 渐隐。
                // [GameCSS] tabbar.css:66,73: fade decoration-line ends over 60px and 20px respectively.
                color = kind == NativeGlow::TabFocusLine ? std::array<float,4>{1,1,1,1} : sample(m_nativeGlowPixels[6],px/128,py/128,true);
                const bool gold = kind == NativeGlow::TabLine;
                if (gold) { color[0] *= 113.0f/255; color[1] *= 216.0f/255; }
                mask = gradient ? ui::shader::SampleMaskGradient(*gradient,px/width,py/height) : 0;
            }
            for (int c=0; c<4; ++c) m_nativeGlowScratch[(std::size_t(y+1)*uploadWidth+x+1)*4+c] =
                std::uint8_t(std::lround(std::clamp(color[c]*mask,0.0f,1.0f)*255));
        }
        // [GameCSS] keyguide.css:319、tabbar.css:66-80：围绕合成材质复制一圈边缘像素，保持线性采样的 clamp 语义。
        // [GameCSS] keyguide.css:319, tabbar.css:66-80: extrude the composed surface edges by one pixel to preserve linear clamp sampling.
        // DrawBitmap 的源矩形不会隔离大缓存中的旧像素；小数缩放时边缘不能采入旧辉光或装饰线。
        // DrawBitmap's source rectangle does not isolate stale pixels in oversized caches; fractional scaling must not sample old glows or rules.
        auto* pixels=m_nativeGlowScratch.data();
        const auto stride=uploadWidth*4;
        for (UINT y=1;y<=height;++y) {
            auto* row=pixels+std::size_t(y)*stride;
            std::memcpy(row,row+4,4);
            std::memcpy(row+(width+1)*4,row+width*4,4);
        }
        std::memcpy(pixels,pixels+stride,stride);
        std::memcpy(pixels+std::size_t(height+1)*stride,pixels+std::size_t(height)*stride,stride);
        const D2D1_RECT_U upload{0,0,uploadWidth,uploadHeight};
        if (FAILED(cache->bitmap->CopyFromMemory(&upload,pixels,stride))) return;
        cache->kind=kind; cache->width=width; cache->height=height; cache->maskOffsetX=maskOffsetX;
    }
    cache->used=++m_nextGlowCache;
    const D2D1_RECT_F source{1,1,float(width+1),float(height+1)};
    dc->DrawBitmap(cache->bitmap,bounds,std::clamp(opacity,0.0f,1.0f),D2D1_BITMAP_INTERPOLATION_MODE_LINEAR,&source);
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
    ID2D1SolidColorBrush* backBrush,
    float rangeStart,
    bool dualThumb
) {
    if (!dc) return;
    (void)fillBrush;
    (void)backBrush;
    // 进度收敛到 [0,1]
    // Clamp progress into [0, 1]
    progress = std::clamp(progress, 0.0f, 1.0f);
    rangeStart = std::clamp(rangeStart, 0.0f, progress);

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
    if (progress > rangeStart) {
        // 填充宽度按进度取整，避免半像素边缘
        // Floor the fill width by progress to avoid half-pixel edges
        // [GameCSS] gauge.css:15-17：区间端点复用普通滑块填充规则，零宽区间保持为空。
        // [GameCSS] gauge.css:15-17: range endpoints share the single-slider fill rule; an empty interval stays empty.
        const float fillStart = std::floor((inner.right - inner.left) * rangeStart);
        const float fillEnd = std::floor((inner.right - inner.left) * progress);
        if (fillEnd > fillStart) {
            const D2D1_RECT_F front = D2D1::RectF(inner.left + fillStart, inner.top, inner.left + fillEnd, inner.bottom);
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
    // [GameCSS] selection.css:42 .common-slider-gauge-bar-sub-tip：两个端点均以 11×19 原尺寸、全不透明绘制。
    // [GameCSS] selection.css:42 .common-slider-gauge-bar-sub-tip: draw both endpoints at the native 11x19 size and full opacity.
    const float startX = std::floor(left + (right - left) * rangeStart);
    if (dualThumb && startX != cx)
        DrawSprite(dc, SpriteId::Common00_SliderCursor, D2D1::RectF(startX - 5.0f, cursorTop, startX + 6.0f, cursorTop + 19.0f), 1.0f);
    DrawSprite(dc, SpriteId::Common00_SliderCursor, D2D1::RectF(cx - 5.0f, cursorTop, cx + 6.0f, cursorTop + 19.0f), 1.0f);
}

} // namespace cmm
