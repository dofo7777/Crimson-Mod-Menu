#pragma once

#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>

// 本文件：设置行悬停提示的计时状态机，时间由调用方传入，便于用假时钟测试。
// This file: the timing state machine for setting-row tooltips; callers pass the time so tests can use a fake clock.

namespace cmm::ui {

struct RowTooltip {
    // 鼠标停留或焦点停留 500ms 后显示，随后 150ms 淡入（与行悬停高光时长一致）。
    // Show after the pointer or focus rests for 500ms, then fade in over 150ms (matching the row hover highlight).
    static constexpr ULONGLONG kDelayMs = 500;
    static constexpr ULONGLONG kFadeMs = 150;

    // 候选目标：行身份为空表示当前没有可显示提示的行。
    // Candidate target: an empty identity means no row with a tooltip is eligible.
    struct Target {
        std::string identity;
        std::size_t rowIndex = SIZE_MAX;
        bool pointer = false;
        float x = 0, y = 0;
    };

    std::string identity;
    std::size_t rowIndex = SIZE_MAX;
    bool pointer = false;
    float anchorX = 0, anchorY = 0;
    ULONGLONG restingSince = 0;
    ULONGLONG shownAt = 0;

    // 输入、滚动、弹窗与关闭由 interrupted 统一隐藏并重新计时；moved 仅在显示前重新计时，显示后鼠标在同一行内移动不打断。
    // interrupted hides and restarts on input, scrolling, modals and closing; moved restarts only before showing, so pointer motion inside the same row keeps a visible tooltip.
    void Update(const Target& target, bool interrupted, bool moved, ULONGLONG now) {
        if (target.identity.empty()) { Hide(); return; }
        if (target.identity != identity || interrupted || (moved && !shownAt)) {
            identity = target.identity;
            pointer = target.pointer;
            restingSince = now;
            shownAt = 0;
        }
        rowIndex = target.rowIndex;
        if (!shownAt) {
            anchorX = target.x;
            anchorY = target.y;
            if (now - restingSince >= kDelayMs) shownAt = now;
        }
    }

    void Hide() noexcept {
        identity.clear();
        rowIndex = SIZE_MAX;
        restingSince = shownAt = 0;
    }

    bool Visible() const noexcept { return shownAt != 0 && !identity.empty(); }

    float Opacity(ULONGLONG now) const noexcept {
        if (!Visible()) return 0.0f;
        return std::clamp(static_cast<float>(now - shownAt) / static_cast<float>(kFadeMs), 0.0f, 1.0f);
    }
};

} // namespace cmm::ui
