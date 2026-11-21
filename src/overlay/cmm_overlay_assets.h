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

    bool LoadResources(ID2D1RenderTarget* dc, HMODULE module);
    void ReleaseResources();

    void DrawSprite(ID2D1RenderTarget* dc, SpriteId id, const D2D1_RECT_F& dest, float opacity = 1.0f);
    void DrawAtlasRegion(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src, const D2D1_RECT_F& dest, float opacity = 1.0f);
    void DrawTiled(ID2D1RenderTarget* dc, SpriteId tile, const D2D1_RECT_F& dest, float opacity = 1.0f);
    void DrawSpriteTinted(ID2D1RenderTarget* dc, SpriteId id, const D2D1_RECT_F& dest, ID2D1Brush* tint);

    void DrawGauge(ID2D1RenderTarget* dc, const D2D1_RECT_F& dest, float progress,
                   ID2D1SolidColorBrush* fillBrush, ID2D1SolidColorBrush* borderBrush, ID2D1SolidColorBrush* backBrush);

    ID2D1Bitmap* GetAtlas(AtlasId id) const {
        const auto idx = static_cast<std::size_t>(id);
        return idx < m_atlases.size() ? m_atlases[idx] : nullptr;
    }

    // 页签激活斜纹暖金画刷（tabbar.css .sub-tabbar-header-focus-bg: diagonal_01_alpha × #ffe7c4, 35px）
    ID2D1BitmapBrush* GetTabGlowBrush() const { return m_tabGlowBrush; }

private:
    OverlayAssets() = default;
    ~OverlayAssets() { ReleaseResources(); }

    ID2D1Bitmap* LoadBitmapFromResource(ID2D1RenderTarget* dc, HMODULE module, int resourceId);
    ID2D1Bitmap* CreateTileBitmap(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src);
    ID2D1Bitmap* CreateTintedTileBitmap(ID2D1RenderTarget* dc, AtlasId atlas, const D2D1_RECT_F& src, D2D1_COLOR_F tint);

    std::array<ID2D1Bitmap*, static_cast<std::size_t>(AtlasId::Count)> m_atlases{};
    static constexpr std::size_t kTileSlotCount = 6;
    std::array<ID2D1Bitmap*, kTileSlotCount> m_tiles{};
    std::array<ID2D1BitmapBrush*, kTileSlotCount> m_tileBrushes{};
    ID2D1Bitmap* m_tabGlowTile = nullptr;
    ID2D1BitmapBrush* m_tabGlowBrush = nullptr;
    IWICImagingFactory* m_wicFactory = nullptr;
    bool m_initialized = false;
};

} // namespace cmm
