#pragma once
#include "crimson_mod_menu_api.h"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace cmm {
// 每个页签保存独立位置；向上阅读会暂停跟随，回到底部后自动恢复。
// Each tab retains its position; reading above pauses following and returning to the bottom resumes it.
struct TabScroll {
    std::uint64_t identity = 0;
    float position = 0, target = 0, maximum = 0, viewport = 0;
    bool initialized = false, follow = false, atBottom = true;
    int pending = -1;
    float requestedOffset = 0;

    void Request(CrimsonTabScrollMode mode, float offset) {
        // 跟随模式变更同时清除待处理的定位请求，避免同一次 Resolve 前的旧请求覆盖最新状态。
        // A follow-mode change also clears any pending positioning request so an older request cannot override the latest state before one Resolve.
        if (mode == CRIMSON_SCROLL_FOLLOW_BOTTOM) { follow = true; pending = -1; }
        else if (mode == CRIMSON_SCROLL_STOP_FOLLOWING) { follow = false; pending = -1; }
        else { pending = mode; requestedOffset = offset; }
    }

    void Resolve(float height, float maxOffset, bool entering, float& current, float& destination) {
        if (entering && initialized) { current = position; destination = target; }
        if (initialized && !entering && std::fabs(destination - target) > 0.01f)
            atBottom = destination >= maximum - 1.0f;
        const bool force = pending >= 0;
        if (force) {
            destination = pending == CRIMSON_SCROLL_BOTTOM ? maxOffset : requestedOffset;
            destination = std::clamp(destination, 0.0f, maxOffset);
            current = destination;
            atBottom = destination >= maxOffset - 1.0f;
            pending = -1;
        } else if (follow && (!initialized || atBottom)) {
            current = destination = maxOffset;
        }
        position = current = std::clamp(current, 0.0f, maxOffset);
        target = destination = std::clamp(destination, 0.0f, maxOffset);
        maximum = maxOffset;
        viewport = height;
        atBottom = target >= maximum - 1.0f;
        initialized = true;
    }
};
}
