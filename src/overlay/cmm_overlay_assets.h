#pragma once

#include "cmm_sprite_catalog.h"

#include <d2d1_1.h>
#include <wincodec.h>
#include <windows.h>
#include <array>

namespace cmm {

// 图集与精灵渲染管理
class OverlayAssets {
public:
    static OverlayAssets& Instance();

    // 从内嵌资源加载图集至 Direct2D 纹理
    bool LoadResources(ID2D1RenderTarget* dc, HMODULE module);
    void ReleaseResources();

    // 绘制单个图集图标
    void DrawSprite(ID2D1RenderTarget* dc, SpriteId id, const D2D1_RECT_F& dest, float opacity = 1.0f);

    // 直接按图集子矩形绘制（用于按键图标等动态 rect，atlas + srcRect → dest）
    void DrawAtlasRegion(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src, const D2D1_RECT_F& dest, float opacity = 1.0f);

    // 按图集子矩形以纯色着色绘制（FillOpacityMask，等价 CSS background-color + multiply）
    void DrawAtlasRegionTinted(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src, const D2D1_RECT_F& dest, ID2D1Brush* tint);

    // 平铺绘制图集中的小图块（图块大小 = src 矩形尺寸，铺满 dest）
    void DrawTiled(ID2D1RenderTarget* dc, SpriteId tile, const D2D1_RECT_F& dest, float opacity = 1.0f);

    // 以纯色着色绘制图集图标（等价 CSS background-color + background-blend-mode: multiply）
    void DrawSpriteTinted(ID2D1RenderTarget* dc, SpriteId id, const D2D1_RECT_F& dest, ID2D1Brush* tint);

    // 绘制金色噪点分割线（完全复刻 cd_common_decoline_gradient_right_01）
    void DrawDecoLine(ID2D1RenderTarget* dc, const D2D1_RECT_F& dest, float opacity = 1.0f);

    // 绘制滑条背景与斜向噪点纹理
    void DrawSliderTrack(ID2D1RenderTarget* dc, const D2D1_RECT_F& dest, float progress, ID2D1SolidColorBrush* fillBrush, ID2D1SolidColorBrush* trackBrush);

    // 游戏 gauge（.common-gauge-bar-back 1px #6c6c6c 边框 + .common-gauge-bar-front #f3f0e1 噪点填充
    // + cd_common_slider_cursor00 光标 11x19，dest 高度应为 5px）
    void DrawGauge(ID2D1RenderTarget* dc, const D2D1_RECT_F& dest, float progress,
                   ID2D1SolidColorBrush* fillBrush, ID2D1SolidColorBrush* borderBrush, ID2D1SolidColorBrush* backBrush);

    ID2D1Bitmap* GetAtlas(AtlasId id) const {
        const auto idx = static_cast<std::size_t>(id);
        return idx < m_atlases.size() ? m_atlases[idx] : nullptr;
    }

    // 噪点平铺画刷（供聚焦边框等做材质颗粒不透明遮罩）
    ID2D1BitmapBrush* GetNoiseBrush() const { return m_tileBrushes[0]; }
    // 页签激活斜纹暖金画刷（tabbar.css .sub-tabbar-header-focus-bg: diagonal_01_alpha × #ffe7c4, 35px）
    ID2D1BitmapBrush* GetTabGlowBrush() const { return m_tabGlowBrush; }
    // 设置行水墨轮廓遮罩画刷（将 cd_ink_bg_setting_list_mask 映射到 dest）
    ID2D1BitmapBrush* GetInkMaskBrush(const D2D1_RECT_F& dest);
    // 半圆光晕遮罩画刷（将 cd_common_bg_circle_half_01 映射到 dest）
    ID2D1BitmapBrush* GetCircleHalfMaskBrush(const D2D1_RECT_F& dest);

private:
    OverlayAssets() = default;
    ~OverlayAssets() { ReleaseResources(); }

    ID2D1Bitmap* LoadBitmapFromResource(ID2D1RenderTarget* dc, HMODULE module, int resourceId);
    // 从图集中裁剪出平铺小图块位图
    ID2D1Bitmap* CreateTileBitmap(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src);
    ID2D1Bitmap* CreateTintedTileBitmap(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src, D2D1_COLOR_F tint);

    std::array<ID2D1Bitmap*, static_cast<std::size_t>(AtlasId::Count)> m_atlases{};
    // 平铺图块缓存（Noise01 / Diagonal01Alpha / Diagonal02 / Noise_Dark / Noise_GaugeBack / Band_Diag）
    static constexpr std::size_t kTileSlotCount = 6;
    std::array<ID2D1Bitmap*, kTileSlotCount> m_tiles{};
    std::array<ID2D1BitmapBrush*, kTileSlotCount> m_tileBrushes{};
    ID2D1Bitmap* m_tabGlowTile = nullptr;
    ID2D1BitmapBrush* m_tabGlowBrush = nullptr;
    ID2D1Bitmap* m_inkMaskBitmap = nullptr;
    ID2D1BitmapBrush* m_inkMaskBrush = nullptr;
    ID2D1Bitmap* m_circleHalfMaskBitmap = nullptr;
    ID2D1BitmapBrush* m_circleHalfMaskBrush = nullptr;
    IWICImagingFactory* m_wicFactory = nullptr;
    bool m_initialized = false;
};

} // namespace cmm
