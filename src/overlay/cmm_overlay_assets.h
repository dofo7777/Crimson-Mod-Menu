#pragma once

#include "cmm_sprite_catalog.h"
#include "ui/cmm_ui_fourway.h"
#include "ui/cmm_ui_texture.h"

#include <d2d1_1.h>
#include <wincodec.h>
#include <windows.h>
#include <array>

// 本文件：OverlayAssets 图集与精灵渲染管理器声明 —— 加载 WIC 位图图集、平铺块与页签辉光画刷，并提供精灵/仪表绘制接口
// This file: declares the OverlayAssets atlas & sprite manager — loads WIC bitmap atlases, tile blocks and the tab-glow brush, and provides sprite/gauge drawing APIs.

namespace cmm {

// 图集与精灵渲染管理
// Atlas and sprite rendering manager
class OverlayAssets {
public:
    // 单例访问器
    // Singleton accessor
    static OverlayAssets& Instance();

    // 从模块资源加载全部图集与平铺块
    // Load all atlases and tile blocks from module resources
    bool LoadResources(ID2D1RenderTarget* dc, HMODULE module);
    // 释放全部位图/画刷资源
    // Release all bitmap/brush resources
    void ReleaseResources();

    // 绘制整张精灵到目标矩形
    // Draw a full sprite into the destination rectangle
    void DrawSprite(ID2D1RenderTarget* dc, SpriteId id, const D2D1_RECT_F& dest, float opacity = 1.0f);
    // 绘制图集中指定源区域到目标矩形
    // Draw a source region of an atlas into the destination rectangle
    void DrawAtlasRegion(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src, const D2D1_RECT_F& dest, float opacity = 1.0f);
    // [GameCSS] keyguide.css:336 .keyguide-icon：图标统一乘 #f6f0f0，计时器仍使用原始图集。
    // [GameCSS] keyguide.css:336 .keyguide-icon: multiply icons by #f6f0f0 while timers retain the original atlases.
    void DrawKeyIconRegion(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src, const D2D1_RECT_F& dest, float opacity = 1.0f);
    // 平铺绘制某个精灵填满目标矩形
    // Tile a sprite to fill the destination rectangle
    void DrawTiled(ID2D1RenderTarget* dc, SpriteId tile, const D2D1_RECT_F& dest, float opacity = 1.0f);
    // 以指定画刷对精灵做染色绘制
    // Draw a sprite tinted with the given brush
    void DrawSpriteTinted(ID2D1RenderTarget* dc, SpriteId id, const D2D1_RECT_F& dest, ID2D1Brush* tint);

    // 绘制进度仪表（填充/边框/背景三色画刷）
    // Draw a progress gauge (fill/border/back brushes)
    void DrawGauge(ID2D1RenderTarget* dc, const D2D1_RECT_F& dest, float progress,
                   ID2D1SolidColorBrush* fillBrush, ID2D1SolidColorBrush* borderBrush, ID2D1SolidColorBrush* backBrush,
                   float rangeStart = 0.0f, bool dualThumb = false);

    // 按图集枚举取位图；越界时返回 nullptr
    // Get a bitmap by atlas enum; returns nullptr when out of range
    ID2D1Bitmap* GetAtlas(AtlasId id) const {
        const auto idx = static_cast<std::size_t>(id);
        return idx < m_atlases.size() ? m_atlases[idx] : nullptr;
    }

    // 页签激活斜纹暖金画刷（tabbar.css .sub-tabbar-header-focus-bg: diagonal_01_alpha × #ffe7c4, 35px）
    // Tab-active diagonal warm-gold brush (tabbar.css .sub-tabbar-header-focus-bg: diagonal_01_alpha × #ffe7c4, 35px)
    ID2D1BitmapBrush* GetTabGlowBrush() const { return m_tabGlowBrush; }

    // [GameCSS] templatecommon.css:1685、gamecommon.css:949：原生四向材质按覆盖率扣减，并缓存上传结果。
    // [GameCSS] templatecommon.css:1685, gamecommon.css:949: subtract the native four-way material from coverage and cache the uploaded result.
    bool DrawFourWayBorder(ID2D1RenderTarget* dc, const D2D1_RECT_F& bounds, float opacity,
                          const ui::shader::FourWayMaskParams& params) {
        return m_fourWayBorder.Draw(dc, bounds, opacity, params);
    }
    ui::shader::FourWayNoiseView FourWayNoise() const { return m_fourWayBorder.Noise(); }
    std::uint64_t FourWaySurfaceBuildCount() const { return m_fourWayBorder.SurfaceBuildCount(); }

    // 滚动条颗粒画刷（对齐 cdcommon.css:75 .builtin-vscroll-thumb）
    // Scrollbar thumb grain brush (aligned with cdcommon.css:75 .builtin-vscroll-thumb)
    ID2D1BitmapBrush* GetScrollThumbBrush() const { return m_scrollThumbBrush; }

    // 真实 RGB 通道提取的噪点颗粒画刷（用于 OverNoise / 聚焦行内颗粒）
    // True RGB-channel-extracted noise grain brush (for OverNoise / focused-row grain)
    ID2D1BitmapBrush* GetNoiseGrainBrush() const { return m_noiseGrainBrush; }

