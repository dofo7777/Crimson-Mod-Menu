#pragma once

#include "../cmm_overlay_assets.h"
#include "cmm_ui_theme.h"

#include <d2d1_1.h>
#include <algorithm>
#include <cmath>

// 本文件：游戏 UIMaterialCommon_CD 着色器参数化渲染辅助 —— 对齐 uimaterialparameters.xml 与 @material-param 预设
// This file: parameterized rendering helpers for the game's UIMaterialCommon_CD shader (aligned with uimaterialparameters.xml and @material-param presets).

namespace cmm::ui::shader {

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

// [GameCSS] templatecommon.css:1514,1685 与 gamecommon.css:949-960：专用四向噪声按屏幕坐标扣减 4px 金边覆盖率。
// [GameCSS] templatecommon.css:1514,1685 and gamecommon.css:949-960: subtract dedicated four-way screen noise from 4px gold-border coverage.
inline void DrawFocusedBorder4Way(ID2D1RenderTarget* dc,
                                  const UiTheme* theme,
                                  OverlayAssets& assets,
                                  const D2D1_RECT_F& rowBounds,
                                  float borderAlpha,
                                  const FourWayMaskParams& params) {
    if (!dc || !theme || borderAlpha <= 0.0f) return;
    if (!assets.DrawFourWayBorder(dc, rowBounds, std::clamp(borderAlpha, 0.0f, 1.0f), params)) {
        // [GameCSS] templatecommon.css:1514：素材或目标失败时保留 4px/#f9d598 焦点提示；此回退不含颗粒。
        // [GameCSS] templatecommon.css:1514: preserve the 4px/#f9d598 focus cue on asset or target failure; this fallback has no grain.
        if (auto* gold = theme->BrushByColor(D2D1::ColorF(249.0f / 255.0f, 213.0f / 255.0f, 152.0f / 255.0f,
                                                       std::clamp(borderAlpha, 0.0f, 1.0f)))) {
            const auto center = D2D1::RectF(rowBounds.left + 2.0f, rowBounds.top + 2.0f,
                                           rowBounds.right - 2.0f, rowBounds.bottom - 2.0f);
            dc->DrawRoundedRectangle(D2D1::RoundedRect(center, 1.0f, 1.0f), gold, 4.0f);
        }
    }
}

}
