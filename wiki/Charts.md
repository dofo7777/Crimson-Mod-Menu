# Charts

A chart shows a value over time on a settings page, such as frame time, ping, memory use or any other sampled measurement. Charts are an optional extension: CrimsonModMenu_SetItemChart attaches chart data to an existing LONG_TEXT row, and CrimsonModMenu_PushChartSample streams new samples into it. API version 1, the control type list and the registration ABI are unchanged. Declare both functions through include/crimson_mod_menu_chart_api.h and resolve them with GetProcAddress as CrimsonModMenuSetItemChartFn and CrimsonModMenuPushChartSampleFn.

## The placeholder row

Register the chart's row as an ordinary CRIMSON_CONTROL_LONG_TEXT item. Its title becomes the chart title. Its description is the fallback for an older host: a host without the chart exports shows the row as plain text, so write a useful textual summary there, such as "Ping: 42 ms". LONG_TEXT suits this best because it is read only, never focusable, stores no value and needs no callbacks, so an old host shows readable text and nothing interactive. A CUSTOM_ROW placeholder would stay blank on an old host unless the mod draws it itself, and a status badge offers only one short line.

When the host has the extension, it draws the chart in place of the description. Charts attached to any other control type are stored but not drawn. When the export is missing, keep the description current with update_item at a modest rate instead.

## Setting a chart

CrimsonModMenu_SetItemChart(mod_id, tab_key, item_key, chart) copies the complete description and any initial values before returning. Pass a null chart to remove it. It returns 1 when accepted and 0 for invalid arguments, an unregistered mod or the limit of 256 charts per mod. A rejected call keeps the previous chart. A chart can be set before or after its tab content is loaded, survives content refreshes and language changes, and is removed when the mod unregisters or replaces its registration.

| CrimsonChart field | Meaning |
| --- | --- |
| struct_size | sizeof(CrimsonChart) |
| kind | CRIMSON_CHART_LINE, CRIMSON_CHART_AREA or CRIMSON_CHART_BARS |
| flags | CRIMSON_CHART_FIXED_Y_MIN and CRIMSON_CHART_FIXED_Y_MAX; an unset bound scales to the data |
| height_rows | Chart height in standard rows, 1 to 8; zero means 3 |
| y_min, y_max | Fixed bounds, used only with their flag; they must be finite, and y_min below y_max when both are fixed |
| value_format | Empty, or one %f or %g conversion with an optional single-digit precision, such as "%.1f ms"; "%%" prints a percent sign |
| series, series_count | 1 to 4 CrimsonChartSeries entries |

| CrimsonChartSeries field | Meaning |
| --- | --- |
| label | UTF-8 legend label, up to 128 bytes; may be empty |
| values, value_count | Initial samples, oldest first; values may be null when value_count is zero |
| capacity | Ring buffer size, 1 to 512; zero means the larger of 120 and value_count, at most 512 |
| color | RGBA line color; zero alpha selects the menu palette, starting with the menu's gold |

When more initial values than capacity are given, the newest ones are kept. Calling the function again with the same height replaces the configuration and samples in place, so the page is not rebuilt. Changing height_rows, adding a chart or removing one rebuilds the page once.

## Streaming samples

CrimsonModMenu_PushChartSample(mod_id, tab_key, item_key, series_index, value) appends one sample. Once the buffer is full, each sample replaces the oldest. It returns 0 when no chart is set for the row or the series index is out of range. Pushing touches only that chart's buffer: it does not take the registry lock, does not change the registry revision and never rebuilds the page, so it is cheap enough to call every frame from any thread. The menu draws the newest samples the next time the row is visible; hidden pages and rows scrolled out of view cost nothing.

NaN and infinite values are stored as gaps. A line or area breaks at a gap, a bar is omitted, and gaps never affect scaling.

## Appearance

The chart uses the row's native background, the title at the top left and the current value at the top right in gold. With more than one series, a legend with each series' color, label and current value replaces the single value. The maximum and minimum of the vertical range are labeled at the right, and subtle grid lines divide the plot into thirds, with a slightly brighter bottom axis and zero line. The newest sample sits at the right edge, so a partly filled buffer grows in from the right.

A one-row chart is a compact sparkline: the title on the left, the plot in the control column and the current value at the right, without range labels or legend. Automatic bounds add a small margin. A constant series is drawn as a flat line through the middle. Bar charts include zero unless a bound is fixed. A chart without finite samples shows the localized text "No data". All sizes follow the menu's normal screen scaling.

## Example

```cpp
struct FrameChart {
    CrimsonModMenuSetItemChartFn setChart = nullptr;
    CrimsonModMenuPushChartSampleFn push = nullptr;

    void Connect(HMODULE host) {
        setChart = reinterpret_cast<CrimsonModMenuSetItemChartFn>(GetProcAddress(host, "CrimsonModMenu_SetItemChart"));
        push = reinterpret_cast<CrimsonModMenuPushChartSampleFn>(GetProcAddress(host, "CrimsonModMenu_PushChartSample"));
        if (!setChart || !push) { setChart = nullptr; push = nullptr; return; }
        CrimsonChartSeries series[2]{};
        series[0].label = "CPU";
        series[1].label = "GPU";
        CrimsonChart chart{};
        chart.struct_size = sizeof(chart);
        chart.kind = CRIMSON_CHART_LINE;
        chart.flags = CRIMSON_CHART_FIXED_Y_MIN;
        chart.y_min = 0.0f;
        chart.value_format = "%.1f ms";
        chart.series = series;
        chart.series_count = 2;
        if (!setChart("example.perf", "stats", "frame_time", &chart)) { setChart = nullptr; push = nullptr; }
    }

    void Sample(float cpuMs, float gpuMs) const {
        if (!push) return;
        push("example.perf", "stats", "frame_time", 0, cpuMs);
        push("example.perf", "stats", "frame_time", 1, gpuMs);
    }
};
```

Call Connect after registering the mod, with the frame_time item registered as LONG_TEXT. Sample can run on the mod's own thread. Stop sampling before unregistering the mod.
