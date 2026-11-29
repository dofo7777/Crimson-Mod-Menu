#pragma once
#include "crimson_mod_menu_api_v1.h"

// 图表附加在已注册的 LONG_TEXT 行上；旧宿主没有这些导出时仍显示该行的标题与说明文本。
// Charts attach to a registered LONG_TEXT row; an older host without these exports still shows that row's title and description text.
#define CRIMSON_CHART_MAX_SERIES 4u
#define CRIMSON_CHART_MAX_POINTS 512u
#define CRIMSON_CHART_DEFAULT_POINTS 120u
#define CRIMSON_CHART_MAX_HEIGHT_ROWS 8u
#define CRIMSON_CHART_DEFAULT_HEIGHT_ROWS 3u

enum CrimsonChartKind {
    CRIMSON_CHART_LINE = 0,
    CRIMSON_CHART_AREA = 1,
    CRIMSON_CHART_BARS = 2
};

// 未设置的边界按可见数据自动缩放；可单独固定最小值或最大值。
// Unset bounds auto-scale to the visible data; the minimum and maximum can be fixed independently.
enum CrimsonChartFlags {
    CRIMSON_CHART_FIXED_Y_MIN = 1,
    CRIMSON_CHART_FIXED_Y_MAX = 2
};

// 一条数据序列；values 从旧到新排列，宿主复制最后 capacity 个值。color.a 为零时使用主题调色板。
// One data series; values run oldest to newest and the host copies the last capacity values. Zero color.a selects the theme palette.
typedef struct CrimsonChartSeries {
    const char* label;
    const float* values;
    uint32_t value_count;
    // 环形缓冲容量 1..512；零表示 CRIMSON_CHART_DEFAULT_POINTS 与 value_count 中的较大者（不超过 512）。
    // Ring buffer capacity 1..512; zero means the larger of CRIMSON_CHART_DEFAULT_POINTS and value_count (at most 512).
    uint32_t capacity;
    CrimsonColorRGBA color;
    uint32_t reserved;
} CrimsonChartSeries;

// struct_size 必须等于 sizeof(CrimsonChart)；value_format 为空或含一个 %f/%g 转换（如 "%.1f ms"）。
// struct_size must equal sizeof(CrimsonChart); value_format is empty or holds one %f/%g conversion (such as "%.1f ms").
typedef struct CrimsonChart {
    uint32_t struct_size;
    uint32_t kind;
    uint32_t flags;
    // 图表高度按标准行数计 1..8；零表示 3 行。
    // Chart height in standard rows 1..8; zero means 3 rows.
    uint32_t height_rows;
    float y_min;
    float y_max;
    const char* value_format;
    const CrimsonChartSeries* series;
    uint32_t series_count;
    uint32_t reserved;
} CrimsonChart;

// 宿主在返回前复制全部输入；传空指针移除图表。非有限采样值作为缺口保存并在绘制和缩放时跳过。
// The host copies all input before returning; a null chart removes it. Non-finite samples are stored as gaps and skipped when drawing and scaling.
typedef int (*CrimsonModMenuSetItemChartFn)(const char* mod_id, const char* tab_key, const char* item_key, const CrimsonChart* chart);
// 向已设置的图表序列追加一个采样，写满后覆盖最旧值；不触发页面重建，可从任意线程高频调用。
// Append one sample to a configured chart series, overwriting the oldest once full; it triggers no page rebuild and may be called frequently from any thread.
typedef int (*CrimsonModMenuPushChartSampleFn)(const char* mod_id, const char* tab_key, const char* item_key, uint32_t series_index, float value);
#ifdef __cplusplus
extern "C" {
#endif
CRIMSON_HOST_API int CrimsonModMenu_SetItemChart(const char* mod_id, const char* tab_key, const char* item_key, const CrimsonChart* chart);
CRIMSON_HOST_API int CrimsonModMenu_PushChartSample(const char* mod_id, const char* tab_key, const char* item_key, uint32_t series_index, float value);
#ifdef __cplusplus
}
#endif
