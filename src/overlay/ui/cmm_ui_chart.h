// 图表行绘制：附加在长文本行上的折线 / 面积 / 柱状图
// Chart row rendering: line / area / bar charts attached to long-text rows
#pragma once

#include "cmm_ui_widgets.h"

namespace cmm::ui {

// 只在行可见时调用；数据从 ChartStore 复制快照后绘制，不持有图表锁。
// Called only for visible rows; data is copied from ChartStore as a snapshot and drawn without holding the chart lock.
void RenderChartRow(const RenderContext& ctx, const DisplayRow& row);

} // namespace cmm::ui
