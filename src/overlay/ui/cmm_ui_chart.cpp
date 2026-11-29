// 图表行绘制：网格、序列、当前值、图例与纵轴范围标签，统一使用 UiTheme 的颜色与字体
// Chart row rendering: grid, series, current values, legend and vertical range labels, using UiTheme colors and fonts throughout
#include "cmm_ui_chart.h"
#include "../../bridge/cmm_i18n.h"

#include <algorithm>
#include <cmath>
#include <wrl/client.h>

namespace cmm::ui {

namespace {

using Microsoft::WRL::ComPtr;

// 默认调色板：首条序列使用主题金色，其余为与其协调的低饱和色。
// Default palette: the first series uses the theme gold, the rest are muted colors that harmonize with it.
D2D1_COLOR_F SeriesColor(const RenderContext& ctx, const ChartSeriesSnapshot& series, std::size_t index) {
    if (series.color.a) return D2D1::ColorF(series.color.r / 255.0f, series.color.g / 255.0f, series.color.b / 255.0f, series.color.a / 255.0f);
    switch (index % CRIMSON_CHART_MAX_SERIES) {
        case 0: return ctx.theme->Gold() ? ctx.theme->Gold()->GetColor() : D2D1::ColorF(0.976f, 0.835f, 0.596f);
        case 1: return D2D1::ColorF(0.56f, 0.74f, 0.86f);
        case 2: return ctx.theme->Orange() ? ctx.theme->Orange()->GetColor() : D2D1::ColorF(0.93f, 0.55f, 0.27f);
        default: return D2D1::ColorF(0.66f, 0.80f, 0.56f);
    }
}

D2D1_COLOR_F WithAlpha(D2D1_COLOR_F color, float alpha) {
    color.a *= alpha;
    return color;
}

// 序列最后一个有限值；全部为缺口时返回 NaN。
// The series' last finite value; NaN when every sample is a gap.
double LastFinite(const std::vector<float>& values) {
    for (auto it = values.rbegin(); it != values.rend(); ++it)
        if (std::isfinite(*it)) return *it;
    return std::numeric_limits<double>::quiet_NaN();
}

void DrawRightAligned(const RenderContext& ctx, const std::wstring& text, IDWriteTextFormat* format,
                      float right, float top, float bottom, ID2D1Brush* brush) {
    const float width = ctx.theme->MeasureTextWidth(text, format) + 4.0f;
    ctx.theme->DrawTextShadowed(ctx.dc, text, format, D2D1::RectF(right - width, top, right + 2.0f, bottom), brush);
}

struct PlotMapping {
    D2D1_RECT_F plot{};
    ChartRange range;
    float Y(double value) const {
        const double t = (value - range.lo) / (range.hi - range.lo);
        const double y = plot.bottom - t * (plot.bottom - plot.top);
        // 夹紧到绘图区附近，避免超大值产生 D2D 无法处理的坐标；超出部分由裁剪隐藏。
        // Clamp near the plot so huge values never produce coordinates D2D cannot handle; clipping hides the excess.
        return static_cast<float>(std::clamp(y, static_cast<double>(plot.top) - 64.0, static_cast<double>(plot.bottom) + 64.0));
    }
};

void DrawSeries(const RenderContext& ctx, ID2D1Factory* factory, ID2D1StrokeStyle* stroke, const PlotMapping& map,
                const ChartSnapshot& chart, std::size_t index, D2D1_COLOR_F color) {
    const auto& series = chart.series[index];
    const auto& values = series.values;
    const std::size_t count = values.size();
    if (!count) return;
    const float plotW = map.plot.right - map.plot.left;
    const std::uint32_t capacity = std::max<std::uint32_t>(1u, series.capacity);
    const double base = std::clamp(0.0, map.range.lo, map.range.hi);
    const float baseY = map.Y(base);
    if (chart.kind == CRIMSON_CHART_BARS) {
        // 柱状图按容量等分槽位，最新值位于最右侧；多条序列在同一槽位内并排。
        // Bars split the width into capacity slots with the newest at the right; multiple series sit side by side in a slot.
        const float slot = plotW / static_cast<float>(capacity);
        const float group = slot * 0.72f;
        const float barW = std::max(1.0f, group / static_cast<float>(chart.series.size()));
        auto* brush = ctx.theme->BrushByColor(WithAlpha(color, 0.85f));
        for (std::size_t j = 0; j < count; ++j) {
            if (!std::isfinite(values[j])) continue;
            const float slotLeft = map.plot.right - static_cast<float>(count - j) * slot;
            const float x0 = slotLeft + (slot - group) * 0.5f + static_cast<float>(index) * barW;
            const float y = map.Y(values[j]);
            ctx.dc->FillRectangle(D2D1::RectF(x0, std::min(y, baseY), x0 + std::max(1.0f, barW - 1.0f), std::max(y, baseY)), brush);
        }
        return;
    }
    const float step = capacity > 1 ? plotW / static_cast<float>(capacity - 1) : 0.0f;
    const auto x = [&](std::size_t j) { return map.plot.right - static_cast<float>(count - 1 - j) * step; };
    ComPtr<ID2D1PathGeometry> line, area;
    ComPtr<ID2D1GeometrySink> lineSink, areaSink;
    if (FAILED(factory->CreatePathGeometry(&line)) || FAILED(line->Open(&lineSink))) return;
    const bool filled = chart.kind == CRIMSON_CHART_AREA;
    if (filled && (FAILED(factory->CreatePathGeometry(&area)) || FAILED(area->Open(&areaSink)))) return;
    // 每段连续的有限值构成一个图形；缺口断开折线，孤立点单独绘制圆点。
    // Each run of finite values forms one figure; gaps break the line and isolated points are drawn as dots.
    std::vector<D2D1_POINT_2F> dots;
    for (std::size_t j = 0; j < count;) {
        if (!std::isfinite(values[j])) { ++j; continue; }
        std::size_t end = j;
        while (end < count && std::isfinite(values[end])) ++end;
        if (end - j == 1) dots.push_back(D2D1::Point2F(x(j), map.Y(values[j])));
        else {
            lineSink->BeginFigure(D2D1::Point2F(x(j), map.Y(values[j])), D2D1_FIGURE_BEGIN_HOLLOW);
            for (std::size_t k = j + 1; k < end; ++k) lineSink->AddLine(D2D1::Point2F(x(k), map.Y(values[k])));
            lineSink->EndFigure(D2D1_FIGURE_END_OPEN);
            if (filled) {
                areaSink->BeginFigure(D2D1::Point2F(x(j), baseY), D2D1_FIGURE_BEGIN_FILLED);
                for (std::size_t k = j; k < end; ++k) areaSink->AddLine(D2D1::Point2F(x(k), map.Y(values[k])));
                areaSink->AddLine(D2D1::Point2F(x(end - 1), baseY));
                areaSink->EndFigure(D2D1_FIGURE_END_CLOSED);
            }
        }
        j = end;
    }
    if (FAILED(lineSink->Close()) || (filled && FAILED(areaSink->Close()))) return;
    if (filled) ctx.dc->FillGeometry(area.Get(), ctx.theme->BrushByColor(WithAlpha(color, 0.20f)));
    ctx.dc->DrawGeometry(line.Get(), ctx.theme->BrushByColor(color), 2.0f, stroke);
    for (const auto& dot : dots) ctx.dc->FillEllipse(D2D1::Ellipse(dot, 2.0f, 2.0f), ctx.theme->BrushByColor(color));
    // 当前值以实心圆点标出。
    // Mark the current value with a filled dot.
    if (std::isfinite(values.back()))
        ctx.dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x(count - 1), map.Y(values.back())), 3.5f, 3.5f), ctx.theme->BrushByColor(color));
}

} // namespace

