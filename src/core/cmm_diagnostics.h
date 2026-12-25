#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

// 本文件：宿主性能诊断声明 —— 帧节拍采样、各模组叠加层回调耗时统计、周期聚合成日志与图表
// This file: declares host performance diagnostics — frame pacing sampling, per-mod overlay callback timing, periodic aggregation into the log and charts

namespace cmm {

// 单个模组叠加层回调在一段窗口内的耗时统计，单位为毫秒
// Overlay callback timing statistics for one mod layer inside one window, in milliseconds
struct OverlayLayerTiming {
    std::string mod_id;
    std::string layer_id;
    std::uint64_t callbacks = 0;
    double last_ms = 0.0;
    double min_ms = 0.0;
    double median_ms = 0.0;
    double p95_ms = 0.0;
    std::size_t percentile_samples = 0;
    double max_ms = 0.0;
};

// 帧节拍窗口统计，帧率单位为每秒帧数，时间单位为毫秒
// Frame pacing window summary, frame rate in frames per second and time in milliseconds
struct FrameTimingSummary {
    std::uint64_t frames = 0;
    std::uint64_t presented_frames = 0;
    double average_fps = 0.0;
    double minimum_fps = 0.0;
    double maximum_fps = 0.0;
    double average_ms = 0.0;
    double maximum_ms = 0.0;
    // 超过一秒的超长帧不进入平均窗口，但单独计数并记录最长值，避免最严重卡顿完全消失。
    // Frames longer than one second stay out of the average window but are counted separately with their worst value so the worst stall never disappears.
    std::uint64_t overlong_frames = 0;
    double overlong_worst_ms = 0.0;
};

// 性能诊断单例：关闭时不取时钟、不做统计，热路径只读一个原子量
// Performance diagnostics singleton: when disabled no clock is read and nothing is sampled, the hot path reads one atomic
class Diagnostics {
public:
    static Diagnostics& Instance();

    // 开关与周期从宿主配置同步；周期单位为秒
    // The switch and period are synchronized from the host config; the period is in seconds
    void SetEnabled(bool enabled);
    bool Enabled() const noexcept;
    unsigned SettingsGeneration() const noexcept { return m_settingsGeneration.load(std::memory_order_acquire); }
    void SetPeriodSeconds(unsigned seconds);
    unsigned PeriodSeconds() const noexcept;

    // 帧图表采样回调：平均帧率、平均帧时间与窗口内最长帧时间（毫秒）
    // Frame chart sink: average frame rate, average frame time and the longest frame time in the window, in milliseconds
    void SetChartSink(std::function<void(float average_fps, float average_ms, float worst_ms)> sink);
    // 单层耗时图表采样回调：每个叠加层回调耗时的毫秒值，按层限速推送
    // Per-layer cost sink: the milliseconds of one overlay callback, pushed per layer with a rate limit
    void SetOverlaySink(std::function<void(const char* mod_id, const char* layer_id, float milliseconds)> sink);

    // 占用曲线推送回调：每秒最多一次；故意与性能统计开关无关，诊断页打开时仍能实时刷新
    // Usage curve sink, invoked at most once per second; it deliberately ignores the performance switch so the diagnostics
    // page keeps refreshing while it is open
    void SetUsageSink(std::function<void()> sink);
    // 每帧调用一次：把占用采样节流到一秒一次，回调自身决定诊断页是否可见
    // Called once per frame: throttle the usage sample to once per second, leaving the visibility decision to the sink
    void TickUsage();

    // 每帧调用一次：采样帧间隔，按周期聚合写盘并推送图表采样
    // Called once per frame: sample the frame interval, aggregate to the log on the period and push a chart sample
    void Tick(std::uint64_t presented_frame_index, float frame_seconds);

    // 叠加层回调耗时记录，由渲染线程在每次回调结束后调用
    // Overlay callback timing record, called by the render thread after each callback
    void RecordOverlayCallback(const char* mod_id, const char* layer_id,
                               std::int64_t elapsed_ticks, std::int64_t ticks_per_second);

    // 读取当前窗口的统计快照，供诊断页显示
    // Read the current window statistics for the diagnostics page
    void SnapshotFrame(FrameTimingSummary* out) const;
    void SnapshotOverlay(std::vector<OverlayLayerTiming>* out) const;

    // 立刻输出一次聚合并清空窗口，页面上的刷新按钮与测试使用
    // Emit one aggregate immediately and clear the window, used by the page refresh button and tests
    void FlushAggregate(const char* reason);

private:
    Diagnostics() = default;

    static constexpr std::size_t kLayerCapacity = 16;
    static constexpr std::size_t kLayerSamples = 2048;

    struct LayerEntry {
        std::string mod_id;
        std::string layer_id;
        std::uint64_t callbacks = 0;
        std::size_t sample_count = 0;
        std::uint64_t random_state = 0x9e3779b97f4a7c15ull;
        double min_ms = 0.0;
        double max_ms = 0.0;
        double last_ms = 0.0;
        std::uint64_t last_push_tick = 0;
        std::array<double, kLayerSamples> samples{};
    };

    LayerEntry* FindLayerLocked(const char* mod_id, const char* layer_id);
    FrameTimingSummary FrameSummaryLocked() const;
    std::vector<OverlayLayerTiming> OverlaySummaryLocked() const;
    void ResetWindowLocked();

    mutable std::mutex m_mutex;
    std::atomic<unsigned> m_settingsGeneration{0};
    std::atomic<bool> m_enabled{false};
    std::atomic<unsigned> m_period_seconds{60};
    std::atomic<std::uint64_t> m_presented_frames{0};
    std::atomic<std::int64_t> m_last_aggregate_tick{0};

    std::uint64_t m_frame_sample_count = 0;
    double m_frame_total_ms = 0.0;
    double m_frame_fastest_ms = 0.0;
    double m_frame_worst_ms = 0.0;
    // 超长帧（超过一秒）单独计数与最长值，不进入平均窗口。
    // Overlong frames (over one second) are counted separately with their worst value and stay out of the average window.
    std::uint64_t m_frame_overlong_count = 0;
    double m_frame_overlong_worst_ms = 0.0;
    std::array<LayerEntry, kLayerCapacity> m_layers{};
    std::size_t m_layer_count = 0;

    std::mutex m_sink_mutex;
    std::function<void(float, float, float)> m_chart_sink;
    std::function<void(const char*, const char*, float)> m_overlay_sink;
    std::function<void()> m_usage_sink;
    std::atomic<std::uint64_t> m_last_usage_tick{0};
};

// 结束 cmm 命名空间。
// End the cmm namespace.
}