    // 获取预创建平铺画刷（如 Pattern_Diagonal01Alpha 等）
    // Get pre-created tile brush (e.g. Pattern_Diagonal01Alpha)
    ID2D1BitmapBrush* GetTileBrush(SpriteId id) const;
    enum class NativeGlow { Keyguide, TabHover, TabFocus, TabLight, TabLine, TabHoverLine, TabFocusLine, ModalBackground, ModalLine, ModalDotsTop, ModalDotsBottom, RowBase, RowDiagonal, RowFocus };
    // [GameCSS] keyguide.css:319、tabbar.css:68,77,80：复用原始纹理合成和缓存，保留 RGB、mask 与 multiply。
    // [GameCSS] keyguide.css:319, tabbar.css:68,77,80: share original texture composition and caching, preserving RGB, masks and multiply.
    std::uint64_t NativeSurfaceBuildCount() const { return m_nativeSurfaceBuilds; }
    void DrawNativeGlow(ID2D1RenderTarget* dc, NativeGlow kind, const D2D1_RECT_F& bounds, float opacity, float maskOffsetX = 0);
    // [GameHTML] keyguide.thtml:53-54；[GameCSS] keyguide.css:364-376：按键外围 120% 顺时针计时器。
    // [GameHTML] keyguide.thtml:53-54; [GameCSS] keyguide.css:364-376: clockwise hold timer at 120% of the key icon.
    void DrawKeyProgress(ID2D1RenderTarget* dc, const D2D1_RECT_F& icon, bool pad, float progress);

private:
    OverlayAssets() = default;
    ~OverlayAssets() { ReleaseResources(); }

    // 从模块 RC 资源解码加载一张位图
    // Decode and load one bitmap from a module RC resource
    ID2D1Bitmap* LoadBitmapFromResource(ID2D1RenderTarget* dc, HMODULE module, int resourceId);
    // 由图集源区域创建平铺位图
    // Create a tile bitmap from an atlas source region
    ID2D1Bitmap* CreateTileBitmap(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src);
    // 由图集源区域创建染色平铺位图
    // Create a tinted tile bitmap from an atlas source region
    ID2D1Bitmap* CreateTintedTileBitmap(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src, D2D1_COLOR_F tint);

    // 图集位图表（下标与 AtlasId 一一对应）
    // Atlas bitmap table (indexed 1:1 by AtlasId)
    std::array<ID2D1Bitmap*, static_cast<std::size_t>(AtlasId::Count)> m_atlases{};
    // 平铺位图槽数量（魔法数字 6：背景/遮罩/斜纹等常用平铺块数量）
    // Tile slot count (magic number 6: number of frequently used tile blocks such as backgrounds/masks/diagonals)
    static constexpr std::size_t kTileSlotCount = 6;
    // 平铺位图槽
    // Tile bitmap slots
    std::array<ID2D1Bitmap*, kTileSlotCount> m_tiles{};
    // 平铺画刷槽
    // Tile brush slots
    std::array<ID2D1BitmapBrush*, kTileSlotCount> m_tileBrushes{};
    // 页签辉光平铺位图
    // Tab-glow tile bitmap
    ID2D1Bitmap* m_tabGlowTile = nullptr;
    // 页签辉光平铺画刷
    // Tab-glow tile brush
    ID2D1BitmapBrush* m_tabGlowBrush = nullptr;
    // [GameCSS] gamecommon.css:949-960：四向专用噪声与聚焦边框缓存，不复用 Pattern_Noise01。
    // [GameCSS] gamecommon.css:949-960: dedicated four-way noise and focus-border cache, independent of Pattern_Noise01.
    ui::shader::FourWayBorderRenderer m_fourWayBorder;
    // 滚动条颗粒平铺位图与画刷
    // Scrollbar thumb grain tile bitmap and brush
    ID2D1Bitmap* m_scrollThumbTile = nullptr;
    ID2D1BitmapBrush* m_scrollThumbBrush = nullptr;
    // 真实噪点颗粒平铺位图与画刷
    // True noise grain tile bitmap and brush
    ID2D1Bitmap* m_noiseGrainTile = nullptr;
    ID2D1BitmapBrush* m_noiseGrainBrush = nullptr;
    // WIC 图像工厂（用于解码 PNG 资源）
    // WIC imaging factory (used to decode PNG resources)
    IWICImagingFactory* m_wicFactory = nullptr;
    // 模块句柄用于初始化时解码原始 RGB，不在逐帧绘制中重新读取资源。
    // Retain the module handle to decode original RGB during initialization without re-reading resources every frame.
    HMODULE m_resourceModule = nullptr;
    std::array<ui::UiTexturePixels, 11> m_nativeGlowPixels;
    struct GlowCache {
        ID2D1Bitmap* bitmap = nullptr;
        NativeGlow kind = NativeGlow::Keyguide;
        UINT width = 0, height = 0;
        UINT capacityWidth = 0, capacityHeight = 0;
        std::uint64_t used = 0;
        float maskOffsetX = 0;
    };
    std::array<GlowCache, 32> m_nativeGlowCache{};
    std::size_t m_nextGlowCache = 0;
    std::uint64_t m_nativeSurfaceBuilds = 0;
    std::vector<std::uint8_t> m_nativeGlowScratch;
    ID2D1Layer* m_progressLayer = nullptr;
    std::array<ID2D1PathGeometry*, 360> m_progressWedges{};
    std::array<ID2D1Bitmap*, 2> m_keyIconAtlases{};
    // 记录已加载的渲染目标指针
    // Render target pointer for the currently loaded resources
    ID2D1RenderTarget*  m_loadedDc = nullptr;
    // 是否已完成资源加载
    // Whether resources have been loaded
    bool m_initialized = false;
};

} // namespace cmm
