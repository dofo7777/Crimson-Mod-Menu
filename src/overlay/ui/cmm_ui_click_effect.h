#pragma once

#include "cmm_ui_native_opacity.h"

#include <algorithm>
#include <cstdint>

namespace cmm::ui {

// [GameHTML] ui/xml/gamemain/global/clickeffectpanel.html:69-75 的 #ClickEffect 是独立、不可拾取的单个元素。
// [GameHTML] ui/xml/gamemain/global/clickeffectpanel.html:69-75 defines #ClickEffect as one independent, non-pickable element.
struct MouseClickEffect {
    float clientX = 0;
    float clientY = 0;
    std::uint64_t started = 0;
    bool active = false;

    struct Frame {
        float centerOffset = 0;
        float radius = 0;
        float strokeWidth = 0;
        float opacity = 0;
    };

    // [GameCSS] clickeffectpanel.html:9 .mouse-click-effect2.cpp-show-ani：350ms、Linear、forwards。
    // [GameCSS] clickeffectpanel.html:9 .mouse-click-effect2.cpp-show-ani: 350ms, Linear, forwards.
    static constexpr std::uint64_t kDurationMs = 350;

    void Start(float x, float y, std::uint64_t tick) noexcept {
        clientX = x;
        clientY = y;
        started = tick;
        active = true;
    }

    Frame Sample(std::uint64_t now) const noexcept {
        if (!active) return {};
        const auto elapsed = now >= started ? now - started : 0;
        if (elapsed >= kDurationMs) return {};
        const float t = static_cast<float>(elapsed) / static_cast<float>(kDurationMs);

        // [GameCSS] clickeffectpanel.html:28-35 @keyframes click-effect2：保留全部透明度、缩放与边宽关键帧。
        // [GameCSS] clickeffectpanel.html:28-35 @keyframes click-effect2: preserve every opacity, scale and border-width key.
        constexpr float times[]{0, .30f, .50f, .75f, .95f, 1};
        constexpr float opacity[]{1, .3f, .03f, .005f, 0, 0};
        constexpr float scale[]{1, 2.5f, 3.3f, 4.3f, 4.4f, 4.4f};
        constexpr float border[]{8, 3, 2, 1, 1, 1};
        unsigned next = 1;
        while (next < 5 && t > times[next]) ++next;
        const float fraction = (t - times[next - 1]) / (times[next] - times[next - 1]);
        const auto interpolate = [&](const auto& keys) {
            return keys[next - 1] + (keys[next] - keys[next - 1]) * fraction;
        };
        const float s = interpolate(scale);
        const float b = interpolate(border);

        // [GameCSS] clickeffectpanel.html:8 .mouse-click-effect2：8×8 内容框、50% 圆角、白色边框及 opacity-weight=.4。
        // [GameCSS] clickeffectpanel.html:8 .mouse-click-effect2: 8x8 content box, 50% radius, white border and opacity-weight=.4.
        // [GameCSS] clickeffectpanel.html:30,35 translate-x/y 从 -35% 线性插值至 0%；缩放围绕默认中心。
        // [GameCSS] clickeffectpanel.html:30,35 interpolate translate-x/y from -35% to 0%; scale around the default center.
        const float boxSize = 8.0f + 2.0f * b;
        const float translation = -.35f * (1.0f - t);
        return {(0.5f + translation) * boxSize, (4.0f + b * .5f) * s, b * s,
                shader::NativeTextureOpacity(interpolate(opacity), .4f)};
    }
};

}
