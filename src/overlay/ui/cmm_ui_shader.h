#pragma once

#include "../cmm_overlay_assets.h"
#include "cmm_ui_theme.h"

#include <d2d1_1.h>
#include <algorithm>
#include <cmath>

// 本文件：游戏 UIMaterialCommon_CD 着色器参数化渲染辅助 —— 对齐 uimaterialparameters.xml 与 @material-param 预设
// This file: parameterized rendering helpers for the game's UIMaterialCommon_CD shader (aligned with uimaterialparameters.xml and @material-param presets).

namespace cmm::ui::shader {

// UIMaterial4WayScrollMaskParameters（itemlist.css:311 preset-list-item-focus-line / gamecommon.css:521 preset-common-deco-line）
// UIMaterial4WayScrollMaskParameters (itemlist.css:311 preset-list-item-focus-line / gamecommon.css:521 preset-common-deco-line)
struct FourWayMaskParams {
    float originalMaskRatio = 1.0f;
    float fourWayMaskRatio  = 0.5f;
    float intensity         = 1.0f;
    float falloff           = 1.0f;
    float uvTilingX         = 3.0f;
    float uvTilingY         = 3.0f;
    bool  invert            = true;
};

// UIMaterialOverNoiseParameters（uimaterialparameters.xml:22-33）
// UIMaterialOverNoiseParameters (uimaterialparameters.xml:22-33)
struct OverNoiseParams {
    float ratio      = 0.0f;
    float intensity  = 1.0f;
    float falloff    = 3.0f;
    float uvTilingX  = 1.0f;
    float uvTilingY  = 0.5f;
};

// UIMaterialNewInkEffectParameters（uimaterialparameters.xml:35-56，用于 F5 开关的水墨扩散过渡）
// UIMaterialNewInkEffectParameters (uimaterialparameters.xml:35-56, used for F5 open/close ink-spread reveal)
struct InkSpreadParams {
    float progress        = 1.0f; // 0.0 (关闭) -> 1.0 (完全展开)
    float centerRatio     = 2.5f;
    float smoothness      = 0.5f;
    float noiseIntensity  = 0.2f;
};

// 绘制全屏水墨渐隐背景（MainMenuDimmed + UIMaterialNewInkEffectParameters + OverNoise 颗粒层）
// Draw the full-screen ink backdrop (MainMenuDimmed + UIMaterialNewInkEffectParameters + OverNoise grain pass)
inline void DrawInkSpreadBackdrop(ID2D1RenderTarget* dc,
                                  const UiTheme* theme,
                                  OverlayAssets& assets,
                                  const D2D1_RECT_F& full,
                                  float openAlpha,
                                  const InkSpreadParams& ink) {
    if (!dc || !theme) return;
    const float alpha = std::clamp(openAlpha, 0.0f, 1.0f);
    if (alpha <= 0.001f) return;

    // 1. 底层暗灰幕（#151618, opacity: 0.84 * alpha，对齐实机背景 RGB(23,24,26)）
    // 1. Dark base veil (#151618, opacity: 0.84 * alpha, matching live game backdrop RGB(23,24,26))
    if (auto* baseVeil = theme->BrushByColor(D2D1::ColorF(0x15 / 255.0f, 0x16 / 255.0f, 0x18 / 255.0f, 0.84f * alpha))) {
        dc->FillRectangle(full, baseVeil);
    }

    // 2. 四周暗角（cd_commonimage_mainmenu_dimmed）与水墨扩散边缘（progress < 1 时四周暗角收缩过渡）
    // 2. Peripheral vignette (cd_commonimage_mainmenu_dimmed) + ink-spread edge modulation when progress < 1
    const float inkVignetteBoost = (1.0f - std::clamp(ink.progress, 0.0f, 1.0f)) * 0.35f;
    assets.DrawSprite(dc, SpriteId::Dimmed_MainMenu, full, (0.42f + inkVignetteBoost) * alpha);

    // 3. OverNoise 颗粒层（cd_common_pattern_noise_01 1:1 预乘暗底噪点 + 轻量绿通道颗粒，避免过亮冲淡暗底）
    // 3. OverNoise grain pass (cd_common_pattern_noise_01 1:1 premultiplied dark noise + subtle green-channel grain)
    assets.DrawTiled(dc, SpriteId::Tile_Noise_Dark, full, 0.52f * alpha);
    if (auto* grain = assets.GetNoiseGrainBrush()) {
        const float prevOp = grain->GetOpacity();
        grain->SetOpacity(0.045f * alpha);
        dc->FillRectangle(full, grain);
        grain->SetOpacity(prevOp);
    } else {
        assets.DrawTiled(dc, SpriteId::Pattern_Noise01, full, 0.045f * alpha);
    }
}

// 绘制 4-way 噪点调制金边（严格对齐 settingsview.css:36-39 4px border-radius:3px + itemlist.css:311 preset-list-item-focus-line）
// Draw the 4-way noise-modulated gold border (aligned with settingsview.css:36-39 4px border-radius:3px + itemlist.css:311 preset-list-item-focus-line)
inline void DrawFocusedBorder4Way(ID2D1RenderTarget* dc,
                                  const UiTheme* theme,
                                  OverlayAssets& assets,
                                  const D2D1_RECT_F& rowBounds,
                                  float borderAlpha,
                                  const FourWayMaskParams& params) {
    if (!dc || !theme) return;
    const float a = std::clamp(borderAlpha, 0.0f, 1.0f);
    if (a <= 0.001f) return;

    // 实机截图像素实测：游戏原生金边核心可见宽度约为 2.2px（1080p 逻辑坐标），圆角 3px；
    // 向内缩进 1.1px 并用 2.2px 描边，精确复刻游戏锐利而不臃肿的金边粗细
    // Live screenshot measurement: visible crisp core of the game's gold border is ~2.2px (1080p logical), 3px radius;
    // inset by 1.1px and stroke 2.2px to match the game's crisp proportion instead of an overly thick 4.4px bar
    const D2D1_RECT_F strokeRect = D2D1::RectF(
        std::floor(rowBounds.left) + 1.1f,
        std::floor(rowBounds.top) + 1.1f,
        std::floor(rowBounds.right) - 1.1f,
        std::floor(rowBounds.bottom) - 1.1f
    );
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(strokeRect, 3.0f, 3.0f);

    // 直接使用 4-Way 噪点调制金边画刷绘制 2.2px 边框
    // Stroke 2.2px border directly with the 4-way noise-modulated gold brush
    if (auto* goldTex = assets.GetGoldBorderBrush()) {
        const float prevOp = goldTex->GetOpacity();
        D2D1_MATRIX_3X2_F prevXf{};
        goldTex->GetTransform(&prevXf);
        const float sc = 1.0f / std::max(1.0f, params.uvTilingX * 0.5f);
        goldTex->SetTransform(D2D1::Matrix3x2F::Scale(sc, sc));
        goldTex->SetOpacity(std::clamp(0.98f * params.intensity * a, 0.0f, 1.0f));
        dc->DrawRoundedRectangle(rr, goldTex, 2.2f);
        goldTex->SetTransform(prevXf);
        goldTex->SetOpacity(prevOp);
    } else if (auto* baseGold = theme->BrushByColor(D2D1::ColorF(250.0f / 255.0f, 224.0f / 255.0f, 170.0f / 255.0f, 0.92f * a))) {
        dc->DrawRoundedRectangle(rr, baseGold, 2.2f);
    }
}

} // namespace cmm::ui::shader
