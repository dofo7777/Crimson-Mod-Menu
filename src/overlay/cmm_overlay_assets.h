#pragma once

#include "cmm_sprite_catalog.h"
#include "core/cmm_log.h"
#include "ui/cmm_ui_fourway.h"
#include "ui/cmm_ui_texture.h"

#include "rendering/cmm_gfx.h"
#include <windows.h>
#include <array>
#include <map>

// 本文件：OverlayAssets 图集与精灵渲染管理器声明 —— 解码内嵌 WebP 图集、平铺块与页签辉光画刷，并提供精灵/仪表绘制接口
// This file: declares the OverlayAssets atlas & sprite manager — decodes embedded WebP atlases, tile blocks and the tab-glow brush, and provides sprite/gauge drawing APIs.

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
    bool LoadResources(gfx::Surface* dc, HMODULE module);
    // 在后台线程预解码全部 WebP 图集像素，避免首次打开或重绑渲染目标时在 Present 线程解码
    // Pre-decode all WebP atlas pixels on a background thread so first open or render-target rebinds never decode on the Present thread
    void PrewarmWebpResources(HMODULE module);
    // 释放全部位图/画刷资源
    // Release all bitmap/brush resources
    void ReleaseResources();

    // 从内嵌光标贴图构建并缓存系统硬件光标（HCURSOR），失败返回 nullptr
    // Build and cache the OS hardware cursor (HCURSOR) from the embedded cursor texture; returns nullptr on failure
    HCURSOR GetSystemMenuCursor(HMODULE module = nullptr);

    // 绘制整张精灵到目标矩形
    // Draw a full sprite into the destination rectangle
    void DrawSprite(gfx::Surface* dc, SpriteId id, const gfx::Rect& dest, float opacity = 1.0f);
    // 绘制图集中指定源区域到目标矩形
    // Draw a source region of an atlas into the destination rectangle
    void DrawAtlasRegion(gfx::Surface* dc, AtlasId atlas, const gfx::Rect& src, const gfx::Rect& dest, float opacity = 1.0f);
    // [GameCSS] keyguide.css:336 .keyguide-icon：图标统一乘 #f6f0f0，计时器仍使用原始图集。
    // [GameCSS] keyguide.css:336 .keyguide-icon: multiply icons by #f6f0f0 while timers retain the original atlases.
    void DrawKeyIconRegion(gfx::Surface* dc, AtlasId atlas, const gfx::Rect& src, const gfx::Rect& dest, float opacity = 1.0f);
    // 平铺绘制某个精灵填满目标矩形
    // Tile a sprite to fill the destination rectangle
    void DrawTiled(gfx::Surface* dc, SpriteId tile, const gfx::Rect& dest, float opacity = 1.0f);
    // 以指定画刷对精灵做染色绘制
    // Draw a sprite tinted with the given brush
    void DrawSpriteTinted(gfx::Surface* dc, SpriteId id, const gfx::Rect& dest, gfx::Brush* tint);

    // [GameCSS] itemquickslotview2.css:474 .radial-cursor-line：background-repeat: repeat-x，background-size: 270px 9px。
    // [GameCSS] itemquickslotview2.css:474 .radial-cursor-line: background-repeat: repeat-x and background-size: 270px 9px.
    // 按自然宽度裁切位图首段，用于游戏里横向平铺的指针线；naturalWidth <= 0 时绘制整张位图。
    // Crop the bitmap's head to the given natural width for the game's tiled pointer line; naturalWidth <= 0 draws it whole.
    void DrawBitmapHead(gfx::Surface* dc, gfx::Bitmap* bitmap, const gfx::Rect& dest,
                        float naturalWidth = 0.0f, float opacity = 1.0f);

    // [GameHTML] itemquickslotview2.html:55-57；[GameCSS] cdcommon.css:9,109：轮盘专用噪点暗角，透明度参数来自视图动画轨道。
    // [GameHTML] itemquickslotview2.html:55-57; [GameCSS] cdcommon.css:9,109: wheel noise vignette, with opacity supplied by the view animation track.
    void DrawRadialBackdrop(gfx::Surface* dc, const gfx::Rect& bounds, float opacity);
    // [GameCSS] templatecommon.css:1907,1912,1918：标题独立于环体缩放，背景与符文分别使用其动画透明度。
    // [GameCSS] templatecommon.css:1907,1912,1918: the header stays independent of wheel scaling; background and runes use their separate animation opacities.
    void DrawRadialHeaderChrome(gfx::Surface* dc, gfx::Point center, float opacity, float runeOpacity);
    // [GameHTML] keyguide.thtml:571-573,593-595；[GameCSS] templatecommon.css:355-363：
    // [GameHTML] keyguide.thtml:571-573,593-595; [GameCSS] templatecommon.css:355-363:
    // 普通与聚焦态使用中央 02 及两侧 01、03，按下态隐藏中央并绘制独立的 04、06 两侧底板。
    // normal and focus use center 02 and sides 01 & 03; pressed hides center and draws separate 04 & 06 sides.
    void DrawInteractionBubble(gfx::Surface* dc, const gfx::Rect& centerPlate,
                               const gfx::Rect& leftPlate, const gfx::Rect& rightPlate, bool trigger, bool focus);
    // [GameCSS] itemquickslotview2.css:152-154：选中底板、圆环与光晕按各自尺寸和时间动画绘制。
    // [GameCSS] itemquickslotview2.css:152-154: draw the checked plate, ring and light at their own sizes and animation times.
    // [GameHTML] itemquickslotview2.html:285-291：焦点位于 180×54px HeaderTextWrap 内。
    // [GameHTML] itemquickslotview2.html:285-291: focus layers sit inside the 180x54px HeaderTextWrap.
    void DrawRadialHeaderFocus(gfx::Surface* dc, float centerX, float textBottom, ULONGLONG elapsed);

    // 绘制进度仪表（填充/边框/背景三色画刷）
    // Draw a progress gauge (fill/border/back brushes)
    void DrawGauge(gfx::Surface* dc, const gfx::Rect& dest, float progress,
                   gfx::Brush* fillBrush, gfx::Brush* borderBrush, gfx::Brush* backBrush,
                   float rangeStart = 0.0f, bool dualThumb = false);

    // 图集是否已解码就绪；越界或未加载返回 false
    // Whether an atlas is decoded and ready; false when out of range or not loaded
    bool HasAtlas(AtlasId id) const {
        const auto idx = static_cast<std::size_t>(id);
        return idx < m_atlasLoaded.size() && m_atlasLoaded[idx];
    }

    // 取图集子区域的驻留位图：按需裁剪登记，裁剪外扩 1px 使线性采样与整图驻留一致，
    // 同时把源矩形平移到该裁剪位图空间。
    // Resident bitmap of one atlas sub-rect: cropped and registered on demand, inflated by 1px so linear
    // sampling matches whole-atlas residency; the source rect is translated into the crop's space.
    gfx::Bitmap* GetAtlasCrop(gfx::Surface* dc, AtlasId atlas, const gfx::Rect& src, gfx::Rect* adjustedSrc);

    // 页签激活斜纹暖金画刷（tabbar.css .sub-tabbar-header-focus-bg: diagonal_01_alpha × #ffe7c4, 35px）
    // Tab-active diagonal warm-gold brush (tabbar.css .sub-tabbar-header-focus-bg: diagonal_01_alpha × #ffe7c4, 35px)
    gfx::Brush* GetTabGlowBrush() const { return m_tabGlowBrush; }

    // [GameCSS] templatecommon.css:1685、gamecommon.css:949：原生四向材质按覆盖率扣减，并缓存上传结果。
    // [GameCSS] templatecommon.css:1685, gamecommon.css:949: subtract the native four-way material from coverage and cache the uploaded result.
    bool DrawFourWayBorder(gfx::Surface* dc, const gfx::Rect& bounds, float opacity,
                          const ui::shader::FourWayMaskParams& params) {
        return m_fourWayBorder.Draw(dc, bounds, opacity, params);
    }
    ui::shader::FourWayNoiseView FourWayNoise() const { return m_fourWayBorder.Noise(); }
    std::uint64_t FourWaySurfaceBuildCount() const { return m_fourWayBorder.SurfaceBuildCount(); }

    // 滚动条颗粒画刷（对齐 cdcommon.css:75 .builtin-vscroll-thumb）
    // Scrollbar thumb grain brush (aligned with cdcommon.css:75 .builtin-vscroll-thumb)
    gfx::Brush* GetScrollThumbBrush() const { return m_scrollThumbBrush; }

    // 真实 RGB 通道提取的噪点颗粒画刷（用于 OverNoise / 聚焦行内颗粒）
    // True RGB-channel-extracted noise grain brush (for OverNoise / focused-row grain)
    gfx::Brush* GetNoiseGrainBrush() const { return m_noiseGrainBrush; }

    // 获取预创建平铺画刷（如 Pattern_Diagonal01Alpha 等）
    // Get pre-created tile brush (e.g. Pattern_Diagonal01Alpha)
    gfx::Brush* GetTileBrush(SpriteId id) const;
    // [GameCSS] knowledgepanel2.css:163 .knowledge-info-image-ink-bg：水墨底（底图 × #d4d4d4，alpha 取自水墨遮罩）。
    // [GameCSS] knowledgepanel2.css:163 .knowledge-info-image-ink-bg: ink plate (base image x #d4d4d4 with the ink mask alpha).
    gfx::Bitmap* KnowledgeInkPlate() const { return m_knowledgeInkPlate; }
    // [GameCSS] knowledgepanel2.css:188、templatecommon.css:588：圆噪点装饰（noise_02 × 遮罩，10% 不透明度）。
    // [GameCSS] knowledgepanel2.css:188, templatecommon.css:588: noise circle (noise_02 x mask at 10% opacity).
    gfx::Bitmap* KnowledgeNoiseCircle() const { return m_knowledgeNoiseCircle; }
    // [GameCSS] knowledgepanel2.css:191、templatecommon.css:587：横向装饰线（噪点 × #f6f0f0、5%，两端 100px 渐隐）。
    // [GameCSS] knowledgepanel2.css:191, templatecommon.css:587: horizontal deco line (noise x #f6f0f0 at 5%, 100px fade at both ends).
    gfx::Bitmap* KnowledgeDecoLineHorizontal() const { return m_knowledgeDecoLineHorizontal; }
    // [GameCSS] templatecommon.css:589：纵向装饰线（噪点 × #f6f0f0、5%，上下 50px 渐隐）。
    // [GameCSS] templatecommon.css:589: vertical deco line (noise x #f6f0f0 at 5%, 50px fade at both ends).
    gfx::Bitmap* KnowledgeDecoLineVertical() const { return m_knowledgeDecoLineVertical; }
    // [GameCSS] knowledgepanel2.css:192：无图变体的左侧竖装饰线（同上，1×180px、上下 50px 渐隐）。
    // [GameCSS] knowledgepanel2.css:192: left vertical line of the image-less variant (same rules, 1x180px with a 50px fade at both ends).
    gfx::Bitmap* KnowledgeDecoLineVerticalShort() const { return m_knowledgeDecoLineVerticalShort; }
    // [GameCSS] itemquickslotview2.css:474-477：轮盘指针的线身、中心点、尖端与命中箭头，按 #c0a778 正片叠底预合成。
    // [GameCSS] itemquickslotview2.css:474-477: radial pointer line, center dot, tip and hit arrow, precomposed with the #c0a778 multiply.
    gfx::Bitmap* RadialCursorLine() const { return m_radialCursorLine; }
    gfx::Bitmap* RadialCursorPoint() const { return m_radialCursorPoint; }
    gfx::Bitmap* RadialCursorTip() const { return m_radialCursorTip; }
    gfx::Bitmap* RadialCursorArrow() const { return m_radialCursorArrow; }
    enum class NativeGlow { Keyguide, TabHover, TabFocus, TabLight, TabLine, TabHoverLine, TabFocusLine, ModalBackground, ModalLine, ModalDotsTop, ModalDotsBottom,
        // [GameCSS] itemquickslotview2.css:59 轮盘中心线：250x1 噪点线、mask-gradient-width 100px（与弹窗装饰线的 200px 不同）。
        // [GameCSS] itemquickslotview2.css:59 wheel center rule: a 250x1 noise line with mask-gradient-width 100px (unlike the modal rule's 200px).
        ItemTooltipLine,
        RowBase, RowDiagonal, RowFocus,
        // [GameCSS] cdcommon.css:9,56,109；templatecommon.css:1907,1918：轮盘暗角、标题噪点和符文缓存。
        // [GameCSS] cdcommon.css:9,56,109; templatecommon.css:1907,1918: wheel vignette, header noise and rune caches.
        SettingsBackdrop, RadialBackdrop, RadialHeader, RadialRune,
        ToastShort0, ToastShort1, ToastPanel, EventGradation, EventTextLine, EventLine1, EventLine2, EventLine3, EventLine4, EventLine5 };
    // [GameCSS] keyguide.css:319、tabbar.css:68,77,80：复用原始纹理合成和缓存，保留 RGB、mask 与 multiply。
    // [GameCSS] keyguide.css:319, tabbar.css:68,77,80: share original texture composition and caching, preserving RGB, masks and multiply.
    std::uint64_t NativeSurfaceBuildCount() const { return m_nativeSurfaceBuilds; }
    void DrawNativeGlow(gfx::Surface* dc, NativeGlow kind, const gfx::Rect& bounds, float opacity, float maskOffsetX = 0, const gfx::Rect* composeBounds = nullptr);
    // [GameHTML] keyguide.thtml:53-54；[GameCSS] keyguide.css:360-375：按键外围 120% 顺时针计时器。
    // [GameHTML] keyguide.thtml:53-54; [GameCSS] keyguide.css:360-375: clockwise hold timer at 120% of the key icon.
    void DrawKeyProgress(gfx::Surface* dc, const gfx::Rect& icon, bool pad, float progress);

