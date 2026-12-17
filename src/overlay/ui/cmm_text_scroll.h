#pragma once

#include "rendering/cmm_types.h"
#include <algorithm>
#include <cmath>
#include <string>

namespace cmm::ui {

// [GameCSS] cdcommon.css:72-78 .builtin-scroll-container 与横纵轨道：所有文本框共用滚动状态和几何。
// [GameCSS] cdcommon.css:72-78 .builtin-scroll-container and horizontal/vertical tracks: shared state and geometry for every text field.
struct TextScroll {
    float x = 0, y = 0, maxX = 0, maxY = 0;
    rendering::Rect viewport{}, track{}, thumb{};
    bool vertical = false, dragging = false;
    float dragOffset = 0;
    std::size_t lastCaret = SIZE_MAX, lastAnchor = SIZE_MAX;
    std::string lastText, lastComposition;
    float preferredCaretX = -1;
    unsigned long long caretChangedTick = 0;

    void Clamp() { x = std::clamp(x, 0.0f, maxX); y = std::clamp(y, 0.0f, maxY); }
    void UpdateBar() {
        // [GameCSS] cdcommon.css:73-78：1px 轨道、5px 滑块，命中区扩展到轨道两侧；长度由可见比例决定。
        // [GameCSS] cdcommon.css:73-78: 1px track and 5px thumb, with a wider hit area; thumb length follows the visible ratio.
        const float visible = vertical ? viewport.bottom - viewport.top : viewport.right - viewport.left;
        const float maximum = vertical ? maxY : maxX;
        if (maximum <= 0) { track = thumb = {}; return; }
        const float length = std::min(visible, std::max(24.0f, visible * visible / (visible + maximum)));
        const float offset = (visible - length) * (vertical ? y : x) / maximum;
        if (vertical) {
            track = {viewport.right + 2, viewport.top, viewport.right + 16, viewport.bottom};
            thumb = {viewport.right + 6, viewport.top + offset, viewport.right + 11, viewport.top + offset + length};
        } else {
            track = {viewport.left, viewport.bottom - 2, viewport.right, viewport.bottom + 10};
            thumb = {viewport.left + offset, viewport.bottom + 1, viewport.left + offset + length, viewport.bottom + 6};
        }
    }
    void Drag(float position) {
        const float begin = vertical ? viewport.top : viewport.left;
        const float visible = vertical ? viewport.bottom - viewport.top : viewport.right - viewport.left;
        const float length = vertical ? thumb.bottom - thumb.top : thumb.right - thumb.left;
        const float maximum = vertical ? maxY : maxX;
        const float value = visible > length ? (position - begin - dragOffset) * maximum / (visible - length) : 0;
        if (vertical) y = value; else x = value;
        Clamp();
        UpdateBar();
    }
};

// 文本滚动模块命名空间结束。
// End of the text scrolling namespace.
}
