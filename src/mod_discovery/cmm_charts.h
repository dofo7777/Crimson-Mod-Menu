// 图表数据存储：独立于注册表快照的环形缓冲，推送采样只加图表锁，不增加注册表版本
// Chart data store: ring buffers kept outside registry snapshots; pushing samples takes only chart locks and never bumps the registry revision
#pragma once

#include "crimson_mod_menu_chart_api.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace cmm {

// 固定容量环形缓冲；非有限值以 NaN 缺口保存。
// Fixed-capacity ring buffer; non-finite values are stored as NaN gaps.
class ChartRing {
public:
    explicit ChartRing(std::uint32_t capacity = CRIMSON_CHART_DEFAULT_POINTS);
    void Push(float value) noexcept;
    std::uint32_t Capacity() const noexcept { return static_cast<std::uint32_t>(m_values.size()); }
    std::uint32_t Count() const noexcept { return m_count; }
    // 按从旧到新顺序复制有效数据。
    // Copy stored samples from oldest to newest.
    void CopyTo(std::vector<float>& out) const;

private:
    std::vector<float> m_values;
    std::uint32_t m_head = 0;
    std::uint32_t m_count = 0;
};

// 纵轴范围：valid 为假表示没有任何有限数据且边界不完整。
// Vertical range: valid is false when there is no finite data and the bounds are incomplete.
struct ChartRange {
    double lo = 0, hi = 1;
    bool valid = false;
};

// 跳过非有限值；常量序列居中显示；自动边界留出少量余量；以双精度计算避免大数溢出。
// Skip non-finite values, center constant series, pad automatic bounds slightly, and compute in double precision so huge values cannot overflow.
ChartRange ComputeChartRange(const std::vector<std::vector<float>>& series, std::uint32_t flags, float fixedMin, float fixedMax, bool bars);

// 按模组格式串（已经 SafeFormat 校验）或自动精度格式化数值；非有限值返回 "--"。
// Format a value with the mod's format string (validated by SafeFormat) or automatic precision; non-finite values yield "--".
std::string FormatChartValue(double value, const std::string& format);

struct ChartSeriesSnapshot {
    std::string label;
    CrimsonColorRGBA color{0, 0, 0, 0};
    std::uint32_t capacity = 0;
    std::vector<float> values;
};

struct ChartSnapshot {
    std::uint32_t kind = CRIMSON_CHART_LINE;
    std::uint32_t flags = 0;
    float y_min = 0, y_max = 0;
    std::string value_format;
    std::vector<ChartSeriesSnapshot> series;
};

// 单个图表；绘制线程复制快照，推送线程只锁本图表。
// One chart; the render thread copies a snapshot and pushing threads lock only this chart.
class ChartEntry {
public:
    std::uint32_t HeightRows() const noexcept { return m_height_rows; }
    void Snapshot(ChartSnapshot& out) const;

private:
    friend class ChartStore;
    mutable std::mutex m_mutex;
    std::uint32_t m_height_rows = CRIMSON_CHART_DEFAULT_HEIGHT_ROWS;
    ChartSnapshot m_config;
    std::vector<ChartRing> m_rings;
};

class ChartStore {
public:
    static ChartStore& Instance();
    // 校验并复制图表描述；空指针移除。out_layout_changed 表示行高或图表存在性改变，需要重建页面。
    // Validate and copy a chart description; null removes it. out_layout_changed reports a row-height or presence change that requires a page rebuild.
    bool Set(const std::string& mod_id, const std::string& tab, const std::string& item, const CrimsonChart* chart, bool& out_layout_changed);
    bool Push(const std::string& mod_id, const std::string& tab, const std::string& item, std::uint32_t series_index, float value);
    std::shared_ptr<const ChartEntry> Find(const std::string& mod_id, const std::string& tab, const std::string& item) const;
    void RemoveMod(const std::string& mod_id);
    void Clear();
    static bool Validate(const CrimsonChart& chart);

private:
    ChartStore() = default;
    static std::string Key(const std::string& mod_id, const std::string& tab, const std::string& item);
    mutable std::shared_mutex m_mutex;
    std::unordered_map<std::string, std::shared_ptr<ChartEntry>> m_charts;
};

} // namespace cmm
