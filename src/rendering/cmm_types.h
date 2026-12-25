#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

// 本文件：渲染层共用的几何与颜色值类型 —— 不依赖任何图形 API，供排版、绘制命令与测试共用
// This file: geometry and color value types shared by the render layer — free of any graphics API so
// layout, draw commands and tests share them.

namespace cmm::rendering {

struct Rect {
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;

    float Width() const noexcept { return right - left; }
    float Height() const noexcept { return bottom - top; }
    bool Empty() const noexcept { return right <= left || bottom <= top; }
    bool operator==(const Rect&) const = default;
};

struct Point {
    float x = 0.0f;
    float y = 0.0f;
    bool operator==(const Point&) const = default;
};

// 非预乘线性颜色；a 为不透明度。
// Non-premultiplied linear color; a is opacity.
struct Color {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
    float a = 1.0f;
    bool operator==(const Color&) const = default;
};

// 二维仿射变换，列主序，等价于常见的 (m11 m12 / m21 m22 / dx dy) 排布。
// Two-dimensional affine transform in column-major order, matching the usual (m11 m12 / m21 m22 / dx dy) layout.
struct Matrix {
    float m11 = 1.0f, m12 = 0.0f;
    float m21 = 0.0f, m22 = 1.0f;
    float dx = 0.0f, dy = 0.0f;

    // 单位矩阵判断；静态构造见 Identity()。
    // Unit-matrix test; the factory is Identity().
    bool IsIdentity() const noexcept {
        return m11 == 1.0f && m12 == 0.0f && m21 == 0.0f && m22 == 1.0f && dx == 0.0f && dy == 0.0f;
    }

    Point Apply(float x, float y) const noexcept {
        return {x * m11 + y * m21 + dx, x * m12 + y * m22 + dy};
    }

    Matrix operator*(const Matrix& value) const noexcept {
        Matrix result;
        result.m11 = m11 * value.m11 + m12 * value.m21;
        result.m12 = m11 * value.m12 + m12 * value.m22;
        result.m21 = m21 * value.m11 + m22 * value.m21;
        result.m22 = m21 * value.m12 + m22 * value.m22;
        result.dx = dx * value.m11 + dy * value.m21 + value.dx;
        result.dy = dx * value.m12 + dy * value.m22 + value.dy;
        return result;
    }

    // 单位矩阵：既有的绘制调用在每帧开始时用它复位变换。
    // The unit matrix; existing draw calls use it to reset the transform at the start of a frame.
    static Matrix Identity() noexcept { return Matrix{}; }

    static Matrix Translation(float x, float y) noexcept {
        Matrix result;
        result.dx = x;
        result.dy = y;
        return result;
    }

    static Matrix Scale(float x, float y) noexcept {
        Matrix result;
        result.m11 = x;
        result.m22 = y;
        return result;
    }

    // 绕某点缩放：先平移到原点，缩放后再平移回去，供轮盘选中项的放大使用。
    // Scale about a point: translate to the origin, scale, translate back; the radial wheel uses it for the focused slot.
    static Matrix Scale(float x, float y, const Point& center) noexcept {
        return Translation(-center.x, -center.y) * Scale(x, y) * Translation(center.x, center.y);
    }