void RenderChartRow(const RenderContext& ctx, const DisplayRow& row) {
    if (!row.chart || !ctx.theme || !ctx.dc) return;
    // 渲染线程复用快照缓冲，避免每帧重新分配。
    // The render thread reuses its snapshot buffers to avoid per-frame allocations.
    thread_local ChartSnapshot chart;
    row.chart->Snapshot(chart);
    if (chart.series.empty()) return;

    const D2D1_RECT_F& b = row.bounds;
    const float height = b.bottom - b.top;
    // 单行图表为紧凑的迷你走势图：标题在左，图形占据右侧控件列。
    // A one-row chart is a compact sparkline: the title on the left, the plot in the right control column.
    const bool compact = height < Layout::kRowHeight * 2.0f;
    const std::wstring title = Utf8ToWide(row.title_utf8);
    const auto& theme = *ctx.theme;
    const bool multi = chart.series.size() > 1;

    std::vector<std::vector<float>> data;
    data.reserve(chart.series.size());
    for (const auto& series : chart.series) data.push_back(series.values);
    const bool bars = chart.kind == CRIMSON_CHART_BARS;
    PlotMapping map;
    map.range = ComputeChartRange(data, chart.flags, chart.y_min, chart.y_max, bars);
    bool hasData = false;
    for (const auto& values : data) hasData = hasData || std::isfinite(LastFinite(values));

    const float inset = RowIconLayout::kInset;
    const std::wstring primaryValue = Utf8ToWide(FormatChartValue(LastFinite(chart.series[0].values), chart.value_format));
    if (compact) {
        const float valueW = 110.0f;
        map.plot = D2D1::RectF(b.right - Layout::kControlColW + 16.0f, b.top + 10.0f, b.right - inset - valueW, b.bottom - 10.0f);
        theme.DrawTextShadowed(ctx.dc, title, theme.FormatItem(), D2D1::RectF(b.left + inset, b.top, map.plot.left - 16.0f, b.bottom), theme.White());
        DrawRightAligned(ctx, primaryValue, theme.FormatTable(), b.right - inset, b.top, b.bottom,
                         hasData ? static_cast<ID2D1Brush*>(theme.Gold()) : static_cast<ID2D1Brush*>(theme.TextDim()));
    } else {
        const float headerTop = b.top + 8.0f, headerBottom = b.top + 40.0f;
        const float labelW = 78.0f;
        map.plot = D2D1::RectF(b.left + inset, headerBottom + 14.0f, b.right - inset - labelW, b.bottom - 14.0f);
        theme.DrawTextShadowed(ctx.dc, title, theme.FormatTable(), D2D1::RectF(b.left + inset, headerTop, b.left + 520.0f, headerBottom), theme.White());
        if (!multi) {
            DrawRightAligned(ctx, primaryValue, theme.FormatTable(), b.right - inset, headerTop, headerBottom,
                             hasData ? static_cast<ID2D1Brush*>(theme.Gold()) : static_cast<ID2D1Brush*>(theme.TextDim()));
        } else {
            // 多条序列时在标题行右侧绘制图例：色块、名称与当前值。
            // With several series, draw a legend right of the title: swatch, label and current value.
            float right = b.right - inset;
            for (std::size_t i = chart.series.size(); i-- > 0;) {
                const auto& series = chart.series[i];
                const std::wstring value = Utf8ToWide(FormatChartValue(LastFinite(series.values), chart.value_format));
                const std::wstring label = Utf8ToWide(series.label);
                const float valueW = theme.MeasureTextWidth(value, theme.FormatSmall()) + 4.0f;
                DrawRightAligned(ctx, value, theme.FormatSmall(), right, headerTop, headerBottom, theme.White());
                right -= valueW + 6.0f;
                if (!label.empty()) {
                    const float labelWidth = theme.MeasureTextWidth(label, theme.FormatSmall()) + 4.0f;
                    DrawRightAligned(ctx, label, theme.FormatSmall(), right, headerTop, headerBottom, theme.TextDim());
                    right -= labelWidth + 4.0f;
                }
                const float cy = (headerTop + headerBottom) * 0.5f;
                ctx.dc->FillRectangle(D2D1::RectF(right - 10.0f, cy - 5.0f, right, cy + 5.0f), theme.BrushByColor(SeriesColor(ctx, series, i)));
                right -= 28.0f;
            }
        }
    }
    if (map.plot.right - map.plot.left < 8.0f || map.plot.bottom - map.plot.top < 8.0f) return;

    // 细网格：上、中、下等分线，零线与底轴略亮。
    // Subtle grid: evenly spaced lines with the zero line and bottom axis slightly brighter.
    const int divisions = compact ? 1 : 3;
    for (int i = 0; i <= divisions; ++i) {
        const float y = std::floor(map.plot.top + (map.plot.bottom - map.plot.top) * static_cast<float>(i) / divisions) + 0.5f;
        const float alpha = i == divisions ? 0.20f : 0.07f;
        ctx.dc->DrawLine(D2D1::Point2F(map.plot.left, y), D2D1::Point2F(map.plot.right, y), theme.BrushByColor(D2D1::ColorF(1, 1, 1, alpha)), 1.0f);
    }
    if (map.range.valid && map.range.lo < 0 && map.range.hi > 0) {
        const float y = std::floor(map.Y(0.0)) + 0.5f;
        ctx.dc->DrawLine(D2D1::Point2F(map.plot.left, y), D2D1::Point2F(map.plot.right, y), theme.BrushByColor(D2D1::ColorF(1, 1, 1, 0.14f)), 1.0f);
    }

    if (!hasData || !map.range.valid) {
        const std::wstring empty = Utf8ToWide(I18nManager::Instance().GetText("cmm_chart_no_data", "No data"));
        const float w = theme.MeasureTextWidth(empty, theme.FormatSmall()) + 4.0f;
        const float cx = (map.plot.left + map.plot.right) * 0.5f;
        theme.DrawTextShadowed(ctx.dc, empty, theme.FormatSmall(), D2D1::RectF(cx - w * 0.5f, map.plot.top, cx + w * 0.5f + 2.0f, map.plot.bottom), theme.TextDim());
        return;
    }

    if (!compact) {
        // 纵轴最大值与最小值标签位于绘图区右侧。
        // Vertical maximum and minimum labels sit right of the plot.
        const float labelRight = b.right - inset;
        DrawRightAligned(ctx, Utf8ToWide(FormatChartValue(map.range.hi, chart.value_format)), theme.FormatSmall(), labelRight,
                         map.plot.top - 10.0f, map.plot.top + 12.0f, theme.TextDim());
        DrawRightAligned(ctx, Utf8ToWide(FormatChartValue(map.range.lo, chart.value_format)), theme.FormatSmall(), labelRight,
                         map.plot.bottom - 12.0f, map.plot.bottom + 10.0f, theme.TextDim());
    }

    ComPtr<ID2D1Factory> factory;
    ctx.dc->GetFactory(&factory);
    ComPtr<ID2D1StrokeStyle> stroke;
    if (factory) factory->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
        D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND), nullptr, 0, &stroke);
    ctx.dc->PushAxisAlignedClip(D2D1::RectF(map.plot.left - 4.0f, map.plot.top - 4.0f, map.plot.right + 4.0f, map.plot.bottom + 1.0f),
                                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    for (std::size_t i = 0; i < chart.series.size(); ++i)
        if (factory || bars) DrawSeries(ctx, factory.Get(), stroke.Get(), map, chart, i, SeriesColor(ctx, chart.series[i], i));
    ctx.dc->PopAxisAlignedClip();
}

} // namespace cmm::ui
