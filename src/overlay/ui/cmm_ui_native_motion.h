#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace cmm::ui {

// [GameHTML] keyguide.thtml:530 progress-time=0.5；modalmessage.thtml:126 progress-time=1：保存与重置采用两档长按确认。
// [GameHTML] keyguide.thtml:530 progress-time=0.5; modalmessage.thtml:126 progress-time=1: use these two hold durations for save and reset.
inline constexpr std::uint64_t kSaveHoldMs = 500;
inline constexpr std::uint64_t kResetHoldMs = 1000;

// [GameSeq] cd_seq_ui_modalmessage_appear.paseq:28-34、disappear.paseq:28-34 ModalMessageWrap _opacity：淡入 600、淡出 540 time pieces，每秒 3600。
// [GameSeq] cd_seq_ui_modalmessage_appear.paseq:28-34, disappear.paseq:28-34 ModalMessageWrap _opacity: enter over 600 and leave over 540 time pieces at 3600 per second.
inline constexpr float kModalAppearMs = 600.0f * 1000 / 3600;
inline constexpr float kModalDisappearMs = 540.0f * 1000 / 3600;
inline float ModalOpacity(std::uint64_t now, std::uint64_t start, bool leaving, float initial = 1) {
    const float t = std::clamp(float(now >= start ? now-start : 0)/(leaving ? kModalDisappearMs : kModalAppearMs),0.0f,1.0f);
    return leaving ? initial*(1-t) : t;
}

// [GameHTML] modalmessage.thtml:207 need-trigger-downonce-progress：一次按下只提交一次，取消后必须重新按下。
// [GameHTML] modalmessage.thtml:207 need-trigger-downonce-progress: commit once per press and require a new press after cancellation.
struct HoldGesture {
    unsigned source = 0;
    std::uint64_t started = 0;
    bool running = false;
    bool completed = false;
    float progress = 0;

    void Cancel() { running = false; completed = false; progress = 0; }
    bool Update(unsigned down, bool pressed, std::uint64_t now, std::uint64_t duration) {
        if (!down) { *this = {}; return false; }
        if (source && !(down & source)) Cancel();
        if (pressed && !running && !completed) {
            source = down & (~down + 1u);
            started = now;
            running = true;
        }
        if (!running) return false;
        progress = std::clamp(static_cast<float>(now >= started ? now - started : 0) /
                              static_cast<float>(duration), 0.0f, 1.0f);
        if (progress < 1 || completed) return false;
        completed = true;
        return true;
    }
};

// [GameCSS] tabbar.css:131-142 header-focus-light：1.5 秒循环，保留全部 11 个线性关键帧。
// [GameCSS] tabbar.css:131-142 header-focus-light: preserve all 11 linear keys in the 1.5 second loop.
inline float NativeTabLight(float phase) {
    constexpr float times[]{0, .10f, .22f, .34f, .42f, .50f, .62f, .74f, .85f, .92f, 1};
    constexpr float values[]{.20f, .15f, .25f, .22f, .30f, .24f, .27f, .18f, .22f, .15f, .20f};
    phase = std::clamp(phase, 0.0f, 1.0f);
    for (int i = 1; i < 11; ++i)
        if (phase <= times[i]) return values[i-1] + (values[i]-values[i-1]) * (phase-times[i-1]) / (times[i]-times[i-1]);
    return values[10];
}

// [GameSeq] cd_seq_ui_mainmenu_subtab_header_checked.paseq #QuickSlotHeaderText _translate-y：0→-5@300→-3@540，首段 OutSine；每秒 3600 time piece。
// [GameSeq] cd_seq_ui_mainmenu_subtab_header_checked.paseq #QuickSlotHeaderText _translate-y: 0→-5@300→-3@540, first segment OutSine; 3600 time pieces per second.
inline float NativeTabLift(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    constexpr float peak = 300.0f / 540.0f;
    return t < peak ? -5.0f * std::sin(t / peak * 1.5707963268f)
                    : -5.0f + 2.0f * (t - peak) / (1 - peak);
}

}