    // 旋转角以度为单位，正值为顺时针，与既有绘制调用的角度语义一致。
    // The angle is in degrees and turns clockwise, matching the angle convention the existing draw calls use.
    static Matrix Rotation(float degrees) noexcept {
        const float radians = degrees * 3.14159265358979323846f / 180.0f;
        const float cosine = std::cos(radians);
        const float sine = std::sin(radians);
        Matrix result;
        result.m11 = cosine;
        result.m12 = sine;
        result.m21 = -sine;
        result.m22 = cosine;
        return result;
    }
};

// 变换的最大轴向缩放：把设备像素容差换算成逻辑单位，贝塞尔展平与圆弧细分都按它取步长。
// The transform's largest axis scale; device-pixel tolerances convert to logical units by it, and both the
// Bezier flattener and the arc subdivision derive their step from it.
inline float MatrixScale(const Matrix& matrix) noexcept {
    if (!std::isfinite(matrix.m11) || !std::isfinite(matrix.m12) ||
        !std::isfinite(matrix.m21) || !std::isfinite(matrix.m22)) return 1.0f;
    const float x = std::sqrt(matrix.m11 * matrix.m11 + matrix.m12 * matrix.m12);
    const float y = std::sqrt(matrix.m21 * matrix.m21 + matrix.m22 * matrix.m22);
    const float scale = (std::max)(x, y);
    return scale > 0.0f && std::isfinite(scale) ? scale : 1.0f;
}

// 变换是否含旋转或错切：只有平移与轴向缩放能安全折算成轴对齐包围框。
// Whether the transform rotates or shears; only translation and axis scaling fold safely into an
// axis-aligned bounding box.
inline bool HasRotation(const Matrix& matrix) noexcept {
    return std::fabs(matrix.m12) > 1.0e-5f || std::fabs(matrix.m21) > 1.0e-5f;
}

// 三次/二次贝塞尔展平器：把曲线折成折线点，扁平度容差以设备像素给出并除以当前缩放，
// 因此放大后的界面按同样清晰度细分，缩小后的菜单不会浪费点数。
// Cubic and quadratic Bezier flattener: folds a curve into polyline points. The flatness tolerance is given in
// device pixels and divided by the current scale, so a zoomed menu subdivides to the same sharpness and a zoomed
// out one never wastes points.
// 只依赖本文件的几何类型，绘制目标与 SDK 共用同一套展平结果。
// It depends only on the geometry types in this file, so the drawing target and the SDK share one flattened result.
class CubicPath {
public:
    // 0.2 设备像素的容差在肉眼分辨率之下，同时把常见圆弧控制在几十段内。
    // A 0.2 device-pixel tolerance sits under visible resolution and keeps typical arcs within a few dozen segments.
    static constexpr float kDefaultTolerancePixels = 0.2f;
    // 单条子路径的点数上限：退化控制点或极端缩放都不会产生无界增长。
    // Point cap for one sub-path: degenerate control points or extreme zoom never grow without bound.
    static constexpr std::size_t kMaxPoints = 4096;

    CubicPath() = default;
    // scale 取当前变换的缩放；构造后仍可用 SetScale 跟随每帧的视口缩放。
    // scale is the current transform's scale and can still follow the per-frame viewport zoom through SetScale.
    explicit CubicPath(float scale, float tolerancePixels = kDefaultTolerancePixels) noexcept {
        SetScale(scale);
        SetTolerancePixels(tolerancePixels);
    }

    void SetScale(float scale) noexcept { scale_ = std::isfinite(scale) && scale > 0.0f ? scale : 1.0f; }
    float Scale() const noexcept { return scale_; }
    void SetTolerancePixels(float pixels) noexcept {
        tolerancePixels_ = std::isfinite(pixels) && pixels > 0.0f ? pixels : kDefaultTolerancePixels;
    }
    float TolerancePixels() const noexcept { return tolerancePixels_; }
    // 逻辑单位的容差：展平在变换前的坐标空间中比较。
    // The logical-unit tolerance; flattening compares in pre-transform coordinates.
    float Tolerance() const noexcept { return tolerancePixels_ / scale_; }

    void Clear() noexcept {
        points_.clear();
        start_ = {};
        hasStart_ = false;
    }
    bool Empty() const noexcept { return points_.empty(); }
    std::size_t Count() const noexcept { return points_.size(); }
    const std::vector<Point>& Points() const noexcept { return points_; }
    const Point& operator[](std::size_t index) const noexcept { return points_[index]; }