private:
    OverlayAssets() = default;
    // 进程直接退出时跳过 ReleaseResources()，避免在加载器锁内释放 GPU 位图与图集资源
    // Skip ReleaseResources() during process termination to avoid releasing GPU bitmap and atlas resources under the loader lock
    ~OverlayAssets() { if (!IsProcessTerminating()) ReleaseResources(); }

    // 由图集源区域创建平铺位图
    // Create a tile bitmap from an atlas source region
    gfx::Bitmap* CreateTileBitmap(gfx::Surface* dc, AtlasId atlas, const gfx::Rect& src);
    // 按需把图集子区域裁剪成常驻位图（外扩 1px，源矩形平移到裁剪空间）
    // Crop one atlas sub-rect into a resident bitmap on demand (inflated by 1px, source rect translated)
    gfx::Bitmap* AtlasCropBitmap(gfx::Surface* dc, std::size_t atlasIdx, bool keyTint,
                                 const gfx::Rect& src, gfx::Rect* adjustedSrc);
    // 由图集源区域创建染色平铺位图
    // Create a tinted tile bitmap from an atlas source region
    gfx::Bitmap* CreateTintedTileBitmap(gfx::Surface* dc, AtlasId atlas, const gfx::Rect& src, gfx::Color tint);
    // [GameCSS] knowledgepanel2.css:174：把底图按 multiply 合成到不透明底色，生成整块可平铺材质。
    // [GameCSS] knowledgepanel2.css:174: multiply the tile into an opaque base color and produce a fully tileable block.
    gfx::Bitmap* CreateBaseTileBitmap(gfx::Surface* dc, AtlasId atlas, const gfx::Rect& src, gfx::Color base);
    // [GameCSS] knowledgepanel2.css:163,188、templatecommon.css:587-589：按遮罩、不透明度、multiply 底色与边缘渐隐合成预乘材质。
    // [GameCSS] knowledgepanel2.css:163,188, templatecommon.css:587-589: compose a premultiplied material from mask, opacity, multiply tint and edge fades.
    // [GameCSS] itemquickslotview2.css:474-477：任意图集精灵按 multiply 染色后生成独立位图（指针四件套使用）。
    // [GameCSS] itemquickslotview2.css:474-477: build a standalone bitmap from any atlas sprite multiplied by a tint (used by the four pointer parts).
    gfx::Bitmap* CreateSpriteMultiplyBitmap(gfx::Surface* dc, SpriteId sprite, gfx::Color tint);
    gfx::Bitmap* CreateMaskedMaterial(gfx::Surface* dc, const SpriteInfo& source, bool tile,
                                      const SpriteInfo* mask, float opacity, const gfx::Color* tint,
                                      float fadeX, float fadeY, UINT width, UINT height);
    // [GameHTML] keyguide.thtml:54 fillmode=clockwise：按角度缓存被扇形裁掉的进度环。
    // [GameHTML] keyguide.thtml:54 fillmode=clockwise: cache the progress ring clipped to a pie sector per angle.
    // 覆盖率在 CPU 上累积后注册为位图，取代原来的路径几何遮罩图层。
    // Coverage accumulates on the CPU and is registered as a bitmap, replacing the former path-geometry layer mask.
    gfx::Bitmap* ProgressWedge(gfx::Surface* dc, bool pad, unsigned degree);
    // [GameCSS] settingsview.css:57 #MainMenuDimmed.setting-mask-image：无遮罩，原尺寸 256px 噪点正片叠底 #171717。
    // [GameCSS] settingsview.css:57 #MainMenuDimmed.setting-mask-image: no mask, native 256px noise multiplied by #171717.
    // 全屏节点远超界面图集，改用平铺画刷逐块铺放，避免一次性合成出无法驻留的超大位图。
    // The full-screen node far exceeds the UI atlas, so a tiled brush lays it out block by block instead of baking an
    // oversized bitmap that could never stay resident.
    bool DrawTiledNoiseBackdrop(gfx::Surface* dc, const gfx::Rect& bounds, float opacity);

    // 图集解码就绪标志（下标与 AtlasId 一一对应）；位图按绘制到的子区域裁剪登记，整图不再驻留。
    // Atlas decode-ready flags (indexed 1:1 by AtlasId); bitmaps are cropped and registered per drawn
    // sub-rect, so whole atlases no longer stay resident.
    std::array<bool, static_cast<std::size_t>(AtlasId::Count)> m_atlasLoaded{};
    // 子区域裁剪缓存：键为 (图集下标, 键盘图标染色, 裁剪矩形)，值为常驻位图；裁剪位图保持存活，
    // 因此批次内的图集标识稳定，跨帧只登记一次。
    // Sub-rect crop cache: key is (atlas index, key-icon tint, crop rect), value is the resident bitmap.
    // Crop bitmaps stay alive, so the batch's atlas identity is stable and registers once across frames.
    struct AtlasCropKey {
        int atlas = 0;
        int keyTint = 0;
        int x = 0, y = 0, w = 0, h = 0;
        bool operator<(const AtlasCropKey& o) const {
            if (atlas != o.atlas) return atlas < o.atlas;
            if (keyTint != o.keyTint) return keyTint < o.keyTint;
            if (x != o.x) return x < o.x;
            if (y != o.y) return y < o.y;
            if (w != o.w) return w < o.w;
            return h < o.h;
        }
    };
    std::map<AtlasCropKey, gfx::Bitmap*> m_atlasCrops;
    // 平铺位图槽数量（魔法数字 6：背景/遮罩/斜纹等常用平铺块数量）
    // Tile slot count (magic number 6: number of frequently used tile blocks such as backgrounds/masks/diagonals)
    // 平铺位图槽数量（魔法数字 8：背景/遮罩/斜纹/知识弹窗材质等常用平铺块数量）
    // Tile slot count (magic number 8: number of frequently used tile blocks such as backgrounds/masks/diagonals/knowledge-popup materials)
    static constexpr std::size_t kTileSlotCount = 8;
    // 平铺位图槽
    // Tile bitmap slots
    std::array<gfx::Bitmap*, kTileSlotCount> m_tiles{};
    // 平铺画刷槽
    // Tile brush slots
    std::array<gfx::Brush*, kTileSlotCount> m_tileBrushes{};
    // [GameCSS] knowledgepanel2.css:163,188、templatecommon.css:587-589：知识弹窗的合成材质。
    // [GameCSS] knowledgepanel2.css:163,188, templatecommon.css:587-589: composed knowledge popup materials.
    gfx::Bitmap* m_knowledgeInkPlate = nullptr;
    gfx::Bitmap* m_knowledgeNoiseCircle = nullptr;
    gfx::Bitmap* m_knowledgeDecoLineHorizontal = nullptr;
    gfx::Bitmap* m_knowledgeDecoLineVertical = nullptr;
    gfx::Bitmap* m_knowledgeDecoLineVerticalShort = nullptr;
    gfx::Bitmap* m_radialCursorLine = nullptr;
    gfx::Bitmap* m_radialCursorPoint = nullptr;
    gfx::Bitmap* m_radialCursorTip = nullptr;
    gfx::Bitmap* m_radialCursorArrow = nullptr;
    // 按层缓存普通与按下底板，默认、聚焦和按下分别选择对应纹理。
    // Cache normal and pressed layers separately; default, focus and pressed select their matching textures.
    std::array<std::array<gfx::Bitmap*, 3>, 2> m_interactionBubble{};
    // 按下态的两侧原图位图与普通态分开缓存。
    // Pressed-side original bitmaps are cached separately from the normal state.
    std::array<gfx::Bitmap*, 2> m_interactionBubbleTrigger{};
    std::array<ui::UiTexturePixels, 3> m_interactionBubbleSides{};
    std::array<ui::UiTexturePixels, 2> m_interactionBubbleTriggerSides{};
    ui::UiTexturePixels m_interactionBubbleCenter;
    // 页签辉光平铺位图
    // Tab-glow tile bitmap
    gfx::Bitmap* m_tabGlowTile = nullptr;
    // 页签辉光平铺画刷
    // Tab-glow tile brush
    gfx::Brush* m_tabGlowBrush = nullptr;
    // [GameCSS] gamecommon.css:949-960：四向专用噪声与聚焦边框缓存，不复用 Pattern_Noise01。
    // [GameCSS] gamecommon.css:949-960: dedicated four-way noise and focus-border cache, independent of Pattern_Noise01.
    ui::shader::FourWayBorderRenderer m_fourWayBorder;
    // 滚动条颗粒平铺位图与画刷
    // Scrollbar thumb grain tile bitmap and brush
    gfx::Bitmap* m_scrollThumbTile = nullptr;
    gfx::Brush* m_scrollThumbBrush = nullptr;
    // 真实噪点颗粒平铺位图与画刷
    // True noise grain tile bitmap and brush
    gfx::Bitmap* m_noiseGrainTile = nullptr;
    gfx::Brush* m_noiseGrainBrush = nullptr;
    // 全屏暗色底纹的 256px 噪点平铺位图与画刷（#171717 正片叠底）
    // 256px noise tile bitmap and brush for the full-screen dark backdrop (with the #171717 multiply)
    gfx::Bitmap* m_backdropNoiseTile = nullptr;
    gfx::Brush* m_backdropNoiseBrush = nullptr;
    // 模块句柄用于初始化时解码原始 RGB，不在逐帧绘制中重新读取资源。
    // Retain the module handle to decode original RGB during initialization without re-reading resources every frame.
    HMODULE m_resourceModule = nullptr;
    std::array<ui::UiTexturePixels, 24> m_nativeGlowPixels;
    struct GlowCache {
        gfx::Bitmap* bitmap = nullptr;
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
    // [GameHTML] keyguide.thtml:54 fillmode=clockwise：缓存单位圆扇区裁剪后的进度环位图。
    // [GameHTML] keyguide.thtml:54 fillmode=clockwise: cache progress-ring bitmaps already clipped to the unit-circle sector.
    // 角度按 kProgressWedgeStep 量化：每档一张位图，避免逐帧新建纹理而上报界面图集。
    // 1 度一档：359 度不再被钳回 358，相邻档位的阶梯也减半。
    // Angles quantize by kProgressWedgeStep: one bitmap per step so no per-frame texture is registered in the UI atlas.
    // One degree per step: 359 degrees no longer clamps back to 358, and the step between neighbouring
    // entries halves.
    static constexpr unsigned kProgressWedgeStep = 1;
    static constexpr unsigned kProgressWedgeCount = 360 / kProgressWedgeStep;
    std::array<std::array<gfx::Bitmap*, kProgressWedgeCount>, 2> m_progressWedges{};
    // 楔形缓存的图集版本键：每个条目记录构建它时所基于的图集版本，
    // 图集重新解码（LoadResources 重跑解码循环）后版本推进，旧楔形按失配重建而不是继续使用陈旧像素。
    // Atlas-version key of the wedge cache: each entry records the atlas revision it was built from;
    // re-running the decode loop in LoadResources advances the revision, and stale entries rebuild on
    // mismatch instead of keep serving old pixels.
    std::array<std::array<std::uint64_t, kProgressWedgeCount>, 2> m_progressWedgeRevisions{};
    // 图集内容版本：单调计数，每次 LoadResources 真正重解码图集时递增。
    // Atlas content revision: a monotonic counter bumped whenever LoadResources actually re-decodes atlases.
    std::uint64_t m_atlasRevision = 0;
    // 是否已完成资源加载
    // Whether resources have been loaded
    bool m_initialized = false;
};

} // namespace cmm
