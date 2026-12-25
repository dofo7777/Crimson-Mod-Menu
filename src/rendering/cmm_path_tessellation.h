#pragma once

#include <tesselator.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <numbers>
#include <span>
#include <vector>

namespace cmm::path_tessellation {

using Tess = std::unique_ptr<TESStesselator, decltype(&tessDeleteTess)>;

inline Tess NewTess() { return Tess(tessNewTess(nullptr), tessDeleteTess); }

template<class Point>
void SimplifyStroke(std::vector<Point>& points, float tolerance) {
    if (points.size() < 32) return;
    const float toleranceSquared = tolerance * tolerance;
    // 分段只用于简化搜索；所有保留的边仍进入同一个轮廓和同一次合成。
    // Limit the simplification search windows. The retained edges still form one outline and one composite.
    constexpr std::size_t window = 64;
    std::size_t written = 1;
    for (std::size_t start = 0, last = points.size() - 1; start < last;) {
        const std::size_t end = (std::min)(start + window, last);
        std::array<std::size_t, window> ends;
        std::size_t depth = 0;
        ends[depth++] = end;
        Point begin = points[0];
        if (written > 1) begin = points[written - 1];
        while (depth > 0) {
            const std::size_t candidate = ends[depth - 1];
            const Point finish = points[candidate];
            const float dx = finish.x - begin.x, dy = finish.y - begin.y;
            const float lengthSquared = dx * dx + dy * dy;
            float maxError = toleranceSquared;
            std::size_t split = 0;
            for (std::size_t j = start + 1; j < candidate; ++j) {
                const float x = points[j].x - begin.x, y = points[j].y - begin.y;
                const float t = lengthSquared > 0.f ? std::clamp((x * dx + y * dy) / lengthSquared, 0.f, 1.f) : 0.f;
                const float ex = x - t * dx, ey = y - t * dy;
                const float error = ex * ex + ey * ey;
                if (error > maxError) { maxError = error; split = j; }
            }
            if (split != 0) {
                ends[depth++] = split;
            } else {
                --depth;
                points[written++] = finish;
                begin = finish;
                start = candidate;
            }
        }
    }
    points.resize(written);
}

template<class Point>
Point Unit(const Point& a, const Point& b) {
    const float x = b.x - a.x, y = b.y - a.y;
    const float length = std::hypot(x, y);
    return length > 0.f ? Point{x / length, y / length} : Point{};
}

template<class Point>
Point Move(const Point& p, const Point& direction, float distance) {
    return {p.x + direction.x * distance, p.y + direction.y * distance};
}

template<class Point>
bool Add(TESStesselator* tess, const Point* points, int count) {
    static_assert(sizeof(Point) == 2 * sizeof(TESSreal));
    // 提交前验证所有生成点有限：描边偏移、斜接与圆弧等派生计算可能产生 Inf/NaN，脏点会静默污染细分结果。
    // 本项目内置的 libtess2 中 tessAddContour 返回 void，没有可检查的返回值，故失败判定完全依赖上述校验。
    // Validate every generated point before submitting: derived computations such as stroke offsets, miters
    // and arcs can produce Inf/NaN, and dirty points would silently poison the tessellation.
    // The vendored libtess2 declares tessAddContour as returning void, so there is no return value to
    // check; failure detection relies entirely on the validation above.
    for (int i = 0; i < count; ++i)
        if (!std::isfinite(points[i].x) || !std::isfinite(points[i].y)) return false;
    tessAddContour(tess, 2, points, sizeof(Point), count);
    return true;
}

template<class Point>
bool Arc(TESStesselator* tess, const Point& center, const Point& first, const Point& last,
         float sweep, float radius, bool disk = false) {
    constexpr float turn = 2.f * std::numbers::pi_v<float>;
    const float step = 2.f * std::acos(std::clamp(1.f - 0.125f / radius, -1.f, 1.f));
    const int segments = static_cast<int>(std::clamp(std::ceil(sweep / step), disk ? 8.f : 1.f, 32.f));
    std::array<Point, 34> contour;
    int count = 0;
    if (!disk) contour[count++] = center;
    contour[count++] = Move(center, first, radius);
    const float start = std::atan2(first.y, first.x);
    for (int i = 1; i < segments; ++i) {
        const float angle = start + (disk ? turn : sweep) * static_cast<float>(i) / segments;
        contour[count++] = Move(center, Point{std::cos(angle), std::sin(angle)}, radius);
    }
    if (!disk) contour[count++] = Move(center, last, radius);
    return Add(tess, contour.data(), count);
}

template<class Point>
void OutlineArc(std::vector<Point>& outline, const Point& center, const Point& from,
                const Point& to, float sweep, float radius) {
    const float step = 2.f * std::acos(std::clamp(1.f - 0.125f / radius, -1.f, 1.f));
    const int segments = static_cast<int>(std::clamp(std::ceil(sweep / step), 1.f, 32.f));
    outline.push_back(Move(center, from, radius));
    for (int i = 1; i < segments; ++i) {
        const float angle = sweep * static_cast<float>(i) / segments;
        const Point n{from.x * std::cos(angle) - from.y * std::sin(angle),
                      from.x * std::sin(angle) + from.y * std::cos(angle)};
        outline.push_back(Move(center, n, radius));
    }
    outline.push_back(Move(center, to, radius));
}

template<class Point>
bool StrokeOutline(TESStesselator* tess, std::span<const Point> points, float radius, bool closed) {
    constexpr float pi = std::numbers::pi_v<float>;
    std::vector<Point> outline;
    outline.reserve(points.size() * 3);
    std::size_t firstSide = 0;
    for (int side = 0; side != 2; ++side) {
        const auto at = [&](std::size_t i) -> const Point& { return points[side == 0 ? i : points.size() - 1 - i]; };
        Point incoming = closed ? Unit(at(points.size() - 1), at(0)) : Unit(at(0), at(1));
        if (!closed) outline.push_back(Move(at(0), Point{incoming.y, -incoming.x}, radius));
        for (std::size_t i = closed ? 0 : 1, end = points.size() - (closed ? 0 : 1); i < end; ++i) {
            const Point p = at(i), q = at((i + 1) % points.size());
            const Point outgoing = Unit(p, q);
            const Point a{incoming.y, -incoming.x}, b{outgoing.y, -outgoing.x};
            const float dot = a.x * b.x + a.y * b.y;
            const float cross = a.x * b.y - a.y * b.x;
            if (dot < -0.99f) return false;
            if (cross > 1.e-5f) {
                OutlineArc(outline, p, a, b, std::atan2(cross, dot), radius);
            } else {
                const auto& previous = at((i + points.size() - 1) % points.size());
                const float setback = radius * std::fabs(cross) / (1.f + dot);
                // 短边的内斜接可能越过相邻端点。沿两条边的原始角点和中心连接，保留正环绕的并集。
                // A short edge's inner miter can pass its end. Keep the original corners and center so the
                // sweep resolves their overlap with positive winding.
                if (2.f * setback > (std::min)(std::hypot(p.x - previous.x, p.y - previous.y),
                                              std::hypot(q.x - p.x, q.y - p.y))) {
                    outline.push_back(Move(p, a, radius));
                    outline.push_back(p);
                    outline.push_back(Move(p, b, radius));
                } else {
                    outline.push_back(Move(p, Point{a.x + b.x, a.y + b.y}, radius / (1.f + dot)));
                }
            }
            incoming = outgoing;
        }
        if (closed) {
            if (side == 0) firstSide = outline.size();
        } else {
            const Point n{incoming.y, -incoming.x};
            OutlineArc(outline, at(points.size() - 1), n, Point{-n.x, -n.y}, pi, radius);
        }
    }
    if (closed) {
        if (!Add(tess, outline.data(), static_cast<int>(firstSide))) return false;
        if (!Add(tess, outline.data() + firstSide, static_cast<int>(outline.size() - firstSide))) return false;
    } else {
        if (!Add(tess, outline.data(), static_cast<int>(outline.size()))) return false;
    }
    return true;
}

template<class Point>
bool Stroke(TESStesselator* tess, std::span<const Point> points, float radius, bool closed) {
    constexpr float pi = std::numbers::pi_v<float>;
    const auto count = points.size();
    if (count == 1) {
        return Arc(tess, points[0], Point{1, 0}, Point{}, 2.f * pi, radius, true);
    }
    if (StrokeOutline(tess, points, radius, closed && count > 2)) return true;
    if (count > 4) {
        // 两段轮廓仍进入同一次 CPU 并集；接合处的圆帽不会成为独立绘制或重复混合。
        // Both outlines go into the same CPU union; their round caps are never drawn or blended separately.
        const auto middle = count / 2;
        if (!Stroke(tess, points.first(middle + 1), radius, false)) return false;
        if (!Stroke(tess, points.subspan(middle), radius, false)) return false;
        if (closed) {
            const Point closing[]{points.back(), points.front()};
            if (!Stroke(tess, std::span<const Point>(closing), radius, false)) return false;
        }
        return true;
    }
    const auto edges = closed && count > 2 ? count : count - 1;
    Point previous = edges == count ? Unit(points.back(), points.front()) : Point{};
    for (std::size_t i = 0; i < edges; ++i) {
        const Point a = points[i], b = points[(i + 1) % count];
        const Point direction = Unit(a, b), right{direction.y, -direction.x};
        const Point quad[]{Move(a, right, radius), Move(b, right, radius),
                           Move(b, right, -radius), Move(a, right, -radius)};
        if (!Add(tess, quad, 4)) return false;
        if (i == 0 && edges != count) {
            if (!Arc(tess, a, Point{-right.x, -right.y}, right, pi, radius)) return false;
        } else {
            const float turn = std::atan2(previous.x * direction.y - previous.y * direction.x,
                                          previous.x * direction.x + previous.y * direction.y);
            const Point oldRight{previous.y, -previous.x};
            if (turn > 1.0e-5f) {
                if (!Arc(tess, a, oldRight, right, turn, radius)) return false;
            } else if (turn < -1.0e-5f) {
                if (!Arc(tess, a, Point{-right.x, -right.y}, Point{-oldRight.x, -oldRight.y}, -turn, radius)) return false;
            }
        }
        if (i + 1 == edges && edges != count)
            if (!Arc(tess, b, right, Point{-right.x, -right.y}, pi, radius)) return false;
        previous = direction;
    }
    return true;
}

template<class Point>
Point BoundaryNormal(const Point& previous, const Point& p, const Point& next) {
    const Point a = Unit(previous, p), b = Unit(p, next);
    const float inverse = 1.f / (std::max)(0.5f, 1.f + a.x * b.x + a.y * b.y);
    return {(a.y + b.y) * inverse, -(a.x + b.x) * inverse};
}

template<class Point, class Emit>
bool ConvexFill(const std::vector<Point>& points, float fringe, const Emit& emit, bool& handled) {
    constexpr std::size_t maxPoints = 24;
    const auto count = points.size();
    if (count < 3 || count > maxPoints) return true;
    const auto cross = [](const Point& a, const Point& b, const Point& c) {
        return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    };
    const float direction = cross(points[0], points[1], points[2]) >= 0.f ? 1.f : -1.f;
    std::array<Point, maxPoints> inner, outer;
    for (std::size_t i = 0; i < count; ++i) {
        const Point previous = points[(i + count - 1) % count], p = points[i], next = points[(i + 1) % count];
        for (std::size_t j = 0; j < count; ++j) {
            if (j != i && j != (i + 1) % count && cross(p, next, points[j]) * direction <= 0.f) return true;
        }
        const Point normal = BoundaryNormal(previous, p, next);
        inner[i] = Move(p, normal, -fringe * direction);
        outer[i] = Move(p, normal, fringe * direction);
    }
    // 极细和尖锐的形状需要由通用细分检查收缩边界。
    // Let the general tessellator handle a collapsed offset at a narrow or sharp corner.
    for (std::size_t i = 0; i < count; ++i) {
        const auto j = (i + 1) % count;
        const Point a = Unit(points[i], points[j]), b = Unit(inner[i], inner[j]);
        if (a.x * b.x + a.y * b.y < 0.95f) return true;
    }
    handled = true;
    for (std::size_t i = 1; i + 1 < count; ++i) {
        if (!emit(inner[0], inner[i], inner[i + 1], 1.f, 1.f, 1.f)) return false;
    }
    if (fringe == 0.f) return true;
    for (std::size_t i = 0; i < count; ++i) {
        const auto j = (i + 1) % count;
        if (!emit(inner[i], outer[i], outer[j], 1.f, 0.f, 0.f) ||
            !emit(inner[i], outer[j], inner[j], 1.f, 0.f, 1.f)) return false;
    }
    return true;
}

template<class Point, class Emit>
bool Triangulate(TESStesselator* tess, float coverage, const Emit& emit) {
    const TESSreal normal[]{0, 0, 1};
    if (!tessTesselate(tess, TESS_WINDING_NONZERO, TESS_POLYGONS, 3, 2, normal)) return false;
    const auto* points = tessGetVertices(tess);
    const auto* indices = tessGetElements(tess);
    const auto point = [points](TESSindex index) { return Point{points[2 * index], points[2 * index + 1]}; };
    for (int i = 0, count = tessGetElementCount(tess); i < count; ++i, indices += 3) {
        if (!emit(point(indices[0]), point(indices[1]), point(indices[2]), coverage, coverage, coverage)) return false;
    }
    return true;
}

template<class Point, class Emit>
bool Finish(TESStesselator* tess, float fringe, float peak, const Emit& emit) {
    if (fringe == 0.f) return Triangulate<Point>(tess, peak, emit);
    const TESSreal normal[]{0, 0, 1};
    if (!tessTesselate(tess, TESS_WINDING_NONZERO, TESS_BOUNDARY_CONTOURS, 0, 2, normal)) return false;
    auto mesh = NewTess();
    if (!mesh) return false;
    const auto* xy = tessGetVertices(tess);
    const auto* ranges = tessGetElements(tess);
    std::vector<Point> inner, outer;
    std::vector<float> coverage;
    for (int i = 0, count = tessGetElementCount(tess); i < count; ++i) {
        const int start = ranges[i * 2], size = ranges[i * 2 + 1];
        const auto point = [xy, start](int j) { return Point{xy[(start + j) * 2], xy[(start + j) * 2 + 1]}; };
        inner.resize(size);
        outer.resize(size);
        for (int j = 0; j < size; ++j) {
            const Point p = point(j);
            const Point outward = BoundaryNormal(point((j + size - 1) % size), p, point((j + 1) % size));
            inner[j] = Move(p, outward, -fringe);
            outer[j] = Move(p, outward, 0.5f);
        }
        if (!Add(mesh.get(), outer.data(), size)) return false;
        coverage.insert(coverage.end(), size, 0.f);
        if (!Add(mesh.get(), inner.data(), size)) return false;
        coverage.insert(coverage.end(), size, peak);
    }
    if (coverage.empty()) return true;
    // 同一次细分保留内外边界约束；即使边缘带互相交叉，各区域也只栅格化一次。
    // Tessellate both boundaries in one operation. Even intersecting coverage ramps rasterize each region once.
    if (!tessTesselate(mesh.get(), TESS_WINDING_POSITIVE, TESS_POLYGONS, 3, 2, normal)) return false;
    const auto* positions = tessGetVertices(mesh.get());
    const auto* origins = tessGetVertexIndices(mesh.get());
    const auto* indices = tessGetElements(mesh.get());
    const auto vertex = [positions](TESSindex i) { return Point{positions[2 * i], positions[2 * i + 1]}; };
    std::vector<float> vertexCoverage(static_cast<std::size_t>(tessGetVertexCount(mesh.get())));
    for (TESSindex i = 0; i < tessGetVertexCount(mesh.get()); ++i) {
        if (origins[i] != TESS_UNDEF) {
            vertexCoverage[i] = coverage[origins[i]];
            continue;
        }
        // 偏移边界交叉产生的新顶点按原轮廓取覆盖率。
        // Recover coverage for vertices created by intersecting the offset boundaries from the original contour.
        const Point p = vertex(i);
        float distanceSquared = 1.f;
        int winding = 0;
        for (int loop = 0; loop < tessGetElementCount(tess); ++loop) {
            const int start = ranges[2 * loop], count = ranges[2 * loop + 1];
            for (int j = 0; j < count; ++j) {
                const int a = 2 * (start + j), b = 2 * (start + (j + 1) % count);
                const float dx = xy[b] - xy[a], dy = xy[b + 1] - xy[a + 1];
                const float x = p.x - xy[a], y = p.y - xy[a + 1];
                const float lengthSquared = dx * dx + dy * dy;
                if (lengthSquared == 0.f) continue;
                const float cross = dx * y - dy * x;
                if (p.x >= (std::min)(xy[a], xy[b]) - 1.f && p.x <= (std::max)(xy[a], xy[b]) + 1.f &&
                    p.y >= (std::min)(xy[a + 1], xy[b + 1]) - 1.f && p.y <= (std::max)(xy[a + 1], xy[b + 1]) + 1.f) {
                    const float q = std::clamp((x * dx + y * dy) / lengthSquared, 0.f, 1.f);
                    const float vx = x - q * dx, vy = y - q * dy;
                    distanceSquared = (std::min)(distanceSquared, vx * vx + vy * vy);
                }
                if (y >= 0.f && p.y < xy[b + 1] && cross > 0.f) ++winding;
                if (y < 0.f && p.y >= xy[b + 1] && cross < 0.f) --winding;
            }
        }
        const float distance = std::sqrt(distanceSquared);
        vertexCoverage[i] = peak * std::clamp((0.5f + (winding != 0 ? distance : -distance)) /
                                              (0.5f + fringe), 0.f, 1.f);
    }
    for (int i = 0, count = tessGetElementCount(mesh.get()); i < count; ++i, indices += 3) {
        const auto a = indices[0], b = indices[1], c = indices[2];
        if (!emit(vertex(a), vertex(b), vertex(c), vertexCoverage[a], vertexCoverage[b], vertexCoverage[c])) return false;
    }
    return true;
}

}
