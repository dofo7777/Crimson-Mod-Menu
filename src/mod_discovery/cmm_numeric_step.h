#pragma once
#include <algorithm>
#include <cmath>

namespace cmm {
// 所有交互以最小值为步进原点，保留两端可达；用 double 避免小步进的中间计算丢失。
// All interaction uses the minimum as the step origin and preserves reachable endpoints; double intermediates retain small steps.
inline float SnapNumericStep(float value,float minimum,float maximum,float step) {
    if (!std::isfinite(value) || !std::isfinite(minimum) || !std::isfinite(maximum) || maximum<minimum) return minimum;
    if (value<=minimum) return minimum;
    if (value>=maximum) return maximum;
    if (!std::isfinite(step) || step<=0) step=1;
    return static_cast<float>(std::clamp(double(minimum)+std::round((double(value)-minimum)/step)*step,double(minimum),double(maximum)));
}
inline float AdvanceNumericStep(float value,float minimum,float maximum,float step,int direction) {
    if (!std::isfinite(step) || step<=0) step=1;
    if (!std::isfinite(value) || maximum<minimum) return minimum;
    const double index=(double(value)-minimum)/step;
    const double nearest=std::round(index);
    // 网格点写回 float 后会有舍入；用同精度回算识别它，避免大索引的小步进原地不动。
    // Stored grid points round to float; compare at that precision so small steps at large indices do not stall.
    const float gridValue=static_cast<float>(double(minimum)+nearest*step);
    const double stable=gridValue==value || std::abs(index-nearest)<1e-5 ? nearest : index;
    const double next=direction<0 ? std::ceil(stable)-1 : std::floor(stable)+1;
    return static_cast<float>(std::clamp(double(minimum)+next*step,double(minimum),double(maximum)));
}
// 整数控件的双精度步进路径：整值与约束全程以 double 计算，避免经 float 中转丢失大整数精度。
// Double-precision step path for integer controls: values and constraints stay in double end to end, avoiding float round-trips that lose large-integer precision.
inline double AdvanceNumericStepDouble(double value,double minimum,double maximum,double step,int direction) {
    if (!std::isfinite(step) || step<=0) step=1;
    if (!std::isfinite(value) || !std::isfinite(minimum) || !std::isfinite(maximum) || maximum<minimum) return minimum;
    const double index=(value-minimum)/step;
    const double nearest=std::round(index);
    const double gridValue=minimum+nearest*step;
    const double stable=gridValue==value || std::abs(index-nearest)<1e-5 ? nearest : index;
    const double next=direction<0 ? std::ceil(stable)-1 : std::floor(stable)+1;
    return std::clamp(minimum+next*step,minimum,maximum);
}
}
