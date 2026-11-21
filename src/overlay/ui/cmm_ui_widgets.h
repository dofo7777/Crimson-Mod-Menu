#pragma once

#include "cmm_ui_model.h"
#include "cmm_ui_theme.h"
#include "../cmm_overlay_input.h"

#include <d2d1_1.h>
#include <string>

namespace cmm::ui {

// 组件化绘制上下文（每帧由 UiController 构建）
struct RenderContext {
    ID2D1RenderTarget* dc = nullptr;
    const UiTheme*     theme = nullptr;
    const UiModel*     model = nullptr;
    ViewportMetrics    viewport{};
    InputDevice        device = InputDevice::KeyboardMouse;
    std::string        langCode;
    float              mouseX = 0.0f;
    float              mouseY = 0.0f;
    bool               mouseValid = false;
    float              openAlpha = 1.0f;
    float              focusPulse = 0.0f;
    float              focusLineAlpha = 1.0f;
    float              hoverAlpha = 1.0f;
    float              tabInProgress = 1.0f;
    float              tabHoverAlpha = 1.0f;
    float              tabLightPulse = 0.20f;
    float              keyguideHoverAlpha = 1.0f;
};

namespace Widgets {
    void RenderBackdrop(const RenderContext& ctx, float screenW, float screenH);
    void RenderChromeAndTabbar(const RenderContext& ctx);
    void RenderSettingList(const RenderContext& ctx);
    void RenderDetailsPanel(const RenderContext& ctx);
    void RenderKeyguideBar(const RenderContext& ctx);
    void RenderCursor(const RenderContext& ctx);
} // namespace Widgets

} // namespace cmm::ui
