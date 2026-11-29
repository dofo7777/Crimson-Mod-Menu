// 图表环形缓冲、纵轴缩放与线程安全存储
// Chart ring buffers, vertical scaling and thread-safe storage
#include "cmm_charts.h"
#include "cmm_control_values.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace cmm {

namespace {
// 每个模组最多保留的图表数量，限制最坏内存（256 × 4 × 512 × 4 字节）。
// Maximum charts retained per mod, bounding worst-case memory (256 x 4 x 512 x 4 bytes).
constexpr std::size_t kMaxChartsPerMod = 256;
constexpr std::size_t kMaxLabelBytes = 128;
constexpr std::size_t kMaxFormatBytes = 64;
}

ChartRing::ChartRing(std::uint32_t capacity)
    : m_values(std::clamp<std::uint32_t>(capacity, 1u, CRIMSON_CHART_MAX_POINTS), std::numeric_limits<float>::quiet_NaN()) {}

void ChartRing::Push(float value) noexcept {
    m_values[m_head] = std::isfinite(value) ? value : std::numeric_limits<float>::quiet_NaN();
    m_head = (m_head + 1u) % Capacity();
    if (m_count < Capacity()) ++m_count;
}

void ChartRing::CopyTo(std::vector<float>& out) const {
    out.resize(m_count);
    const std::uint32_t start = (m_head + Capacity() - m_count) % Capacity();
    for (std::uint32_t i = 0; i < m_count; ++i) out[i] = m_values[(start + i) % Capacity()];
}

ChartRange ComputeChartRange(const std::vector<std::vector<float>>& series, std::uint32_t flags, float fixedMin, float fixedMax, bool bars) {
    const bool hasMin = (flags & CRIMSON_CHART_FIXED_Y_MIN) != 0;
    const bool hasMax = (flags & CRIMSON_CHART_FIXED_Y_MAX) != 0;
    double lo = std::numeric_limits<double>::infinity();
    double hi = -std::numeric_limits<double>::infinity();
    for (const auto& values : series)
        for (const float v : values)
            if (std::isfinite(v)) { lo = std::min(lo, static_cast<double>(v)); hi = std::max(hi, static_cast<double>(v)); }
    ChartRange range;
    const bool hasData = lo <= hi;
    if (!hasData) {
        if (!hasMin || !hasMax) return range;
        lo = fixedMin; hi = fixedMax;
    }
    // 柱状图默认从零基线开始。
    // Bar charts start from the zero baseline by default.
    if (bars && !hasMin && lo > 0) lo = 0;
    if (bars && !hasMax && hi < 0) hi = 0;
    const double span = hi - lo;
    if (span <= 0) {
        // 常量序列：以该值为中心扩展，使水平线位于图表中部。
        // Constant series: expand around the value so the flat line sits in the middle of the chart.
        const double pad = std::max(std::fabs(lo) * 0.1, 1.0);
        lo -= pad; hi += pad;
    } else {
        const double pad = span * 0.08;
        if (!(bars && lo == 0)) lo -= pad;
        if (!(bars && hi == 0)) hi += pad;
    }
    if (hasMin) lo = fixedMin;
    if (hasMax) hi = fixedMax;
    if (hi <= lo) {
        // 单侧固定边界与数据相反时，另一侧至少保留一段可见跨度。
        // When a single fixed bound contradicts the data, keep a visible span on the other side.
        const double pad = std::max(std::fabs(hasMin ? lo : hi) * 0.1, 1.0);
        if (hasMin) hi = lo + pad; else lo = hi - pad;
    }
    range.lo = lo; range.hi = hi; range.valid = std::isfinite(lo) && std::isfinite(hi) && hi > lo;
    return range;
}

std::string FormatChartValue(double value, const std::string& format) {
    if (!std::isfinite(value)) return "--";
    char buffer[96]{};
    if (!format.empty()) std::snprintf(buffer, sizeof(buffer), format.c_str(), value);
    else {
        const double magnitude = std::fabs(value);
        std::snprintf(buffer, sizeof(buffer), magnitude >= 1e6 ? "%.3g" : magnitude >= 100 ? "%.0f" : magnitude >= 10 ? "%.1f" : "%.2f", value);
    }
    return buffer;
}

void ChartEntry::Snapshot(ChartSnapshot& out) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    out.kind = m_config.kind;
    out.flags = m_config.flags;
    out.y_min = m_config.y_min;
    out.y_max = m_config.y_max;
    out.value_format = m_config.value_format;
    out.series.resize(m_config.series.size());
    for (std::size_t i = 0; i < out.series.size(); ++i) {
        out.series[i].label = m_config.series[i].label;
        out.series[i].color = m_config.series[i].color;
        out.series[i].capacity = m_rings[i].Capacity();
        m_rings[i].CopyTo(out.series[i].values);
    }
}

ChartStore& ChartStore::Instance() {
    static ChartStore store;
    return store;
}

std::string ChartStore::Key(const std::string& mod_id, const std::string& tab, const std::string& item) {
    std::string key;
    key.reserve(mod_id.size() + tab.size() + item.size() + 2);
    key.append(mod_id).push_back('\n');
    key.append(tab).push_back('\n');
    key.append(item);
    return key;
}