    // 开始一条子路径；重复点被忽略，相邻重合点不会产生零长度线段。
    // Start a sub-path; a repeated point is ignored so neighbouring duplicates never produce zero-length segments.
    void MoveTo(const Point& point) {
        if (hasStart_ && !points_.empty() && points_.size() == 1 && points_.front() == point) return;
        if (!points_.empty() && points_.back() == point) return;
        NewSubpath(point);
    }
    void LineTo(const Point& point) { Add(point); }
    // 三次曲线：两个控制点与终点，按容差递归细分。
    // Cubic curve: two control points and the end point, subdivided recursively to the tolerance.
    void CubicTo(const Point& control1, const Point& control2, const Point& end) {
        if (!hasStart_) NewSubpath(control1);
        const Point from = points_.empty() ? start_ : points_.back();
        Flatten(from, control1, control2, end, 0);
        hasStart_ = true;
    }
    // 二次曲线按等价三次曲线处理，避免第二套细分代码。
    // A quadratic curve maps onto the equivalent cubic so there is only one subdivision path.
    void QuadTo(const Point& control, const Point& end) {
        const Point from = points_.empty() ? start_ : points_.back();
        const Point control1{from.x + (control.x - from.x) * (2.0f / 3.0f),
                             from.y + (control.y - from.y) * (2.0f / 3.0f)};
        const Point control2{end.x + (control.x - end.x) * (2.0f / 3.0f),
                             end.y + (control.y - end.y) * (2.0f / 3.0f)};
        CubicTo(control1, control2, end);
    }
    // 椭圆弧：从 startRadians 起按 sweepRadians 扫过，步长由（半径, 容差）反解，调用方先 MoveTo 到起点。
    // Ellipse arc: sweeps sweepRadians from startRadians with the step solved from the radius and the tolerance;
    // the caller MoveTo's the start point first.
    void Arc(const Point& center, float radiusX, float radiusY, float startRadians, float sweepRadians) {
        const float radius = (std::max)(std::fabs(radiusX), std::fabs(radiusY));
        const float tolerance = Tolerance();
        unsigned steps = 8;
        if (radius > 0.0f && std::isfinite(radius) && std::isfinite(sweepRadians)) {
            // 弦高误差反解步长 Δ = 2 acos(1 - tol / r)：容差大于半径时一段直线即可。
            // Chord-height error solves the step as Δ = 2 acos(1 - tol / r); a tolerance above the radius needs one segment.
            const float ratio = std::clamp(1.0f - tolerance / radius, -1.0f, 1.0f);
            const float step = 2.0f * std::acos(ratio);
            if (std::isfinite(step) && step > 1.0e-4f) {
                // 商用 double 计算并先在浮点域钳制到 [1,1024]：超大但有限的 sweepRadians 或极小的 step
                // 会让商超过 unsigned 范围，先 static_cast 再 clamp 本身就是未定义行为。
                // The quotient is computed in double and clamped to [1,1024] in the floating domain first: a huge
                // but finite sweepRadians or a tiny step would push the quotient past the unsigned range, and
                // casting before clamping is itself undefined behavior.
                const double quotient = std::ceil(std::fabs(static_cast<double>(sweepRadians)) /
                                                  static_cast<double>(step));
                steps = quotient >= 1024.0 ? 1024u
                    : (quotient <= 1.0 ? 1u : static_cast<unsigned>(quotient));
            }
        }
        steps = std::clamp(steps, 1u, 1024u);
        for (unsigned i = 1; i <= steps; ++i) {
            const float angle = startRadians + sweepRadians * static_cast<float>(i) / static_cast<float>(steps);
            Add({center.x + radiusX * std::cos(angle), center.y + radiusY * std::sin(angle)});
        }
    }
    // 闭合子路径：首末点不同时补一条回到起点的线，填充与描边因此共用同一份点集。
    // Close the sub-path: when the last point differs from the start it appends the closing line, so fills and
    // strokes share one point list.
    void Close() {
        if (!hasStart_ || points_.size() < 2 || points_.back() == start_) return;
        Add(start_);
    }

private:
    void NewSubpath(const Point& point) {
        start_ = point;
        hasStart_ = true;
        Add(point);
    }
    void Add(const Point& point) {
        if (points_.size() >= kMaxPoints) return;
        if (!points_.empty() && points_.back() == point) return;
        points_.push_back(point);
    }
    static Point Mid(const Point& a, const Point& b) noexcept {
        return {(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f};
    }
    // 点到基线段的距离；基线退化成一个点时取到该点的距离。
    // Distance from a point to the baseline segment; a degenerate baseline measures to the single point.
    static float DistanceToLine(const Point& point, const Point& from, const Point& to) noexcept {
        const float dx = to.x - from.x, dy = to.y - from.y;
        const float length = std::sqrt(dx * dx + dy * dy);
        const float offsetX = point.x - from.x, offsetY = point.y - from.y;
        if (length <= 1.0e-6f) return std::sqrt(offsetX * offsetX + offsetY * offsetY);
        return std::fabs(dx * offsetY - dy * offsetX) / length;
    }
    bool Flat(const Point& p0, const Point& p1, const Point& p2, const Point& p3) const noexcept {
        const float tolerance = Tolerance();
        return DistanceToLine(p1, p0, p3) <= tolerance && DistanceToLine(p2, p0, p3) <= tolerance;
    }
    void Flatten(const Point& p0, const Point& p1, const Point& p2, const Point& p3, unsigned depth) {
        if (points_.size() >= kMaxPoints) return;
        if (depth >= 16u || Flat(p0, p1, p2, p3)) {
            Add(p3);
            return;
        }
        // de Casteljau 对分：两段的重建点即各层中点。
        // de Casteljau bisection: each level's reconstruction points are the midpoints.
        const Point p01 = Mid(p0, p1), p12 = Mid(p1, p2), p23 = Mid(p2, p3);
        const Point p012 = Mid(p01, p12), p123 = Mid(p12, p23);
        const Point middle = Mid(p012, p123);
        Flatten(p0, p01, p012, middle, depth + 1);
        Flatten(middle, p123, p23, p3, depth + 1);
    }

    std::vector<Point> points_;
    float scale_ = 1.0f;
    float tolerancePixels_ = kDefaultTolerancePixels;
    Point start_{};
    bool hasStart_ = false;
};

} // namespace cmm::rendering