bool ChartStore::Validate(const CrimsonChart& chart) {
    if (chart.struct_size != sizeof(CrimsonChart) || chart.kind > CRIMSON_CHART_BARS ||
        (chart.flags & ~static_cast<std::uint32_t>(CRIMSON_CHART_FIXED_Y_MIN | CRIMSON_CHART_FIXED_Y_MAX)) ||
        chart.height_rows > CRIMSON_CHART_MAX_HEIGHT_ROWS || !chart.series || !chart.series_count ||
        chart.series_count > CRIMSON_CHART_MAX_SERIES) return false;
    if ((chart.flags & CRIMSON_CHART_FIXED_Y_MIN) && !std::isfinite(chart.y_min)) return false;
    if ((chart.flags & CRIMSON_CHART_FIXED_Y_MAX) && !std::isfinite(chart.y_max)) return false;
    if ((chart.flags & CRIMSON_CHART_FIXED_Y_MIN) && (chart.flags & CRIMSON_CHART_FIXED_Y_MAX) && !(chart.y_min < chart.y_max)) return false;
    if (chart.value_format && *chart.value_format) {
        const std::string_view format(chart.value_format);
        if (format.size() > kMaxFormatBytes || !SafeFormat(format, false)) return false;
    }
    for (std::uint32_t i = 0; i < chart.series_count; ++i) {
        const auto& s = chart.series[i];
        if (s.capacity > CRIMSON_CHART_MAX_POINTS || (s.value_count && !s.values)) return false;
        if (s.label && std::string_view(s.label).size() > kMaxLabelBytes) return false;
    }
    return true;
}

bool ChartStore::Set(const std::string& mod_id, const std::string& tab, const std::string& item, const CrimsonChart* chart, bool& out_layout_changed) {
    out_layout_changed = false;
    const auto key = Key(mod_id, tab, item);
    if (!chart) {
        std::unique_lock lock(m_mutex);
        out_layout_changed = m_charts.erase(key) != 0;
        return true;
    }
    if (!Validate(*chart)) return false;
    // 先在锁外复制全部输入，再原位替换，使已持有该图表的行无需重建。
    // Copy all input outside the lock, then replace in place so rows already holding the chart need no rebuild.
    ChartSnapshot config;
    config.kind = chart->kind;
    config.flags = chart->flags;
    config.y_min = chart->y_min;
    config.y_max = chart->y_max;
    config.value_format = chart->value_format ? chart->value_format : "";
    config.series.resize(chart->series_count);
    std::vector<ChartRing> rings;
    rings.reserve(chart->series_count);
    for (std::uint32_t i = 0; i < chart->series_count; ++i) {
        const auto& s = chart->series[i];
        config.series[i].label = s.label ? s.label : "";
        config.series[i].color = s.color;
        const std::uint32_t capacity = s.capacity ? s.capacity
            : std::min(std::max(CRIMSON_CHART_DEFAULT_POINTS, s.value_count), CRIMSON_CHART_MAX_POINTS);
        rings.emplace_back(capacity);
        const std::uint32_t first = s.value_count > capacity ? s.value_count - capacity : 0u;
        for (std::uint32_t v = first; v < s.value_count; ++v) rings.back().Push(s.values[v]);
    }
    const std::uint32_t heightRows = chart->height_rows ? chart->height_rows : CRIMSON_CHART_DEFAULT_HEIGHT_ROWS;
    std::unique_lock lock(m_mutex);
    auto found = m_charts.find(key);
    if (found == m_charts.end()) {
        const auto prefix = mod_id + "\n";
        const auto owned = static_cast<std::size_t>(std::count_if(m_charts.begin(), m_charts.end(),
            [&](const auto& entry) { return entry.first.starts_with(prefix); }));
        if (owned >= kMaxChartsPerMod) return false;
        found = m_charts.emplace(key, std::make_shared<ChartEntry>()).first;
        out_layout_changed = true;
    }
    auto& entry = *found->second;
    std::lock_guard<std::mutex> entryLock(entry.m_mutex);
    if (entry.m_height_rows != heightRows) out_layout_changed = true;
    entry.m_height_rows = heightRows;
    entry.m_config = std::move(config);
    entry.m_rings = std::move(rings);
    return true;
}

bool ChartStore::Push(const std::string& mod_id, const std::string& tab, const std::string& item, std::uint32_t series_index, float value) {
    std::shared_ptr<ChartEntry> entry;
    {
        std::shared_lock lock(m_mutex);
        const auto found = m_charts.find(Key(mod_id, tab, item));
        if (found == m_charts.end()) return false;
        entry = found->second;
    }
    std::lock_guard<std::mutex> lock(entry->m_mutex);
    if (series_index >= entry->m_rings.size()) return false;
    entry->m_rings[series_index].Push(value);
    return true;
}

std::shared_ptr<const ChartEntry> ChartStore::Find(const std::string& mod_id, const std::string& tab, const std::string& item) const {
    std::shared_lock lock(m_mutex);
    const auto found = m_charts.find(Key(mod_id, tab, item));
    return found == m_charts.end() ? nullptr : found->second;
}

void ChartStore::RemoveMod(const std::string& mod_id) {
    const auto prefix = mod_id + "\n";
    std::unique_lock lock(m_mutex);
    std::erase_if(m_charts, [&](const auto& entry) { return entry.first.starts_with(prefix); });
}

void ChartStore::Clear() {
    std::unique_lock lock(m_mutex);
    m_charts.clear();
}

} // namespace cmm
