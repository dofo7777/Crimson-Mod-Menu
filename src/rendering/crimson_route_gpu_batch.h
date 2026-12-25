#pragma once

// Crimson Route 原生 GPU 批处理器：正式运行时与自动基准共用同一份代码。
// D3D11 与 D3D12 都直接绘制到调用方提供的目标。
// 实心线和圆使用单像素覆盖的解析抗锯齿
#include <windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3d12.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <utility>
#include <vector>

namespace crimson_route_gpu_batch {

struct Color {
  float red = 1.0f;
  float green = 1.0f;
  float blue = 1.0f;
  float alpha = 1.0f;
};

// ScreenAffineTransform：Present 每帧只更新这组六个数，在顶点着色器中
// 重新计算当前地图的旋转、缩放和平移。地图几何按原生 Hook 发布的完整
// revision 重建；该结构仍供其它屏幕空间图层使用。
// enabled=false 时保持原来的屏幕坐标路径。
struct ScreenAffineTransform {
  float m00 = 1.0f;
  float m01 = 0.0f;
  float tx = 0.0f;
  float m10 = 0.0f;
  float m11 = 1.0f;
  float ty = 0.0f;
  float shapeScale = 1.0f;
  bool enabled = false;
  // 可选的当前屏幕圆形裁切。用于 retained 小地图矢量层：CPU 不再按
  // baseline 圆裁路线，Present 只更新当前圆心/半径并在像素阶段裁切。
  float clipCircleCenterX = 0.0f;
  float clipCircleCenterY = 0.0f;
  float clipCircleRadius = 0.0f;
  bool clipCircleEnabled = false;
};

// ResolveInverseScreenAffineTransform：合成缓存纹理时把当前屏幕像素映射回
// 栅格化基准帧。平移、缩放与旋转只更新常量，不要求重新绘制缓存内容。
inline bool ResolveInverseScreenAffineTransform(
    const ScreenAffineTransform& transform, std::array<float, 6>* inverse) {
  if (!inverse) return false;
  if (!transform.enabled) {
    *inverse = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    return true;
  }
  const float determinant =
      transform.m00 * transform.m11 - transform.m01 * transform.m10;
  if (!std::isfinite(determinant) || std::abs(determinant) < 0.000001f)
    return false;
  const float inverseDeterminant = 1.0f / determinant;
  const float m00 = transform.m11 * inverseDeterminant;
  const float m01 = -transform.m01 * inverseDeterminant;
  const float m10 = -transform.m10 * inverseDeterminant;
  const float m11 = transform.m00 * inverseDeterminant;
  const float tx = -(m00 * transform.tx + m01 * transform.ty);
  const float ty = -(m10 * transform.tx + m11 * transform.ty);
  if (!std::isfinite(m00) || !std::isfinite(m01) ||
      !std::isfinite(m10) || !std::isfinite(m11) ||
      !std::isfinite(tx) || !std::isfinite(ty))
    return false;
  *inverse = {m00, m01, tx, m10, m11, ty};
  return true;
}

// OutputColorTransform：批处理颜色默认按 SDR/sRGB 直接输出；HDR swap chain
// 则先把 Mod 的 sRGB 调色板转到线性工作空间，再在像素阶段编码到 scRGB
// 或 HDR10/PQ，避免把 0..1 的 SDR 数值误当成 HDR 目标值而出现过曝。
struct OutputColorTransform {
  // 0 = SDR/sRGB，1 = scRGB，2 = HDR10/PQ。
  float mode = 0.0f;
  // scRGB 使用“80 nit = 1.0”参考白；HDR10 使用实际 nits。
  float referenceWhite = 80.0f;
  // HDR10 studio range 需要把 full-range PQ 映射到 64..940/1023。
  float studioRange = 0.0f;
  // 8-bit sRGB swap chains perform the final encode in the RTV. The shader
  // must therefore provide linear premultiplied source values for correct
  // coverage blending instead of sending the DIB's sRGB bytes through twice.
  float targetIsSrgb = 0.0f;
  // 普通 UNORM swapchain 也可能声明 G22/sRGB 输出。D3D12 可为 fully-typed
  // backbuffer 建立同族 sRGB RTV，让 output-merger 在线性域做固定功能混合；
  // 若该快速路径不可用，再回退到复制目标并在 shader 中完成线性合成。
  float targetNeedsLinearComposite = 0.0f;
};

// Vertex 字段复用：
// mode=0 抗锯齿线段：u=半宽(px)，v=到中心线的有符号距离(px)
// mode=2 抗锯齿圆点：u/v=局部像素偏移，w 暂存半径(px) 于 alpha 通道之外 —
//        半径放在 u/v 的尺度中：局部范围 [-(r+feather), +(r+feather)]
//        并在 v 的同级用 w 字段存半径。
// mode=6 实心三角形：路线信息卡的小尖角，与卡片使用同一可配置颜色。
struct Vertex {
  float x = 0.0f;
  float y = 0.0f;
  // GPU 输入使用 R8G8B8A8_UNORM；颜色无需为每个顶点保留四个 float。
  std::uint32_t color = 0xffffffffu;
  float u = 0.0f;
  float v = 0.0f;
  float w = 0.0f;
  float radius = 0.0f;
  float mode = 0.0f;
  // 通用批处理器可为明确需要的屏幕 UI 图元保留像素尺寸：anchor 随调用方
  // 提供的变换移动，而顶点相对 anchor 的偏移保持不变。世界地图调用链
  // 禁止启用该模式；它必须直接提交当前原生快照的最终屏幕坐标。
  float anchorX = 0.0f;
  float anchorY = 0.0f;
  float fixedStroke = 0.0f;
};

// 保留稳定 3.1.x 的保守解析覆盖范围。额外范围本身不会增粗实线；像素
// shader 仍按 fwidth 计算实际覆盖，但旋转、缩放和亚像素移动时不会在
// 四边形边界提前截掉抗锯齿尾部。
constexpr float kEdgeFeatherPixels = 1.25f;

// 进程内单调的批次身份计数器：批次对象释放后地址可能被新批次复用，按裸地址缓存上传状态会
// 把新批次误判成旧批次（ABA），跳过本该执行的顶点复制。每个批次构造时领取全局唯一身份。
// Process-wide monotonic batch identity counter: a released batch's address can be reused by a new batch, and
// caching upload state by raw address would mistake the new batch for the old one (ABA) and skip a vertex copy
// that should have run. Every batch takes a globally unique identity at construction.
inline std::uint64_t NextBatchIdentity() {
  static std::atomic<std::uint64_t> counter{0};
  return 1 + counter.fetch_add(1, std::memory_order_relaxed);
}

// Batch：把所有屏幕图元合并到一个动态顶点数组，避免逐线段 API 调用。
class Batch {
 public:
  static constexpr std::size_t kMaximumSparseRegions = 8;

  explicit Batch(std::size_t maximumVertices = 200000)
      : maximumVertices_(maximumVertices) {
    vertices_.reserve(maximumVertices);
    primitiveBounds_.reserve(std::min<std::size_t>(
        maximumVertices / 3u, static_cast<std::size_t>(16384)));
  }

  void Clear() {
    vertices_.clear();
    primitiveBounds_.clear();
    boundsValid_ = false;
    sparseRegionRevision_ = 0;
    sparseRegionCount_ = 0;
    ++revision_;
    if (revision_ == 0) ++revision_;
  }
  const std::vector<Vertex>& Vertices() const { return vertices_; }
  std::size_t MaximumVertices() const { return maximumVertices_; }
  std::uint64_t Revision() const { return revision_; }
  // 进程内唯一的批次身份：上传缓存按它区分不同批次，地址复用不会误判。
  // Process-wide unique batch identity: the upload cache distinguishes batches by it, so address reuse cannot
  // misfire.
  std::uint64_t Identity() const { return identity_; }
  static std::uint32_t PackColorValue(const Color& color) {
    return PackColor(color);
  }

  // ResolvePixelClip：批次在构建时维护逻辑坐标边界。每帧只变换四个角，
  // 不重新遍历全部顶点，即可限制私有层清空、目标复制和合成像素范围。
  bool ResolvePixelClip(
      int width, int height, const ScreenAffineTransform& transform,
      D3D12_RECT* clip) const {
    if (!clip || !boundsValid_ || width <= 0 || height <= 0) return false;
    const auto transformPoint = [&](float x, float y) {
      if (!transform.enabled) return std::pair{x, y};
      return std::pair{
          transform.m00 * x + transform.m01 * y + transform.tx,
          transform.m10 * x + transform.m11 * y + transform.ty};
    };
    const std::array<std::pair<float, float>, 4> points{{
        transformPoint(minimumX_, minimumY_),
        transformPoint(maximumX_, minimumY_),
        transformPoint(maximumX_, maximumY_),
        transformPoint(minimumX_, maximumY_)}};
    float minimumX = points[0].first;
    float minimumY = points[0].second;
    float maximumX = minimumX;
    float maximumY = minimumY;
    for (const auto& point : points) {
      if (!std::isfinite(point.first) || !std::isfinite(point.second))
        return false;
      minimumX = std::min(minimumX, point.first);
      minimumY = std::min(minimumY, point.second);
      maximumX = std::max(maximumX, point.first);
      maximumY = std::max(maximumY, point.second);
    }
    constexpr float kCompositeGuardPixels = 1.0f;
    // 先在浮点域钳制到目标整型范围再转换：超大但有限的坐标直接 static_cast<LONG> 是越界浮点转整数，
    // 属于未定义行为，钳制必须发生在转换之前。
    // Clamp in the floating domain to the target integer range before converting: casting a huge but finite
    // coordinate straight to LONG is an out-of-range float-to-int conversion, which is undefined behavior —
    // the clamp must happen before the cast.
    const auto toPixel = [](float value, int limit) {
      return static_cast<LONG>(std::clamp(value, 0.0f, static_cast<float>(limit)));
    };
    clip->left = toPixel(std::floor(minimumX - kCompositeGuardPixels), width);
    clip->top = toPixel(std::floor(minimumY - kCompositeGuardPixels), height);
    clip->right = toPixel(std::ceil(maximumX + kCompositeGuardPixels), width);
    clip->bottom = toPixel(std::ceil(maximumY + kCompositeGuardPixels), height);
    return clip->left < clip->right && clip->top < clip->bottom;
  }

  // ResolvePixelRegions：批次重建后只遍历一次图元边界，把覆盖范围压缩成
  // 最多八个互不重叠的区域。后续 Present 仅变换这些小区域，避免跨屏路线
  // 的单一联合包围盒迫使 SDR/HDR 每帧合成大片透明像素。
  bool ResolvePixelRegions(
      int width, int height, const ScreenAffineTransform& transform,
      D3D12_RECT* regions, std::size_t capacity,
      std::size_t* regionCount) const {
    if (regionCount) *regionCount = 0;
    if (!regions || !regionCount || capacity == 0 ||
        !boundsValid_ || width <= 0 || height <= 0)
      return false;
    if (sparseRegionRevision_ != revision_ || sparseRegionWidth_ != width ||
        sparseRegionHeight_ != height)
      BuildSparseRegions(width, height);
    if (sparseRegionCount_ == 0) return false;

    std::array<D3D12_RECT, kMaximumSparseRegions> transformed{};
    std::size_t transformedCount = 0;
    for (std::size_t index = 0; index < sparseRegionCount_; ++index) {
      D3D12_RECT clip{};
      if (!TransformPixelRegion(
              sparseRegions_[index], width, height, transform, &clip))
        continue;
      IncludeResolvedRegion(&transformed, &transformedCount, clip);
    }
    if (transformedCount == 0) return false;
    while (transformedCount > capacity) {
      MergeClosestRegions(&transformed, &transformedCount);
    }
    for (std::size_t index = 0; index < transformedCount; ++index)
      regions[index] = transformed[index];
    *regionCount = transformedCount;
    return true;
  }

  // AddLine：roundCaps=true 胶囊（导航）；false 平端（旅行历史），避免转弯圆点。
  bool AddLine(float startX, float startY, float endX, float endY,
               float width, const Color& color, bool roundCaps = true) {
    if (!std::isfinite(startX) || !std::isfinite(startY) ||
        !std::isfinite(endX) || !std::isfinite(endY) ||
        !std::isfinite(width) || width <= 0.0f ||
        vertices_.size() + 6 > maximumVertices_)
      return false;
    const float deltaX = endX - startX;
    const float deltaY = endY - startY;
    const float length = std::hypot(deltaX, deltaY);
    // 派生量同样验证有限：端点差可能溢出成 Inf，hypot 与下面的倒数随之产生 Inf/NaN 顶点。
    // Derived values are validated finite too: the endpoint delta can overflow to Inf, and hypot plus the
    // reciprocal below would then produce Inf/NaN vertices.
    if (!std::isfinite(length) || length <= 0.0001f) return false;
    const float halfWidth = width * 0.5f;
    const float extent = halfWidth + kEdgeFeatherPixels;
    const float invLength = 1.0f / length;
    const float dirX = deltaX * invLength;
    const float dirY = deltaY * invLength;
    const float sideX = -dirY * extent;
    const float sideY = dirX * extent;
    const float alongPad = roundCaps ? extent : 0.0f;
    const float capX = dirX * alongPad;
    const float capY = dirY * alongPad;
    const float x0 = startX - capX;
    const float y0 = startY - capY;
    const float x1 = endX + capX;
    const float y1 = endY + capY;
    const float mode = roundCaps ? 0.0f : 3.0f;
    const std::uint32_t packed = PackColor(color);
    const Vertex first = MakeLine(
        x0 + sideX, y0 + sideY, -alongPad, extent, length, halfWidth, packed,
        mode);
    const Vertex second = MakeLine(
        x1 + sideX, y1 + sideY, length + alongPad, extent, length, halfWidth,
        packed, mode);
    const Vertex third = MakeLine(
        x1 - sideX, y1 - sideY, length + alongPad, -extent, length, halfWidth,
        packed, mode);
    const Vertex fourth = MakeLine(
        x0 - sideX, y0 - sideY, -alongPad, -extent, length, halfWidth, packed,
        mode);
    return AppendQuad(first, second, third, fourth);
  }

  // AddAnchoredRoundedRectangle：屏幕 UI 卡片随一个地图锚点移动，但自身
  // 宽高、圆角和与锚点的像素偏移都不继承地图 zoom。与 fixedGeometry
  // 以矩形中心为 anchor 不同，这里由调用方显式提供路线/地点锚点。
  bool AddAnchoredRoundedRectangle(
      float left, float top, float right, float bottom,
      float anchorX, float anchorY, const Color& color) {
    if (!std::isfinite(left) || !std::isfinite(top) ||
        !std::isfinite(right) || !std::isfinite(bottom) ||
        !std::isfinite(anchorX) || !std::isfinite(anchorY) ||
        right <= left || bottom <= top ||
        vertices_.size() + 6 > maximumVertices_)
      return false;
    const float centerX = (left + right) * 0.5f;
    const float centerY = (top + bottom) * 0.5f;
    const float halfWidth = (right - left) * 0.5f;
    const float halfHeight = (bottom - top) * 0.5f;
    const float extentX = halfWidth + kEdgeFeatherPixels;
    const float extentY = halfHeight + kEdgeFeatherPixels;
    const std::uint32_t packed = PackColor(color);
    const auto make = [&](float x, float y, float localX, float localY) {
      return Vertex{x, y, packed, localX, localY,
                    halfWidth, halfHeight, 5.0f, anchorX, anchorY, 1.0f};
    };
    const Vertex first = make(
        centerX - extentX, centerY - extentY, -extentX, -extentY);
    const Vertex second = make(
        centerX + extentX, centerY - extentY, extentX, -extentY);
    const Vertex third = make(
        centerX + extentX, centerY + extentY, extentX, extentY);
    const Vertex fourth = make(
        centerX - extentX, centerY + extentY, -extentX, extentY);
    return AppendQuad(first, second, third, fourth);
  }

  // AddJoinedLineQuad：提交连续折线的一段共享边四边形。相邻段复用同一
  // 对端，不叠加圆点；uv.y 保留到中心线的距离以维持解析软边。
  bool AddJoinedLineQuad(
      float startLeftX, float startLeftY, float endLeftX, float endLeftY,
      float endRightX, float endRightY, float startRightX, float startRightY,
      float halfWidth, float extent, const Color& color,
      bool fixedStroke = false) {
    return AddJoinedLineQuad(
        startLeftX, startLeftY, endLeftX, endLeftY, endRightX, endRightY,
        startRightX, startRightY, halfWidth, extent, PackColor(color),
        fixedStroke);
  }

  bool AddJoinedLineQuad(
      float startLeftX, float startLeftY, float endLeftX, float endLeftY,
      float endRightX, float endRightY, float startRightX, float startRightY,
      float halfWidth, float extent, std::uint32_t packed,
      bool fixedStroke = false) {
    if (!std::isfinite(startLeftX) || !std::isfinite(startLeftY) ||
        !std::isfinite(endLeftX) || !std::isfinite(endLeftY) ||
        !std::isfinite(endRightX) || !std::isfinite(endRightY) ||
        !std::isfinite(startRightX) || !std::isfinite(startRightY) ||
        !std::isfinite(halfWidth) || !std::isfinite(extent) ||
        halfWidth <= 0.0f || extent < halfWidth ||
        vertices_.size() + 6 > maximumVertices_)
      return false;
    const float startCenterX = (startLeftX + startRightX) * 0.5f;
    const float startCenterY = (startLeftY + startRightY) * 0.5f;
    const float endCenterX = (endLeftX + endRightX) * 0.5f;
    const float endCenterY = (endLeftY + endRightY) * 0.5f;
    const Vertex first = MakeLine(
        startLeftX, startLeftY, 0.0f, extent, 0.0f, halfWidth, packed, 4.0f,
        startCenterX, startCenterY, fixedStroke);
    const Vertex second = MakeLine(
        endLeftX, endLeftY, 0.0f, extent, 0.0f, halfWidth, packed, 4.0f,
        endCenterX, endCenterY, fixedStroke);
    const Vertex third = MakeLine(
        endRightX, endRightY, 0.0f, -extent, 0.0f, halfWidth, packed, 4.0f,
        endCenterX, endCenterY, fixedStroke);
    const Vertex fourth = MakeLine(
        startRightX, startRightY, 0.0f, -extent, 0.0f, halfWidth, packed,
        4.0f, startCenterX, startCenterY, fixedStroke);
    return AppendQuad(first, second, third, fourth);
  }

  // AddAnchoredTriangle：三角形作为一个固定像素 UI 图元随地图锚点移动。
  // 三个顶点共享 anchor，因此 zoom/rotation 只改变 anchor 的屏幕位置，
  // 三角形自身的像素形状与相对路线锚点偏移保持不变。
  bool AddAnchoredTriangle(
      float firstX, float firstY, float secondX, float secondY,
      float thirdX, float thirdY, float anchorX, float anchorY,
      const Color& color) {
    if (!std::isfinite(firstX) || !std::isfinite(firstY) ||
        !std::isfinite(secondX) || !std::isfinite(secondY) ||
        !std::isfinite(thirdX) || !std::isfinite(thirdY) ||
        !std::isfinite(anchorX) || !std::isfinite(anchorY) ||
        vertices_.size() + 3 > maximumVertices_)
      return false;
    const std::uint32_t packed = PackColor(color);
    return AppendTriangle(
        Vertex{firstX, firstY, packed, 1.0f, 0.0f, 0.0f, 0.0f, 6.0f,
               anchorX, anchorY, 1.0f},
        Vertex{secondX, secondY, packed, 0.0f, 1.0f, 0.0f, 0.0f, 6.0f,
               anchorX, anchorY, 1.0f},
        Vertex{thirdX, thirdY, packed, 0.0f, 0.0f, 0.0f, 0.0f, 6.0f,
               anchorX, anchorY, 1.0f});
  }

  // AddJoinedBevel：拐角外侧本身就是一个三角形，直接提交三个顶点。
  // 不再附带零面积的第二个三角形，减少动态顶点上传。
  bool AddJoinedBevel(
      float previousOuterX, float previousOuterY,
      float nextOuterX, float nextOuterY, float centerX, float centerY,
      float signedOuterDistance, float halfWidth, const Color& color,
      bool fixedStroke = false) {
    return AddJoinedBevel(
        previousOuterX, previousOuterY, nextOuterX, nextOuterY, centerX,
        centerY, signedOuterDistance, halfWidth, PackColor(color), fixedStroke);
  }

  bool AddJoinedBevel(
      float previousOuterX, float previousOuterY,
      float nextOuterX, float nextOuterY, float centerX, float centerY,
      float signedOuterDistance, float halfWidth, std::uint32_t packed,
      bool fixedStroke = false) {
    if (!std::isfinite(previousOuterX) ||
        !std::isfinite(previousOuterY) ||
        !std::isfinite(nextOuterX) || !std::isfinite(nextOuterY) ||
        !std::isfinite(centerX) || !std::isfinite(centerY) ||
        !std::isfinite(signedOuterDistance) ||
        !std::isfinite(halfWidth) || halfWidth <= 0.0f ||
        vertices_.size() + 3 > maximumVertices_)
      return false;
    const Vertex previous = MakeLine(
        previousOuterX, previousOuterY, 0.0f, signedOuterDistance,
        0.0f, halfWidth, packed, 4.0f, centerX, centerY, fixedStroke);
    const Vertex next = MakeLine(
        nextOuterX, nextOuterY, 0.0f, signedOuterDistance,
        0.0f, halfWidth, packed, 4.0f, centerX, centerY, fixedStroke);
    const Vertex center = MakeLine(
        centerX, centerY, 0.0f, 0.0f, 0.0f, halfWidth, packed, 4.0f,
        centerX, centerY, fixedStroke);
    return AppendTriangle(previous, next, center);
  }

  // AddCircle：用带 feather 的包围四边形做径向 smoothstep，比硬边多边形更圆。
  bool AddCircle(float centerX, float centerY, float radius,
                 const Color& color, bool fixedStroke = false) {
    return AddCircle(
        centerX, centerY, radius, PackColor(color), fixedStroke);
  }

  bool AddCircle(float centerX, float centerY, float radius,
                 std::uint32_t packed, bool fixedStroke = false) {
    if (!std::isfinite(centerX) || !std::isfinite(centerY) ||
        !std::isfinite(radius) || radius <= 0.0f ||
        vertices_.size() + 6 > maximumVertices_)
      return false;
    const float extent = radius + kEdgeFeatherPixels;
    const Vertex first = MakeCircle(
        centerX - extent, centerY - extent, -extent, -extent, radius, packed,
        centerX, centerY, fixedStroke);
    const Vertex second = MakeCircle(
        centerX + extent, centerY - extent, extent, -extent, radius, packed,
        centerX, centerY, fixedStroke);
    const Vertex third = MakeCircle(
        centerX + extent, centerY + extent, extent, extent, radius, packed,
        centerX, centerY, fixedStroke);
    const Vertex fourth = MakeCircle(
        centerX - extent, centerY + extent, -extent, extent, radius, packed,
        centerX, centerY, fixedStroke);
    return AppendQuad(first, second, third, fourth);
  }

  // AddRoundedRectangle：路线信息卡使用解析圆角矩形；一个卡片固定六顶点，
  // 与路线批次一起提交，不创建 Direct2D PathGeometry。
  bool AddRoundedRectangle(float left, float top, float right, float bottom,
                           const Color& color, bool fixedGeometry = false) {
    if (!std::isfinite(left) || !std::isfinite(top) ||
        !std::isfinite(right) || !std::isfinite(bottom) ||
        right <= left || bottom <= top ||
        vertices_.size() + 6 > maximumVertices_)
      return false;
    const float centerX = (left + right) * 0.5f;
    const float centerY = (top + bottom) * 0.5f;
    const float halfWidth = (right - left) * 0.5f;
    const float halfHeight = (bottom - top) * 0.5f;
    const float extentX = halfWidth + kEdgeFeatherPixels;
    const float extentY = halfHeight + kEdgeFeatherPixels;
    const std::uint32_t packed = PackColor(color);
    const auto make = [&](float x, float y, float localX, float localY) {
      const float anchorX = fixedGeometry ? centerX : x;
      const float anchorY = fixedGeometry ? centerY : y;
      return Vertex{x, y, packed, localX, localY,
                    halfWidth, halfHeight, 5.0f, anchorX, anchorY,
                    fixedGeometry ? 1.0f : 0.0f};
    };
    const Vertex first = make(
        centerX - extentX, centerY - extentY, -extentX, -extentY);
    const Vertex second = make(
        centerX + extentX, centerY - extentY, extentX, -extentY);
    const Vertex third = make(
        centerX + extentX, centerY + extentY, extentX, extentY);
    const Vertex fourth = make(
        centerX - extentX, centerY + extentY, -extentX, extentY);
    return AppendQuad(first, second, third, fourth);
  }

  // AddTriangle：提交一个实心三角形。路线信息卡用它绘制贴合路线的短尖角，
  // 不再使用长连接线和箭头头部。
  bool AddTriangle(float firstX, float firstY,
                   float secondX, float secondY,
                   float thirdX, float thirdY,
                   const Color& color) {
    if (!std::isfinite(firstX) || !std::isfinite(firstY) ||
        !std::isfinite(secondX) || !std::isfinite(secondY) ||
        !std::isfinite(thirdX) || !std::isfinite(thirdY) ||
        vertices_.size() + 3 > maximumVertices_)
      return false;
    const std::uint32_t packed = PackColor(color);
    return AppendTriangle(
        Vertex{firstX, firstY, packed, 1.0f, 0.0f, 0.0f, 0.0f, 6.0f,
               firstX, firstY, 0.0f},
        Vertex{secondX, secondY, packed, 0.0f, 1.0f, 0.0f, 0.0f, 6.0f,
               secondX, secondY, 0.0f},
        Vertex{thirdX, thirdY, packed, 0.0f, 0.0f, 0.0f, 0.0f, 6.0f,
               thirdX, thirdY, 0.0f});
  }

 private:
  // 顶点提交前的有限性检查：派生计算（端点差、hypot、倒数、半角等）可能溢出产生 Inf/NaN，
  // 脏顶点会污染包围盒与稀疏区域统计，因此所有 Add 方法共用的这两个入口统一把关。
  // Finiteness check before submitting vertices: derived computations (endpoint deltas, hypot, reciprocals,
  // half-angles) can overflow into Inf/NaN, and dirty vertices would poison the bounds and sparse-region
  // statistics, so the two chokepoints shared by every Add method guard them uniformly.
  static bool FiniteVertex(const Vertex& vertex) {
    return std::isfinite(vertex.x) && std::isfinite(vertex.y) &&
        std::isfinite(vertex.u) && std::isfinite(vertex.v) && std::isfinite(vertex.w) &&
        std::isfinite(vertex.radius) && std::isfinite(vertex.mode) &&
        std::isfinite(vertex.anchorX) && std::isfinite(vertex.anchorY) &&
        std::isfinite(vertex.fixedStroke);
  }

  bool AppendTriangle(const Vertex& first, const Vertex& second,
                      const Vertex& third) {
    if (!FiniteVertex(first) || !FiniteVertex(second) || !FiniteVertex(third))
      return false;
    const std::size_t begin = vertices_.size();
    vertices_.resize(begin + 3);
    vertices_[begin] = first;
    vertices_[begin + 1] = second;
    vertices_[begin + 2] = third;
    IncludeInBounds(first);
    IncludeInBounds(second);
    IncludeInBounds(third);
    IncludePrimitiveBounds(first, second, third, nullptr);
    AdvanceRevision();
    return true;
  }

  bool AppendQuad(const Vertex& first, const Vertex& second,
                  const Vertex& third, const Vertex& fourth) {
    if (!FiniteVertex(first) || !FiniteVertex(second) ||
        !FiniteVertex(third) || !FiniteVertex(fourth))
      return false;
    const std::size_t begin = vertices_.size();
    vertices_.resize(begin + 6);
    vertices_[begin] = first;
    vertices_[begin + 1] = second;
    vertices_[begin + 2] = third;
    vertices_[begin + 3] = first;
    vertices_[begin + 4] = third;
    vertices_[begin + 5] = fourth;
    IncludeInBounds(first);
    IncludeInBounds(second);
    IncludeInBounds(third);
    IncludeInBounds(fourth);
    IncludePrimitiveBounds(first, second, third, &fourth);
    AdvanceRevision();
    return true;
  }

  void IncludeInBounds(const Vertex& vertex) {
    if (!boundsValid_) {
      minimumX_ = maximumX_ = vertex.x;
      minimumY_ = maximumY_ = vertex.y;
      boundsValid_ = true;
      return;
    }
    minimumX_ = std::min(minimumX_, vertex.x);
    minimumY_ = std::min(minimumY_, vertex.y);
    maximumX_ = std::max(maximumX_, vertex.x);
    maximumY_ = std::max(maximumY_, vertex.y);
  }

  struct PrimitiveBounds {
    float left = 0.0f;
    float top = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;
  };

  void IncludePrimitiveBounds(
      const Vertex& first, const Vertex& second, const Vertex& third,
      const Vertex* fourth) {
    PrimitiveBounds bounds{
        std::min({first.x, second.x, third.x}),
        std::min({first.y, second.y, third.y}),
        std::max({first.x, second.x, third.x}),
        std::max({first.y, second.y, third.y})};
    if (fourth) {
      bounds.left = std::min(bounds.left, fourth->x);
      bounds.top = std::min(bounds.top, fourth->y);
      bounds.right = std::max(bounds.right, fourth->x);
      bounds.bottom = std::max(bounds.bottom, fourth->y);
    }
    primitiveBounds_.push_back(bounds);
    sparseRegionRevision_ = 0;
  }

  static LONG RegionArea(const D3D12_RECT& region) {
    const LONG width = std::max<LONG>(0, region.right - region.left);
    const LONG height = std::max<LONG>(0, region.bottom - region.top);
    if (width == 0 || height == 0) return 0;
    const long long area = static_cast<long long>(width) * height;
    return static_cast<LONG>(std::min<long long>(
        area, std::numeric_limits<LONG>::max()));
  }

  static D3D12_RECT UnionRegion(
      const D3D12_RECT& left, const D3D12_RECT& right) {
    return {
        std::min(left.left, right.left), std::min(left.top, right.top),
        std::max(left.right, right.right),
        std::max(left.bottom, right.bottom)};
  }

  static bool RegionsOverlap(
      const D3D12_RECT& left, const D3D12_RECT& right) {
    return left.left < right.right && right.left < left.right &&
        left.top < right.bottom && right.top < left.bottom;
  }

  static void MergeClosestRegions(
      std::array<D3D12_RECT, kMaximumSparseRegions>* regions,
      std::size_t* count) {
    if (!regions || !count || *count < 2) return;
    std::size_t bestLeft = 0;
    std::size_t bestRight = 1;
    long long bestInflation = std::numeric_limits<long long>::max();
    for (std::size_t left = 0; left < *count; ++left) {
      for (std::size_t right = left + 1; right < *count; ++right) {
        const D3D12_RECT combined = UnionRegion(
            (*regions)[left], (*regions)[right]);
        const long long inflation = static_cast<long long>(RegionArea(combined)) -
            RegionArea((*regions)[left]) - RegionArea((*regions)[right]);
        if (inflation < bestInflation) {
          bestInflation = inflation;
          bestLeft = left;
          bestRight = right;
        }
      }
    }
    (*regions)[bestLeft] = UnionRegion(
        (*regions)[bestLeft], (*regions)[bestRight]);
    (*regions)[bestRight] = (*regions)[*count - 1u];
    --*count;
  }

  static void IncludeResolvedRegion(
      std::array<D3D12_RECT, kMaximumSparseRegions>* regions,
      std::size_t* count, D3D12_RECT region) {
    if (!regions || !count || region.left >= region.right ||
        region.top >= region.bottom)
      return;
    for (std::size_t index = 0; index < *count;) {
      if (!RegionsOverlap(region, (*regions)[index])) {
        ++index;
        continue;
      }
      region = UnionRegion(region, (*regions)[index]);
      (*regions)[index] = (*regions)[*count - 1u];
      --*count;
      index = 0;
    }
    if (*count < regions->size()) {
      (*regions)[(*count)++] = region;
      return;
    }
    std::size_t closest = 0;
    long long bestInflation = std::numeric_limits<long long>::max();
    for (std::size_t index = 0; index < *count; ++index) {
      const D3D12_RECT combined = UnionRegion(region, (*regions)[index]);
      const long long inflation = static_cast<long long>(RegionArea(combined)) -
          RegionArea((*regions)[index]);
      if (inflation < bestInflation) {
        bestInflation = inflation;
        closest = index;
      }
    }
    (*regions)[closest] = UnionRegion((*regions)[closest], region);
  }

  static bool TransformPixelRegion(
      const D3D12_RECT& source, int width, int height,
      const ScreenAffineTransform& transform, D3D12_RECT* destination) {
    if (!destination || source.left >= source.right || source.top >= source.bottom)
      return false;
    const auto transformPoint = [&](float x, float y) {
      if (!transform.enabled) return std::pair{x, y};
      return std::pair{
          transform.m00 * x + transform.m01 * y + transform.tx,
          transform.m10 * x + transform.m11 * y + transform.ty};
    };
    const std::array<std::pair<float, float>, 4> points{{
        transformPoint(static_cast<float>(source.left),
                       static_cast<float>(source.top)),
        transformPoint(static_cast<float>(source.right),
                       static_cast<float>(source.top)),
        transformPoint(static_cast<float>(source.right),
                       static_cast<float>(source.bottom)),
        transformPoint(static_cast<float>(source.left),
                       static_cast<float>(source.bottom))}};
    float left = points[0].first;
    float top = points[0].second;
    float right = left;
    float bottom = top;
    for (const auto& point : points) {
      if (!std::isfinite(point.first) || !std::isfinite(point.second))
        return false;
      left = std::min(left, point.first);
      top = std::min(top, point.second);
      right = std::max(right, point.first);
      bottom = std::max(bottom, point.second);
    }
    constexpr float kGuard = 1.0f;
    // 与 ResolvePixelClip 同款：先在浮点域钳制再转换，避免越界浮点转整数。
    // Same as ResolvePixelClip: clamp in the floating domain before converting, avoiding out-of-range
    // float-to-int conversions.
    const auto toPixel = [](float value, int limit) {
      return static_cast<LONG>(std::clamp(value, 0.0f, static_cast<float>(limit)));
    };
    destination->left = toPixel(std::floor(left - kGuard), width);
    destination->top = toPixel(std::floor(top - kGuard), height);
    destination->right = toPixel(std::ceil(right + kGuard), width);
    destination->bottom = toPixel(std::ceil(bottom + kGuard), height);
    return destination->left < destination->right &&
        destination->top < destination->bottom;
  }

  void BuildSparseRegions(int width, int height) const {
    sparseRegionRevision_ = revision_;
    sparseRegionWidth_ = width;
    sparseRegionHeight_ = height;
    sparseRegionCount_ = 0;
    if (primitiveBounds_.empty() || width <= 0 || height <= 0) return;

    constexpr int kColumns = 16;
    constexpr int kRows = 9;
    std::array<std::uint8_t, kColumns * kRows> occupied{};
    for (const PrimitiveBounds& primitive : primitiveBounds_) {
      const float left = std::clamp(primitive.left, 0.0f,
                                    static_cast<float>(width));
      const float top = std::clamp(primitive.top, 0.0f,
                                   static_cast<float>(height));
      const float right = std::clamp(primitive.right, 0.0f,
                                     static_cast<float>(width));
      const float bottom = std::clamp(primitive.bottom, 0.0f,
                                      static_cast<float>(height));
      if (left >= right || top >= bottom) continue;
      const int firstColumn = std::clamp(
          static_cast<int>(std::floor(left * kColumns / width)),
          0, kColumns - 1);
      const int lastColumn = std::clamp(
          static_cast<int>(std::floor(
              std::nextafter(right, left) * kColumns / width)),
          0, kColumns - 1);
      const int firstRow = std::clamp(
          static_cast<int>(std::floor(top * kRows / height)), 0, kRows - 1);
      const int lastRow = std::clamp(
          static_cast<int>(std::floor(
              std::nextafter(bottom, top) * kRows / height)),
          0, kRows - 1);
      for (int row = firstRow; row <= lastRow; ++row)
        for (int column = firstColumn; column <= lastColumn; ++column)
          occupied[static_cast<std::size_t>(row * kColumns + column)] = 1;
    }

    std::vector<D3D12_RECT> tileRegions;
    tileRegions.reserve(kColumns * kRows);
    for (int row = 0; row < kRows; ++row) {
      for (int column = 0; column < kColumns;) {
        if (occupied[static_cast<std::size_t>(row * kColumns + column)] == 0) {
          ++column;
          continue;
        }
        const int firstColumn = column;
        while (column < kColumns &&
               occupied[static_cast<std::size_t>(row * kColumns + column)] != 0)
          ++column;
        const D3D12_RECT run{
            static_cast<LONG>((static_cast<long long>(firstColumn) * width) /
                              kColumns),
            static_cast<LONG>((static_cast<long long>(row) * height) / kRows),
            static_cast<LONG>((static_cast<long long>(column) * width +
                               kColumns - 1) / kColumns),
            static_cast<LONG>((static_cast<long long>(row + 1) * height +
                               kRows - 1) / kRows)};
        if (!tileRegions.empty()) {
          D3D12_RECT& previous = tileRegions.back();
          if (previous.left == run.left && previous.right == run.right &&
              previous.bottom == run.top) {
            previous.bottom = run.bottom;
            continue;
          }
        }
        tileRegions.push_back(run);
      }
    }
    while (tileRegions.size() > kMaximumSparseRegions) {
      std::size_t bestLeft = 0;
      std::size_t bestRight = 1;
      long long bestInflation = std::numeric_limits<long long>::max();
      for (std::size_t left = 0; left < tileRegions.size(); ++left) {
        for (std::size_t right = left + 1; right < tileRegions.size(); ++right) {
          const D3D12_RECT combined = UnionRegion(
              tileRegions[left], tileRegions[right]);
          const long long inflation =
              static_cast<long long>(RegionArea(combined)) -
              RegionArea(tileRegions[left]) - RegionArea(tileRegions[right]);
          if (inflation < bestInflation) {
            bestInflation = inflation;
            bestLeft = left;
            bestRight = right;
          }
        }
      }
      tileRegions[bestLeft] = UnionRegion(
          tileRegions[bestLeft], tileRegions[bestRight]);
      tileRegions[bestRight] = tileRegions.back();
      tileRegions.pop_back();
      bool overlapMerged = true;
      while (overlapMerged) {
        overlapMerged = false;
        for (std::size_t left = 0; left < tileRegions.size() &&
             !overlapMerged; ++left) {
          for (std::size_t right = left + 1; right < tileRegions.size();
               ++right) {
            if (!RegionsOverlap(tileRegions[left], tileRegions[right]))
              continue;
            tileRegions[left] = UnionRegion(
                tileRegions[left], tileRegions[right]);
            tileRegions[right] = tileRegions.back();
            tileRegions.pop_back();
            overlapMerged = true;
            break;
          }
        }
      }
    }

    for (const D3D12_RECT& tileRegion : tileRegions) {
      float left = std::numeric_limits<float>::max();
      float top = std::numeric_limits<float>::max();
      float right = std::numeric_limits<float>::lowest();
      float bottom = std::numeric_limits<float>::lowest();
      bool valid = false;
      for (const PrimitiveBounds& primitive : primitiveBounds_) {
        const float clippedLeft = std::max(
            primitive.left, static_cast<float>(tileRegion.left));
        const float clippedTop = std::max(
            primitive.top, static_cast<float>(tileRegion.top));
        const float clippedRight = std::min(
            primitive.right, static_cast<float>(tileRegion.right));
        const float clippedBottom = std::min(
            primitive.bottom, static_cast<float>(tileRegion.bottom));
        if (clippedLeft >= clippedRight || clippedTop >= clippedBottom) continue;
        left = std::min(left, clippedLeft);
        top = std::min(top, clippedTop);
        right = std::max(right, clippedRight);
        bottom = std::max(bottom, clippedBottom);
        valid = true;
      }
      if (!valid) continue;
      D3D12_RECT region{
          std::max<LONG>(tileRegion.left,
              static_cast<LONG>(std::floor(left - 1.0f))),
          std::max<LONG>(tileRegion.top,
              static_cast<LONG>(std::floor(top - 1.0f))),
          std::min<LONG>(tileRegion.right,
              static_cast<LONG>(std::ceil(right + 1.0f))),
          std::min<LONG>(tileRegion.bottom,
              static_cast<LONG>(std::ceil(bottom + 1.0f)))};
      if (region.left < region.right && region.top < region.bottom &&
          sparseRegionCount_ < sparseRegions_.size())
        sparseRegions_[sparseRegionCount_++] = region;
    }
  }

  void AdvanceRevision() {
    ++revision_;
    if (revision_ == 0) ++revision_;
  }

  static std::uint32_t PackColor(const Color& color) {
    const auto channel = [](float value) {
      if (!std::isfinite(value)) value = 0.0f;
      return static_cast<std::uint32_t>(std::lround(
          std::clamp(value, 0.0f, 1.0f) * 255.0f));
    };
    return channel(color.red) |
        (channel(color.green) << 8u) |
        (channel(color.blue) << 16u) |
        (channel(color.alpha) << 24u);
  }

  static Vertex MakeLine(float x, float y, float along, float signedDistance,
                         float length, float radius, std::uint32_t color,
                         float mode = 0.0f, float anchorX = 0.0f,
                         float anchorY = 0.0f, bool fixedStroke = false) {
    if (!fixedStroke) {
      anchorX = x;
      anchorY = y;
    }
    return {x, y, color, along, signedDistance, length, radius, mode,
            anchorX, anchorY, fixedStroke ? 1.0f : 0.0f};
  }

  static Vertex MakeCircle(float x, float y, float localX, float localY,
                           float radius, std::uint32_t color,
                           float anchorX, float anchorY,
                           bool fixedStroke = false) {
    if (!fixedStroke) {
      anchorX = x;
      anchorY = y;
    }
    return {x, y, color, localX, localY, 0.0f, radius, 2.0f,
            anchorX, anchorY, fixedStroke ? 1.0f : 0.0f};
  }

  std::size_t maximumVertices_ = 0;
  // 构造时领取的全局唯一身份（见 NextBatchIdentity），上传缓存据此识别批次而不是按裸地址。
  // Globally unique identity taken at construction (see NextBatchIdentity); the upload cache identifies batches
  // by it rather than by raw address.
  std::uint64_t identity_ = NextBatchIdentity();
  std::vector<Vertex> vertices_;
  std::vector<PrimitiveBounds> primitiveBounds_;
  std::uint64_t revision_ = 1;
  float minimumX_ = 0.0f;
  float minimumY_ = 0.0f;
  float maximumX_ = 0.0f;
  float maximumY_ = 0.0f;
  bool boundsValid_ = false;
  mutable std::array<D3D12_RECT, kMaximumSparseRegions> sparseRegions_{};
  mutable std::size_t sparseRegionCount_ = 0;
  mutable std::uint64_t sparseRegionRevision_ = 0;
  mutable int sparseRegionWidth_ = 0;
  mutable int sparseRegionHeight_ = 0;
};

// Renderer：持有正式运行时复用的 D3D11 管线和动态顶点缓冲。
class Renderer {
 public:
  Renderer() = default;
  Renderer(const Renderer&) = delete;
  Renderer& operator=(const Renderer&) = delete;
  ~Renderer() { Reset(); }

  bool Initialize(ID3D11Device* device, std::size_t maximumVertices) {
    if (!device || maximumVertices == 0 ||
        maximumVertices > std::numeric_limits<UINT>::max() / sizeof(Vertex))
      return false;
    if (device_ == device && vertexBuffer_ &&
        maximumVertices_ >= maximumVertices)
      return true;
    Reset();
    device_ = device;
    device_->AddRef();
    maximumVertices_ = maximumVertices;
    static constexpr char shaderSource[] =
        "cbuffer C:register(b0){float2 screen;float2 pad;"
        "float4 affine0;float4 affine1;float4 colorTransform;"
        "float4 outputFlags;float4 clipCircle;}"
        "struct I{float2 p:POSITION;float4 c:COLOR;float2 uv:TEXCOORD0;"
        "float w:TEXCOORD1;float r:TEXCOORD2;float mode:TEXCOORD3;"
        "float2 anchor:TEXCOORD4;float fixedStroke:TEXCOORD5;};"
        "struct O{float4 p:SV_POSITION;float4 c:COLOR;float2 uv:TEXCOORD0;"
        "float w:TEXCOORD1;float r:TEXCOORD2;float mode:TEXCOORD3;"
        "float shapeScale:TEXCOORD4;float fixedGeometry:TEXCOORD5;};"
        "float3 SrgbToLinear(float3 c){"
        "float3 safe=max(c,float3(0.0,0.0,0.0));"
        "float3 low=safe/12.92;float3 high=pow((safe+0.055)/1.055,2.4);"
        "return lerp(high,low,step(safe,float3(0.04045,0.04045,0.04045)));}"
        "float3 Rec709To2020(float3 c){"
        "return float3(dot(c,float3(0.627404,0.329282,0.043314)),"
        "dot(c,float3(0.069097,0.919540,0.011361)),"
        "dot(c,float3(0.016392,0.088013,0.895595)));}"
        "float3 EncodePq(float3 nits){"
        "float3 n=saturate(nits/10000.0);"
        "float3 p=pow(n,0.1593017578);"
        "return pow((0.8359375+18.8515625*p)/(1.0+18.6875*p),"
        "78.84375);}"
        // HDR 目标先在线性空间插值，再在像素阶段编码到目标空间。
        // 如果在 VS 中直接插值 PQ，渐变色和软边会在非线性空间产生偏色。
        "float3 WorkingColor(float3 c){"
        "return colorTransform.x<0.5&&colorTransform.w<0.5?c:SrgbToLinear(c);}"
        "float3 EncodeOutputColor(float3 linearColor){"
        "if(colorTransform.x<0.5)return linearColor;"
        "if(colorTransform.x>1.5){"
        "float3 pq=EncodePq(Rec709To2020(linearColor)*colorTransform.y);"
        "return colorTransform.z>0.5?pq*(876.0/1023.0)+(64.0/1023.0):pq;}"
        "return linearColor*(colorTransform.y/80.0);}"
        "O VS(I i){O o;float2 transformed=float2(dot(affine0.xy,i.p)+affine0.z,"
        "dot(affine1.xy,i.p)+affine1.z);"
        "float2 transformedAnchor=float2(dot(affine0.xy,i.anchor)+affine0.z,"
        "dot(affine1.xy,i.anchor)+affine1.z);"
        "float2 p=i.fixedStroke>0.5?transformedAnchor+(i.p-i.anchor):transformed;"
        "o.p=float4(p.x/screen.x*2-1,1-p.y/screen.y*2,0,1);"
        "o.c=float4(WorkingColor(i.c.rgb),i.c.a);o.uv=i.uv;"
        "o.w=i.w;o.r=i.r;o.mode=i.mode;"
        "o.shapeScale=i.fixedStroke>0.5?1.0:max(abs(affine1.w),0.0001);"
        "o.fixedGeometry=i.fixedStroke;return o;}"
        "float Cover(float dist,float radius){"
        "float aa=max(fwidth(dist)*0.5,0.5);"
        "return 1.0-smoothstep(radius-aa,radius+aa,dist);}"
        "float4 PS(O i):SV_Target{"
        "float3 outputColor=EncodeOutputColor(i.c.rgb);"
        "float circleCover=1.0;if(clipCircle.w>0.5&&"
        "!(i.mode>4.5&&i.mode<5.5&&i.fixedGeometry>0.5)){"
        "float d=length(i.p.xy-clipCircle.xy);circleCover=1.0-smoothstep("
        "clipCircle.z-1.0,clipCircle.z+1.0,d);}"
        "if(i.mode<0.5){"
        "float outside=max(max(-i.uv.x,i.uv.x-i.w),0.0);"
        "float dist=length(float2(outside,abs(i.uv.y)))*i.shapeScale;"
        "float cover=Cover(dist,i.r*i.shapeScale);"
        "cover*=circleCover;return float4(outputColor*i.c.a*cover,i.c.a*cover);}"
        "if(i.mode>2.5&&i.mode<3.5){"
        "if(i.uv.x<0.0||i.uv.x>i.w)return float4(0,0,0,0);"
        "float coverF=Cover(abs(i.uv.y)*i.shapeScale,i.r*i.shapeScale);"
        "coverF*=circleCover;return float4(outputColor*i.c.a*coverF,i.c.a*coverF);}"
        "if(i.mode>5.5){"
        "float edge=min(i.uv.x,min(i.uv.y,1.0-i.uv.x-i.uv.y));"
        "float coverT=smoothstep(0.0,max(fwidth(edge),0.0001),edge);"
        "coverT*=circleCover;return float4(outputColor*i.c.a*coverT,i.c.a*coverT);}"
        "if(i.mode>4.5){"
        "float2 uv=i.uv*i.shapeScale;float halfW=i.w*i.shapeScale;"
        "float halfH=i.r*i.shapeScale;"
        "float corner=min(8.0*i.shapeScale,min(halfW,halfH));"
        "float2 q=abs(uv)-float2(halfW-corner,halfH-corner);"
        "float dist=length(max(q,0.0))+min(max(q.x,q.y),0.0)-corner;"
        "float aa=max(fwidth(dist)*0.5,0.5);"
        "float coverR=1.0-smoothstep(-aa,aa,dist);"
        "coverR*=circleCover;return float4(outputColor*i.c.a*coverR,i.c.a*coverR);}"
        "if(i.mode>3.5){"
        "float coverJ=Cover(abs(i.uv.y)*i.shapeScale,i.r*i.shapeScale);"
        "coverJ*=circleCover;return float4(outputColor*i.c.a*coverJ,i.c.a*coverJ);}"
        "float cover=Cover(length(i.uv)*i.shapeScale,i.r*i.shapeScale);"
        "cover*=circleCover;return float4(outputColor*i.c.a*cover,i.c.a*cover);"
        "}";
    ID3DBlob* vertexCode = nullptr;
    ID3DBlob* pixelCode = nullptr;
    ID3DBlob* errors = nullptr;
    HRESULT result = D3DCompile(
        shaderSource, sizeof(shaderSource), "CrimsonRouteBatch", nullptr,
        nullptr, "VS", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
        &vertexCode, &errors);
    if (errors) {
      errors->Release();
      errors = nullptr;
    }
    if (SUCCEEDED(result)) {
      result = D3DCompile(
          shaderSource, sizeof(shaderSource), "CrimsonRouteBatch", nullptr,
          nullptr, "PS", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
          &pixelCode, &errors);
      if (errors) {
        errors->Release();
        errors = nullptr;
      }
    }
    if (FAILED(result) || !vertexCode || !pixelCode) {
      if (vertexCode) vertexCode->Release();
      if (pixelCode) pixelCode->Release();
      Reset();
      return false;
    }
    result = device_->CreateVertexShader(
        vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(), nullptr,
        &vertexShader_);
    if (SUCCEEDED(result)) {
      result = device_->CreatePixelShader(
          pixelCode->GetBufferPointer(), pixelCode->GetBufferSize(), nullptr,
          &pixelShader_);
    }
    constexpr D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0,
         static_cast<UINT>(offsetof(Vertex, x)),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0,
         static_cast<UINT>(offsetof(Vertex, color)),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0,
         static_cast<UINT>(offsetof(Vertex, u)),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32_FLOAT, 0,
         static_cast<UINT>(offsetof(Vertex, w)),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 2, DXGI_FORMAT_R32_FLOAT, 0,
         static_cast<UINT>(offsetof(Vertex, radius)),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 3, DXGI_FORMAT_R32_FLOAT, 0,
         static_cast<UINT>(offsetof(Vertex, mode)),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 4, DXGI_FORMAT_R32G32_FLOAT, 0,
         static_cast<UINT>(offsetof(Vertex, anchorX)),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 5, DXGI_FORMAT_R32_FLOAT, 0,
         static_cast<UINT>(offsetof(Vertex, fixedStroke)),
         D3D11_INPUT_PER_VERTEX_DATA, 0}};
    if (SUCCEEDED(result)) {
      result = device_->CreateInputLayout(
          elements, static_cast<UINT>(std::size(elements)),
          vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(),
          &inputLayout_);
    }
    vertexCode->Release();
    pixelCode->Release();
    if (SUCCEEDED(result)) result = CreateStates();
    if (FAILED(result)) {
      Reset();
      return false;
    }
    return true;
  }

  bool Draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
            int width, int height, const Batch& batch, bool clearTarget,
            const ScreenAffineTransform& transform = {},
            OutputColorTransform outputColor = {}) {
    if (!context || !target || !vertexBuffer_ || width <= 0 || height <= 0 ||
        batch.Vertices().empty() ||
        batch.Vertices().size() > maximumVertices_)
      return false;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(
            vertexBuffer_, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
      return false;
    std::memcpy(mapped.pData, batch.Vertices().data(),
                batch.Vertices().size() * sizeof(Vertex));
    context->Unmap(vertexBuffer_, 0);
    if (clearTarget) {
      constexpr float clear[4]{0.0f, 0.0f, 0.0f, 0.0f};
      context->ClearRenderTargetView(target, clear);
    }
    const float blendFactor[4]{0.0f, 0.0f, 0.0f, 0.0f};
    const UINT stride = sizeof(Vertex);
    const UINT offset = 0;
    const float constants[24]{
        static_cast<float>(width), static_cast<float>(height), 0.0f, 0.0f,
        transform.enabled ? transform.m00 : 1.0f,
        transform.enabled ? transform.m01 : 0.0f,
        transform.enabled ? transform.tx : 0.0f,
        0.0f,
        transform.enabled ? transform.m10 : 0.0f,
        transform.enabled ? transform.m11 : 1.0f,
        transform.enabled ? transform.ty : 0.0f,
        transform.enabled && std::isfinite(transform.shapeScale) &&
                transform.shapeScale > 0.0001f
            ? transform.shapeScale
            : 1.0f,
        outputColor.mode, outputColor.referenceWhite, outputColor.studioRange,
        outputColor.targetIsSrgb,
        outputColor.targetNeedsLinearComposite, 0.0f, 0.0f, 0.0f,
        transform.clipCircleCenterX, transform.clipCircleCenterY,
        transform.clipCircleRadius, transform.clipCircleEnabled ? 1.0f : 0.0f};
    context->UpdateSubresource(
        constantBuffer_, 0, nullptr, constants, 0, 0);
    context->OMSetRenderTargets(1, &target, nullptr);
    context->OMSetBlendState(blendState_, blendFactor, 0xffffffffu);
    context->RSSetState(rasterizerState_);
    D3D11_VIEWPORT viewport{};
    viewport.Width = static_cast<float>(width);
    viewport.Height = static_cast<float>(height);
    viewport.MaxDepth = 1.0f;
    context->RSSetViewports(1, &viewport);
    context->IASetInputLayout(inputLayout_);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetVertexBuffers(0, 1, &vertexBuffer_, &stride, &offset);
    context->VSSetShader(vertexShader_, nullptr, 0);
    context->VSSetConstantBuffers(0, 1, &constantBuffer_);
    context->PSSetShader(pixelShader_, nullptr, 0);
    // HDR 编码在像素阶段完成；VS/PS 必须读取同一份颜色转换参数。
    context->PSSetConstantBuffers(0, 1, &constantBuffer_);
    context->Draw(static_cast<UINT>(batch.Vertices().size()), 0);
    return true;
  }

  void Reset() {
    Release(&rasterizerState_);
    Release(&blendState_);
    Release(&constantBuffer_);
    Release(&vertexBuffer_);
    Release(&inputLayout_);
    Release(&pixelShader_);
    Release(&vertexShader_);
    Release(&device_);
    maximumVertices_ = 0;
  }

 private:
  HRESULT CreateStates() {
    D3D11_BUFFER_DESC vertexDescription{};
    vertexDescription.ByteWidth =
        static_cast<UINT>(sizeof(Vertex) * maximumVertices_);
    vertexDescription.Usage = D3D11_USAGE_DYNAMIC;
    vertexDescription.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    vertexDescription.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    HRESULT result = device_->CreateBuffer(
        &vertexDescription, nullptr, &vertexBuffer_);
    D3D11_BUFFER_DESC constantDescription{};
    constantDescription.ByteWidth = 96;
    constantDescription.Usage = D3D11_USAGE_DEFAULT;
    constantDescription.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (SUCCEEDED(result))
      result = device_->CreateBuffer(
          &constantDescription, nullptr, &constantBuffer_);
    D3D11_BLEND_DESC blend{};
    blend.RenderTarget[0].BlendEnable = TRUE;
    blend.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    blend.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    blend.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    blend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    blend.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (SUCCEEDED(result))
      result = device_->CreateBlendState(&blend, &blendState_);
    D3D11_RASTERIZER_DESC rasterizer{};
    rasterizer.FillMode = D3D11_FILL_SOLID;
    rasterizer.CullMode = D3D11_CULL_NONE;
    rasterizer.DepthClipEnable = TRUE;
    rasterizer.MultisampleEnable = TRUE;
    rasterizer.AntialiasedLineEnable = FALSE;
    if (SUCCEEDED(result))
      result = device_->CreateRasterizerState(
          &rasterizer, &rasterizerState_);
    return result;
  }

  template <typename Interface>
  static void Release(Interface** value) {
    if (value && *value) {
      (*value)->Release();
      *value = nullptr;
    }
  }

  ID3D11Device* device_ = nullptr;
  ID3D11VertexShader* vertexShader_ = nullptr;
  ID3D11PixelShader* pixelShader_ = nullptr;
  ID3D11InputLayout* inputLayout_ = nullptr;
  ID3D11Buffer* vertexBuffer_ = nullptr;
  ID3D11Buffer* constantBuffer_ = nullptr;
  ID3D11BlendState* blendState_ = nullptr;
  ID3D11RasterizerState* rasterizerState_ = nullptr;
  std::size_t maximumVertices_ = 0;
};

// HdrOverlayCompositor：把私有透明层合成到真实 D3D11 Present backbuffer。
// HDR10 与普通 G22 UNORM 都先复制目标、解码并在线性域合成；scRGB 与 sRGB
// RTV 继续使用硬件支持的线性固定混合。
class HdrOverlayCompositor {
 public:
  HdrOverlayCompositor() = default;
  HdrOverlayCompositor(const HdrOverlayCompositor&) = delete;
  HdrOverlayCompositor& operator=(const HdrOverlayCompositor&) = delete;
  ~HdrOverlayCompositor() { Reset(); }

  bool Initialize(ID3D11Device* device) {
    if (!device) return false;
    if (device_ == device && vertexShader_ && pixelShader_ &&
        constantBuffer_ && blendState_ && overwriteBlendState_ &&
        rasterizerState_ && samplerState_)
      return true;
    Reset();
    device_ = device;
    device_->AddRef();
    static constexpr char shaderSource[] =
        "Texture2D overlayTexture:register(t0);"
        "Texture2D sceneTexture:register(t1);"
        "SamplerState overlaySampler:register(s0);"
        "cbuffer C:register(b0){float mode;float white;float studio;float srgb;"
        "float linearComposite;float sourceLinear;float sourceScreenAligned;"
        "float pad;"
        "float inv00;float inv01;float invTx;float transformEnabled;"
        "float inv10;float inv11;float invTy;float pad2;"
        "float2 inverseSourceSize;float2 pad3;}"
        "struct O{float4 p:SV_POSITION;float2 uv:TEXCOORD0;};"
        "O VS(uint id:SV_VertexID){O o;"
        "if(id==0){o.p=float4(-1.0,-1.0,0.0,1.0);o.uv=float2(0.0,1.0);}"
        "else if(id==1){o.p=float4(-1.0,3.0,0.0,1.0);o.uv=float2(0.0,-1.0);}"
        "else{o.p=float4(3.0,-1.0,0.0,1.0);o.uv=float2(2.0,1.0);}"
        "return o;}"
        "float3 Rec709To2020(float3 c){"
        "return float3(dot(c,float3(0.627404,0.329282,0.043314)),"
        "dot(c,float3(0.069097,0.919540,0.011361)),"
        "dot(c,float3(0.016392,0.088013,0.895595)));}"
        "float3 EncodePq(float3 nits){"
        "float3 n=saturate(nits/10000.0);"
        "float3 p=pow(n,0.1593017578);"
        "return pow((0.8359375+18.8515625*p)/(1.0+18.6875*p),"
        "78.84375);}"
        "float3 DecodePq(float3 e){float3 p=pow(saturate(e),1.0/78.84375);"
        "float3 n=max(p-0.8359375,0)/(18.8515625-18.6875*p);"
        "return pow(max(n,0),1.0/0.1593017578)*10000;}"
        "float3 SrgbToLinear(float3 c){float3 s=max(c,0);return lerp("
        "pow((s+0.055)/1.055,2.4),s/12.92,"
        "step(s,float3(0.04045,0.04045,0.04045)));}"
        "float3 LinearToSrgb(float3 c){float3 x=max(c,0);return lerp("
        "1.055*pow(x,1.0/2.4)-0.055,12.92*x,"
        "step(x,float3(0.0031308,0.0031308,0.0031308)));}"
        "float4 PS(O i):SV_Target{"
        "float2 destinationPixel=i.p.xy;"
        "float2 sourcePixel=transformEnabled>0.5?float2("
        "inv00*destinationPixel.x+inv01*destinationPixel.y+invTx,"
        "inv10*destinationPixel.x+inv11*destinationPixel.y+invTy):"
        "destinationPixel;float2 sourceUv=sourcePixel*inverseSourceSize;"
        // 几何层与目标 backbuffer 一一对应，必须按像素读取；若再用线性
        // 采样，路线的解析 AA 会被第二次过滤而显得发软。文字层仍走
        // Sample，以保留 DIB 的正常缩放/裁剪行为。
        "float4 source=(sourceScreenAligned>0.5&&transformEnabled<0.5)?"
        "overlayTexture.Load(int3(int2(destinationPixel),0)):"
        "overlayTexture.Sample(overlaySampler,sourceUv);"
        "float alpha=saturate(source.a);"
        "float3 sourceColor=alpha>0.00001?max(source.rgb,0.0)/alpha:0.0;"
        "if(sourceLinear<0.5)sourceColor=SrgbToLinear(sourceColor);"
        "if(mode>1.5){float4 scene=sourceScreenAligned>0.5?"
        "sceneTexture.Load(int3(int2(i.p.xy),0)):"
        "sceneTexture.Sample(overlaySampler,i.uv);"
        "if(alpha<=0.00001)return scene;float3 encoded=scene.rgb;"
        "if(studio>0.5)encoded=saturate((encoded-(64.0/1023.0))"
        "/(876.0/1023.0));float3 destination=DecodePq(encoded);"
        "float3 result=destination*(1-alpha)+"
        "Rec709To2020(sourceColor)*white*alpha;float3 pq=EncodePq(result);"
        "if(studio>0.5)pq=pq*(876.0/1023.0)+(64.0/1023.0);"
        "return float4(pq,scene.a);}"
        "if(linearComposite>0.5){"
        "float4 scene=sourceScreenAligned>0.5?"
        "sceneTexture.Load(int3(int2(i.p.xy),0)):"
        "sceneTexture.Sample(overlaySampler,i.uv);"
        "if(alpha<=0.00001)return scene;float3 result=SrgbToLinear(scene.rgb)"
        "*(1-alpha)+sourceColor*alpha;return float4(LinearToSrgb(result),"
        "scene.a);}if(mode>0.5)sourceColor*=white/80.0;"
        "return float4(sourceColor*alpha,alpha);}";
    ID3DBlob* vertexCode = nullptr;
    ID3DBlob* pixelCode = nullptr;
    ID3DBlob* errors = nullptr;
    HRESULT result = D3DCompile(
        shaderSource, sizeof(shaderSource), "CrimsonRouteHdrCompositor",
        nullptr, nullptr, "VS", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3,
        0, &vertexCode, &errors);
    Release(&errors);
    if (SUCCEEDED(result))
      result = D3DCompile(
          shaderSource, sizeof(shaderSource), "CrimsonRouteHdrCompositor",
          nullptr, nullptr, "PS", "ps_5_0",
          D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &pixelCode, &errors);
    Release(&errors);
    if (SUCCEEDED(result))
      result = device_->CreateVertexShader(
          vertexCode->GetBufferPointer(), vertexCode->GetBufferSize(),
          nullptr, &vertexShader_);
    if (SUCCEEDED(result))
      result = device_->CreatePixelShader(
          pixelCode->GetBufferPointer(), pixelCode->GetBufferSize(),
          nullptr, &pixelShader_);
    Release(&vertexCode);
    Release(&pixelCode);
    D3D11_BUFFER_DESC constantDescription{};
    constantDescription.ByteWidth = 80;
    constantDescription.Usage = D3D11_USAGE_DEFAULT;
    constantDescription.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (SUCCEEDED(result))
      result = device_->CreateBuffer(
          &constantDescription, nullptr, &constantBuffer_);
    D3D11_BLEND_DESC blendDescription{};
    blendDescription.RenderTarget[0].BlendEnable = TRUE;
    blendDescription.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    blendDescription.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    blendDescription.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    blendDescription.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    blendDescription.RenderTarget[0].DestBlendAlpha =
        D3D11_BLEND_INV_SRC_ALPHA;
    blendDescription.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blendDescription.RenderTarget[0].RenderTargetWriteMask =
        D3D11_COLOR_WRITE_ENABLE_ALL;
    if (SUCCEEDED(result))
      result = device_->CreateBlendState(&blendDescription, &blendState_);
    if (SUCCEEDED(result)) {
      blendDescription.RenderTarget[0].BlendEnable = FALSE;
      blendDescription.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
      blendDescription.RenderTarget[0].DestBlend = D3D11_BLEND_ZERO;
      blendDescription.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
      blendDescription.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
      result = device_->CreateBlendState(
          &blendDescription, &overwriteBlendState_);
    }
    D3D11_RASTERIZER_DESC rasterizerDescription{};
    rasterizerDescription.FillMode = D3D11_FILL_SOLID;
    rasterizerDescription.CullMode = D3D11_CULL_NONE;
    rasterizerDescription.DepthClipEnable = TRUE;
    if (SUCCEEDED(result))
      result = device_->CreateRasterizerState(
          &rasterizerDescription, &rasterizerState_);
    D3D11_RASTERIZER_DESC scissorDescription = rasterizerDescription;
    scissorDescription.ScissorEnable = TRUE;
    if (SUCCEEDED(result))
      result = device_->CreateRasterizerState(
          &scissorDescription, &scissorRasterizerState_);
    D3D11_SAMPLER_DESC samplerDescription{};
    samplerDescription.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samplerDescription.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDescription.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDescription.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDescription.ComparisonFunc = D3D11_COMPARISON_NEVER;
    samplerDescription.MinLOD = 0.0f;
    samplerDescription.MaxLOD = D3D11_FLOAT32_MAX;
    if (SUCCEEDED(result))
      result = device_->CreateSamplerState(
          &samplerDescription, &samplerState_);
    if (FAILED(result)) {
      Reset();
      return false;
    }
    return true;
  }

  bool Draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
             ID3D11ShaderResourceView* source,
             const OutputColorTransform& outputColor = {},
             bool sourceIsLinear = false,
             bool sourceScreenAligned = false,
             const ScreenAffineTransform& sourceTransform = {}) {
    return DrawInternal(
        context, target, source, nullptr, outputColor, sourceIsLinear,
        sourceScreenAligned, sourceTransform);
  }

  // DrawClipped：私有文字层通常只覆盖少量 UI 区域；限制像素着色器的
  // scissor 区域，避免每帧对整张 1080p/4K backbuffer 做全屏合成。
  bool DrawClipped(ID3D11DeviceContext* context,
                   ID3D11RenderTargetView* target,
                   ID3D11ShaderResourceView* source,
                   const D3D11_RECT& clip,
                   const OutputColorTransform& outputColor = {},
                   bool sourceIsLinear = false,
                   bool sourceScreenAligned = false,
                   const ScreenAffineTransform& sourceTransform = {}) {
    if (clip.left >= clip.right || clip.top >= clip.bottom) return false;
    return DrawInternal(
        context, target, source, &clip, outputColor, sourceIsLinear,
        sourceScreenAligned, sourceTransform);
  }

 private:
  // EnsureSceneTexture：为非线性目标保留同格式采样副本。交换链尺寸或格式
  // 变化时重建；稳态只执行 CopyResource，不创建每帧对象。
  bool EnsureSceneTexture(ID3D11Resource* targetResource) {
    if (!targetResource || !device_) return false;
    ID3D11Texture2D* targetTexture = nullptr;
    if (FAILED(targetResource->QueryInterface(
            __uuidof(ID3D11Texture2D),
            reinterpret_cast<void**>(&targetTexture))) || !targetTexture)
      return false;
    D3D11_TEXTURE2D_DESC description{};
    targetTexture->GetDesc(&description);
    Release(&targetTexture);
    if (description.Width == 0 || description.Height == 0 ||
        description.SampleDesc.Count != 1)
      return false;
    if (sceneTexture_ && sceneSrv_ &&
        sceneWidth_ == description.Width &&
        sceneHeight_ == description.Height &&
        sceneFormat_ == description.Format)
      return true;
    Release(&sceneSrv_);
    Release(&sceneTexture_);
    sceneWidth_ = 0;
    sceneHeight_ = 0;
    sceneFormat_ = DXGI_FORMAT_UNKNOWN;
    description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    description.CPUAccessFlags = 0;
    description.MiscFlags = 0;
    HRESULT result = device_->CreateTexture2D(
        &description, nullptr, &sceneTexture_);
    if (SUCCEEDED(result))
      result = device_->CreateShaderResourceView(
          sceneTexture_, nullptr, &sceneSrv_);
    if (FAILED(result) || !sceneTexture_ || !sceneSrv_) {
      Release(&sceneSrv_);
      Release(&sceneTexture_);
      return false;
    }
    sceneWidth_ = description.Width;
    sceneHeight_ = description.Height;
    sceneFormat_ = description.Format;
    return true;
  }

  bool DrawInternal(ID3D11DeviceContext* context,
                    ID3D11RenderTargetView* target,
                    ID3D11ShaderResourceView* source,
                     const D3D11_RECT* clip,
                     const OutputColorTransform& outputColor,
                     bool sourceIsLinear,
                     bool sourceScreenAligned,
                     const ScreenAffineTransform& sourceTransform) {
    if (!context || !target || !source || !vertexShader_ || !pixelShader_ ||
        !constantBuffer_ || !blendState_ || !overwriteBlendState_ ||
        !rasterizerState_ ||
        !scissorRasterizerState_ || !samplerState_)
      return false;
    const bool linearSceneComposite = outputColor.mode > 1.5f ||
        outputColor.targetNeedsLinearComposite > 0.5f;
    ID3D11Resource* targetResource = nullptr;
    target->GetResource(&targetResource);
    if (linearSceneComposite &&
        (!targetResource || !EnsureSceneTexture(targetResource))) {
      Release(&targetResource);
      return false;
    }
    if (linearSceneComposite) {
      context->OMSetRenderTargets(0, nullptr, nullptr);
      if (clip) {
        const LONG left = std::clamp<LONG>(clip->left, 0, sceneWidth_);
        const LONG top = std::clamp<LONG>(clip->top, 0, sceneHeight_);
        const LONG right = std::clamp<LONG>(clip->right, left, sceneWidth_);
        const LONG bottom = std::clamp<LONG>(clip->bottom, top, sceneHeight_);
        if (right <= left || bottom <= top) {
          Release(&targetResource);
          return false;
        }
        const D3D11_BOX dirtyBox{
            static_cast<UINT>(left), static_cast<UINT>(top), 0,
            static_cast<UINT>(right), static_cast<UINT>(bottom), 1};
        context->CopySubresourceRegion(
            sceneTexture_, 0, static_cast<UINT>(left),
            static_cast<UINT>(top), 0, targetResource, 0, &dirtyBox);
      } else {
        context->CopyResource(sceneTexture_, targetResource);
      }
    }
    Release(&targetResource);
    std::array<float, 6> inverseTransform{};
    if (!ResolveInverseScreenAffineTransform(
            sourceTransform, &inverseTransform))
      return false;
    float constants[20]{
        outputColor.mode, outputColor.referenceWhite, outputColor.studioRange,
        outputColor.targetIsSrgb,
        outputColor.targetNeedsLinearComposite,
        sourceIsLinear ? 1.0f : 0.0f,
        sourceScreenAligned ? 1.0f : 0.0f, 0.0f,
        inverseTransform[0], inverseTransform[1], inverseTransform[2],
        sourceTransform.enabled ? 1.0f : 0.0f,
        inverseTransform[3], inverseTransform[4], inverseTransform[5], 0.0f,
        0.0f, 0.0f, 0.0f, 0.0f};
    const float blendFactor[4]{0.0f, 0.0f, 0.0f, 0.0f};
    ID3D11Resource* sourceResource = nullptr;
    ID3D11Texture2D* sourceTexture = nullptr;
    D3D11_TEXTURE2D_DESC sourceDescription{};
    source->GetResource(&sourceResource);
    if (!sourceResource || FAILED(sourceResource->QueryInterface(
            __uuidof(ID3D11Texture2D),
            reinterpret_cast<void**>(&sourceTexture))) || !sourceTexture) {
      Release(&sourceTexture);
      Release(&sourceResource);
      return false;
    }
    sourceTexture->GetDesc(&sourceDescription);
    Release(&sourceTexture);
    Release(&sourceResource);
    if (sourceDescription.Width == 0 || sourceDescription.Height == 0)
      return false;
    constants[16] = 1.0f / static_cast<float>(sourceDescription.Width);
    constants[17] = 1.0f / static_cast<float>(sourceDescription.Height);
    const D3D11_VIEWPORT viewport{
        0.0f, 0.0f, static_cast<float>(sourceDescription.Width),
        static_cast<float>(sourceDescription.Height), 0.0f, 1.0f};
    context->UpdateSubresource(
        constantBuffer_, 0, nullptr, constants, 0, 0);
    context->OMSetRenderTargets(1, &target, nullptr);
    context->OMSetBlendState(
        linearSceneComposite ? overwriteBlendState_ : blendState_,
        blendFactor, 0xffffffffu);
    context->RSSetState(clip ? scissorRasterizerState_ : rasterizerState_);
    context->RSSetViewports(1, &viewport);
    if (clip) context->RSSetScissorRects(1, clip);
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vertexShader_, nullptr, 0);
    context->VSSetConstantBuffers(0, 1, &constantBuffer_);
    context->PSSetShader(pixelShader_, nullptr, 0);
    context->PSSetConstantBuffers(0, 1, &constantBuffer_);
    ID3D11ShaderResourceView* resources[2]{source, sceneSrv_};
    context->PSSetShaderResources(0, 2, resources);
    context->PSSetSamplers(0, 1, &samplerState_);
    context->Draw(3, 0);
    ID3D11ShaderResourceView* emptySources[2]{};
    context->PSSetShaderResources(0, 2, emptySources);
    return true;
  }

 public:
  void Reset() {
    Release(&sceneSrv_);
    Release(&sceneTexture_);
    Release(&scissorRasterizerState_);
    Release(&samplerState_);
    Release(&rasterizerState_);
    Release(&overwriteBlendState_);
    Release(&blendState_);
    Release(&constantBuffer_);
    Release(&pixelShader_);
    Release(&vertexShader_);
    Release(&device_);
    sceneWidth_ = 0;
    sceneHeight_ = 0;
    sceneFormat_ = DXGI_FORMAT_UNKNOWN;
  }

 private:
  template <typename Interface>
  static void Release(Interface** value) {
    if (value && *value) {
      (*value)->Release();
      *value = nullptr;
    }
  }

  ID3D11Device* device_ = nullptr;
  ID3D11VertexShader* vertexShader_ = nullptr;
  ID3D11PixelShader* pixelShader_ = nullptr;
  ID3D11Buffer* constantBuffer_ = nullptr;
  ID3D11BlendState* blendState_ = nullptr;
  ID3D11BlendState* overwriteBlendState_ = nullptr;
  ID3D11RasterizerState* rasterizerState_ = nullptr;
  ID3D11RasterizerState* scissorRasterizerState_ = nullptr;
  ID3D11SamplerState* samplerState_ = nullptr;
  ID3D11Texture2D* sceneTexture_ = nullptr;
  ID3D11ShaderResourceView* sceneSrv_ = nullptr;
  UINT sceneWidth_ = 0;
  UINT sceneHeight_ = 0;
  DXGI_FORMAT sceneFormat_ = DXGI_FORMAT_UNKNOWN;
};

// D3D12Renderer：与 D3D11 Renderer 消费同一份生产顶点，调用方负责
// backbuffer 状态转换、RTV 和命令列表提交。本类只持有持久 PSO 与上传环。
class D3D12Renderer {
 public:
  static constexpr std::size_t kMaximumFrames = 16;

  D3D12Renderer() = default;
  D3D12Renderer(const D3D12Renderer&) = delete;
  D3D12Renderer& operator=(const D3D12Renderer&) = delete;
  D3D12Renderer(D3D12Renderer&& other) noexcept { MoveFrom(other); }
  D3D12Renderer& operator=(D3D12Renderer&& other) noexcept {
    if (this != &other) {
      Reset();
      MoveFrom(other);
    }
    return *this;
  }
  ~D3D12Renderer() { Reset(); }

  bool Initialize(ID3D12Device* device, DXGI_FORMAT format,
                  std::size_t maximumVertices, std::size_t frameCount) {
    if (!device || format == DXGI_FORMAT_UNKNOWN || maximumVertices == 0 ||
        frameCount == 0 || frameCount > kMaximumFrames ||
        maximumVertices >
            std::numeric_limits<UINT>::max() / sizeof(Vertex))
      return false;
    if (device_ == device && pipeline_ && format_ == format &&
        maximumVertices_ >= maximumVertices && frameCount_ >= frameCount)
      return true;
    Reset();
    device_ = device;
    device_->AddRef();
    format_ = format;
    maximumVertices_ = maximumVertices;
    frameCount_ = frameCount;

    D3D12_ROOT_PARAMETER parameter{};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    // 顶点阶段负责转换到线性工作空间，像素阶段负责 HDR/scRGB 编码。
    // 两个阶段共享同一组 root constants。
    parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    parameter.Constants.ShaderRegister = 0;
    parameter.Constants.Num32BitValues = 24;
    D3D12_ROOT_SIGNATURE_DESC rootDescription{};
    rootDescription.NumParameters = 1;
    rootDescription.pParameters = &parameter;
    rootDescription.Flags =
        D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;
    ID3DBlob* signature = nullptr;
    ID3DBlob* errors = nullptr;
    HRESULT result = D3D12SerializeRootSignature(
        &rootDescription, D3D_ROOT_SIGNATURE_VERSION_1, &signature, &errors);
    Release(&errors);
    if (SUCCEEDED(result))
      result = device_->CreateRootSignature(
          0, signature->GetBufferPointer(), signature->GetBufferSize(),
          __uuidof(ID3D12RootSignature),
          reinterpret_cast<void**>(&rootSignature_));
    Release(&signature);
    if (FAILED(result)) {
      Reset();
      return false;
    }

    static constexpr char shaderSource[] =
        "cbuffer C:register(b0){float2 screen;float2 pad;"
        "float4 affine0;float4 affine1;float4 colorTransform;"
        "float4 outputFlags;float4 clipCircle;}"
        "struct I{float2 p:POSITION;float4 c:COLOR;float2 uv:TEXCOORD0;"
        "float w:TEXCOORD1;float r:TEXCOORD2;float mode:TEXCOORD3;"
        "float2 anchor:TEXCOORD4;float fixedStroke:TEXCOORD5;};"
        "struct O{float4 p:SV_POSITION;float4 c:COLOR;float2 uv:TEXCOORD0;"
        "float w:TEXCOORD1;float r:TEXCOORD2;float mode:TEXCOORD3;"
        "float shapeScale:TEXCOORD4;float fixedGeometry:TEXCOORD5;};"
        "float3 SrgbToLinear(float3 c){"
        "float3 safe=max(c,float3(0.0,0.0,0.0));"
        "float3 low=safe/12.92;float3 high=pow((safe+0.055)/1.055,2.4);"
        "return lerp(high,low,step(safe,float3(0.04045,0.04045,0.04045)));}"
        "float3 Rec709To2020(float3 c){"
        "return float3(dot(c,float3(0.627404,0.329282,0.043314)),"
        "dot(c,float3(0.069097,0.919540,0.011361)),"
        "dot(c,float3(0.016392,0.088013,0.895595)));}"
        "float3 EncodePq(float3 nits){"
        "float3 n=saturate(nits/10000.0);"
        "float3 p=pow(n,0.1593017578);"
        "return pow((0.8359375+18.8515625*p)/(1.0+18.6875*p),"
        "78.84375);}"
        // D3D12 与 D3D11 使用同一套“线性插值、像素编码”颜色规则。
        "float3 WorkingColor(float3 c){"
        "return colorTransform.x<0.5&&colorTransform.w<0.5?c:SrgbToLinear(c);}"
        "float3 EncodeOutputColor(float3 linearColor){"
        "if(colorTransform.x<0.5)return linearColor;"
        "if(colorTransform.x>1.5){"
        "float3 pq=EncodePq(Rec709To2020(linearColor)*colorTransform.y);"
        "return colorTransform.z>0.5?pq*(876.0/1023.0)+(64.0/1023.0):pq;}"
        "return linearColor*(colorTransform.y/80.0);}"
        "O VS(I i){O o;float2 transformed=float2(dot(affine0.xy,i.p)+affine0.z,"
        "dot(affine1.xy,i.p)+affine1.z);"
        "float2 transformedAnchor=float2(dot(affine0.xy,i.anchor)+affine0.z,"
        "dot(affine1.xy,i.anchor)+affine1.z);"
        "float2 p=i.fixedStroke>0.5?transformedAnchor+(i.p-i.anchor):transformed;"
        "o.p=float4(p.x/screen.x*2-1,1-p.y/screen.y*2,0,1);"
        "o.c=float4(WorkingColor(i.c.rgb),i.c.a);o.uv=i.uv;"
        "o.w=i.w;o.r=i.r;o.mode=i.mode;"
        "o.shapeScale=i.fixedStroke>0.5?1.0:max(abs(affine1.w),0.0001);"
        "o.fixedGeometry=i.fixedStroke;return o;}"
        "float Cover(float dist,float radius){"
        "float aa=max(fwidth(dist)*0.5,0.5);"
        "return 1.0-smoothstep(radius-aa,radius+aa,dist);}"
        "float4 PS(O i):SV_Target{"
        "float3 outputColor=EncodeOutputColor(i.c.rgb);float cover=1.0;"
        "float circleCover=1.0;"
        "if(clipCircle.w>0.5&&"
        "!(i.mode>4.5&&i.mode<5.5&&i.fixedGeometry>0.5)){"
        "float d=length(i.p.xy-clipCircle.xy);"
        "circleCover=1.0-smoothstep(clipCircle.z-1.0,clipCircle.z+1.0,d);}"
        "if(i.mode<0.5){float outside=max(max(-i.uv.x,i.uv.x-i.w),0.0);"
        "cover=Cover(length(float2(outside,abs(i.uv.y)))"
        "*i.shapeScale,i.r*i.shapeScale);}"
        "else if(i.mode>2.5&&i.mode<3.5){"
        "if(i.uv.x<0.0||i.uv.x>i.w)cover=0.0;else cover=Cover("
        "abs(i.uv.y)*i.shapeScale,i.r*i.shapeScale);}"
        "else if(i.mode>5.5){"
        "float edge=min(i.uv.x,min(i.uv.y,1.0-i.uv.x-i.uv.y));"
        "cover=smoothstep(0.0,max(fwidth(edge),0.0001),edge);}"
        "else if(i.mode>4.5){"
        "float2 uv=i.uv*i.shapeScale;float halfW=i.w*i.shapeScale;"
        "float halfH=i.r*i.shapeScale;float corner=min(8.0*i.shapeScale,"
        "min(halfW,halfH));float2 q=abs(uv)-float2(halfW-corner,"
        "halfH-corner);"
        "float dist=length(max(q,0.0))+min(max(q.x,q.y),0.0)-corner;"
        "float aa=max(fwidth(dist)*0.5,0.5);"
        "cover=1.0-smoothstep(-aa,aa,dist);}"
        "else if(i.mode>3.5){cover=Cover(abs(i.uv.y)*i.shapeScale,"
        "i.r*i.shapeScale);}"
        "else if(i.mode>1.5){cover=Cover(length(i.uv)*i.shapeScale,"
        "i.r*i.shapeScale);}"
        "cover*=circleCover;return float4(outputColor*i.c.a*cover,i.c.a*cover);}";
    ID3DBlob* vertexCode = nullptr;
    ID3DBlob* pixelCode = nullptr;
    result = D3DCompile(
        shaderSource, sizeof(shaderSource), "CrimsonRouteD3D12Batch",
        nullptr, nullptr, "VS", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3,
        0, &vertexCode, &errors);
    Release(&errors);
    if (SUCCEEDED(result))
      result = D3DCompile(
          shaderSource, sizeof(shaderSource), "CrimsonRouteD3D12Batch",
          nullptr, nullptr, "PS", "ps_5_0",
          D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &pixelCode, &errors);
    Release(&errors);
    if (FAILED(result) || !vertexCode || !pixelCode) {
      Release(&vertexCode);
      Release(&pixelCode);
      Reset();
      return false;
    }

    constexpr D3D12_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0,
         static_cast<UINT>(offsetof(Vertex, x)),
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0,
         static_cast<UINT>(offsetof(Vertex, color)),
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0,
         static_cast<UINT>(offsetof(Vertex, u)),
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32_FLOAT, 0,
         static_cast<UINT>(offsetof(Vertex, w)),
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 2, DXGI_FORMAT_R32_FLOAT, 0,
         static_cast<UINT>(offsetof(Vertex, radius)),
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 3, DXGI_FORMAT_R32_FLOAT, 0,
         static_cast<UINT>(offsetof(Vertex, mode)),
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 4, DXGI_FORMAT_R32G32_FLOAT, 0,
         static_cast<UINT>(offsetof(Vertex, anchorX)),
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 5, DXGI_FORMAT_R32_FLOAT, 0,
         static_cast<UINT>(offsetof(Vertex, fixedStroke)),
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pipelineDescription{};
    pipelineDescription.pRootSignature = rootSignature_;
    pipelineDescription.VS = {
        vertexCode->GetBufferPointer(), vertexCode->GetBufferSize()};
    pipelineDescription.PS = {
        pixelCode->GetBufferPointer(), pixelCode->GetBufferSize()};
    pipelineDescription.InputLayout = {
        elements, static_cast<UINT>(std::size(elements))};
    auto& blend = pipelineDescription.BlendState.RenderTarget[0];
    blend.BlendEnable = TRUE;
    blend.SrcBlend = D3D12_BLEND_ONE;
    blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    blend.BlendOp = D3D12_BLEND_OP_ADD;
    blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pipelineDescription.SampleMask = UINT_MAX;
    pipelineDescription.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pipelineDescription.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pipelineDescription.RasterizerState.DepthClipEnable = TRUE;
    pipelineDescription.PrimitiveTopologyType =
        D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pipelineDescription.NumRenderTargets = 1;
    pipelineDescription.RTVFormats[0] = format;
    pipelineDescription.SampleDesc.Count = 1;
    result = device_->CreateGraphicsPipelineState(
        &pipelineDescription, __uuidof(ID3D12PipelineState),
        reinterpret_cast<void**>(&pipeline_));
    Release(&vertexCode);
    Release(&pixelCode);
    if (FAILED(result)) {
      Reset();
      return false;
    }

    const UINT64 bufferBytes =
        static_cast<UINT64>(maximumVertices_) * sizeof(Vertex);
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = bufferBytes;
    buffer.Height = 1;
    buffer.DepthOrArraySize = 1;
    buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    for (std::size_t frame = 0; frame < frameCount_; ++frame) {
      result = device_->CreateCommittedResource(
          &heap, D3D12_HEAP_FLAG_NONE, &buffer,
          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
          __uuidof(ID3D12Resource),
          reinterpret_cast<void**>(&uploadBuffers_[frame]));
      if (FAILED(result) ||
          FAILED(uploadBuffers_[frame]->Map(
              0, nullptr, reinterpret_cast<void**>(&mapped_[frame])))) {
        Reset();
        return false;
      }
    }
    return true;
  }

  // Record：复制当前不可变批次并记录一个三角形 draw，不提交也不等待。
  bool Record(ID3D12GraphicsCommandList* list, std::size_t frame,
              D3D12_CPU_DESCRIPTOR_HANDLE target, int width, int height,
              const Batch& batch,
              const ScreenAffineTransform& transform = {},
              OutputColorTransform outputColor = {}) {
    if (!list || frame >= frameCount_ || !mapped_[frame] ||
        !rootSignature_ || !pipeline_ || width <= 0 || height <= 0 ||
        batch.Vertices().empty() ||
        batch.Vertices().size() > maximumVertices_)
      return false;
    const std::size_t bytes = batch.Vertices().size() * sizeof(Vertex);
    // 上传跳过按批次身份而非裸地址判断：旧批次释放后新批次复用同一地址、修订号与顶点数相同时，
    // 地址比较会跳过本该执行的 memcpy 而继续上传旧顶点（ABA）。
    // The upload skip compares the batch identity rather than the raw address: when a new batch reuses a released
    // batch's address with the same revision and vertex count, an address comparison would skip the memcpy that
    // should have run and keep uploading the old vertices (ABA).
    if (uploadedIdentities_[frame] != batch.Identity() ||
        uploadedRevisions_[frame] != batch.Revision() ||
        uploadedVertexCounts_[frame] != batch.Vertices().size()) {
      std::memcpy(mapped_[frame], batch.Vertices().data(), bytes);
      ++uploadCopyCount_;
      uploadedIdentities_[frame] = batch.Identity();
      uploadedRevisions_[frame] = batch.Revision();
      uploadedVertexCounts_[frame] = batch.Vertices().size();
    }
    const D3D12_VERTEX_BUFFER_VIEW view{
        uploadBuffers_[frame]->GetGPUVirtualAddress(),
        static_cast<UINT>(bytes), static_cast<UINT>(sizeof(Vertex))};
    const float constants[24]{
        static_cast<float>(width), static_cast<float>(height), 0.0f, 0.0f,
        transform.enabled ? transform.m00 : 1.0f,
        transform.enabled ? transform.m01 : 0.0f,
        transform.enabled ? transform.tx : 0.0f,
        0.0f,
        transform.enabled ? transform.m10 : 0.0f,
        transform.enabled ? transform.m11 : 1.0f,
        transform.enabled ? transform.ty : 0.0f,
        transform.enabled && std::isfinite(transform.shapeScale) &&
                transform.shapeScale > 0.0001f
            ? transform.shapeScale
            : 1.0f,
        outputColor.mode, outputColor.referenceWhite, outputColor.studioRange,
        outputColor.targetIsSrgb,
        outputColor.targetNeedsLinearComposite, 0.0f, 0.0f, 0.0f,
        transform.clipCircleCenterX, transform.clipCircleCenterY,
        transform.clipCircleRadius, transform.clipCircleEnabled ? 1.0f : 0.0f};
    D3D12_VIEWPORT viewport{};
    viewport.Width = constants[0];
    viewport.Height = constants[1];
    viewport.MaxDepth = 1.0f;
    const D3D12_RECT scissor{0, 0, width, height};
    list->SetPipelineState(pipeline_);
    list->SetGraphicsRootSignature(rootSignature_);
    list->SetGraphicsRoot32BitConstants(0, 24, constants, 0);
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->OMSetRenderTargets(1, &target, FALSE, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->IASetVertexBuffers(0, 1, &view);
    list->DrawInstanced(
        static_cast<UINT>(batch.Vertices().size()), 1, 0, 0);
    return true;
  }

  void Reset() {
    for (std::size_t frame = 0; frame < kMaximumFrames; ++frame) {
      if (uploadBuffers_[frame] && mapped_[frame])
        uploadBuffers_[frame]->Unmap(0, nullptr);
      mapped_[frame] = nullptr;
      Release(&uploadBuffers_[frame]);
      uploadedIdentities_[frame] = 0;
      uploadedRevisions_[frame] = 0;
      uploadedVertexCounts_[frame] = 0;
    }
    Release(&pipeline_);
    Release(&rootSignature_);
    Release(&device_);
    format_ = DXGI_FORMAT_UNKNOWN;
    maximumVertices_ = 0;
    frameCount_ = 0;
    uploadCopyCount_ = 0;
  }

  std::uint64_t UploadCopyCount() const { return uploadCopyCount_; }

 private:
  void MoveFrom(D3D12Renderer& other) noexcept {
    device_ = std::exchange(other.device_, nullptr);
    rootSignature_ = std::exchange(other.rootSignature_, nullptr);
    pipeline_ = std::exchange(other.pipeline_, nullptr);
    uploadBuffers_ = other.uploadBuffers_;
    other.uploadBuffers_.fill(nullptr);
    mapped_ = other.mapped_;
    other.mapped_.fill(nullptr);
    uploadedIdentities_ = other.uploadedIdentities_;
    other.uploadedIdentities_.fill(0);
    uploadedRevisions_ = other.uploadedRevisions_;
    other.uploadedRevisions_.fill(0);
    uploadedVertexCounts_ = other.uploadedVertexCounts_;
    other.uploadedVertexCounts_.fill(0);
    format_ = std::exchange(other.format_, DXGI_FORMAT_UNKNOWN);
    maximumVertices_ = std::exchange(other.maximumVertices_, 0);
    frameCount_ = std::exchange(other.frameCount_, 0);
    uploadCopyCount_ = std::exchange(other.uploadCopyCount_, 0);
  }

  template <typename Interface>
  static void Release(Interface** value) {
    if (value && *value) {
      (*value)->Release();
      *value = nullptr;
    }
  }

  ID3D12Device* device_ = nullptr;
  ID3D12RootSignature* rootSignature_ = nullptr;
  ID3D12PipelineState* pipeline_ = nullptr;
  std::array<ID3D12Resource*, kMaximumFrames> uploadBuffers_{};
  std::array<std::uint8_t*, kMaximumFrames> mapped_{};
  // 上传缓存按批次身份（见 NextBatchIdentity）而非裸地址记录，避免地址复用造成的 ABA 误判。
  // The upload cache records the batch identity (see NextBatchIdentity) rather than the raw address, avoiding
  // ABA misjudgement from address reuse.
  std::array<std::uint64_t, kMaximumFrames> uploadedIdentities_{};
  std::array<std::uint64_t, kMaximumFrames> uploadedRevisions_{};
  std::array<std::size_t, kMaximumFrames> uploadedVertexCounts_{};
  DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
  std::size_t maximumVertices_ = 0;
  std::size_t frameCount_ = 0;
  std::uint64_t uploadCopyCount_ = 0;
};

// D3D12TextCompositor：DirectWrite 先在 CPU/DIB 私有位图中完成原生字体
// 排版和灰阶抗锯齿，本类只负责把 premultiplied BGRA 上传并透明合成到
// 当前 backbuffer。它不创建 D3D11、D3D11On12、D2D GPU device，也不
// 接触第三方代理设备，因此可安全用于多层 DXGI 包装环境。
class D3D12TextCompositor {
 public:
  static constexpr std::size_t kTextLayerCount = 2;
  static constexpr std::size_t kGeometryLayer = kTextLayerCount;
  static constexpr std::size_t kLayerCount = kTextLayerCount + 1;
  static constexpr std::size_t kMaximumFrames = 16;

  D3D12TextCompositor() = default;
  D3D12TextCompositor(const D3D12TextCompositor&) = delete;
  D3D12TextCompositor& operator=(const D3D12TextCompositor&) = delete;
  ~D3D12TextCompositor() { Reset(); }

  bool Initialize(ID3D12Device* device, DXGI_FORMAT targetFormat,
                  int width, int height, std::size_t frameCount) {
    if (!device || targetFormat == DXGI_FORMAT_UNKNOWN || width <= 0 ||
        height <= 0 || frameCount == 0 || frameCount > kMaximumFrames)
      return false;
    if (device_ == device && pipeline_ && linearOverlayPipeline_ &&
        linearCompositePipeline_ && descriptorHeap_ && geometryRtvHeap_ &&
        width_ == width &&
        height_ == height && targetFormat_ == targetFormat &&
        frameCount_ >= frameCount)
      return true;
    Reset();
    device_ = device;
    device_->AddRef();
    targetFormat_ = targetFormat;
    width_ = width;
    height_ = height;
    frameCount_ = frameCount;

    D3D12_DESCRIPTOR_RANGE ranges[2]{};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = 1;
    ranges[0].BaseShaderRegister = 0;
    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[1].NumDescriptors = 1;
    ranges[1].BaseShaderRegister = 1;
    D3D12_ROOT_PARAMETER parameters[3]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    parameters[0].DescriptorTable.NumDescriptorRanges = 1;
    parameters[0].DescriptorTable.pDescriptorRanges = &ranges[0];
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    parameters[1].DescriptorTable.NumDescriptorRanges = 1;
    parameters[1].DescriptorTable.pDescriptorRanges = &ranges[1];
    parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    parameters[2].Constants.ShaderRegister = 0;
    parameters[2].Constants.Num32BitValues = 24;
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC root{};
    root.NumParameters = static_cast<UINT>(std::size(parameters));
    root.pParameters = parameters;
    root.NumStaticSamplers = 1;
    root.pStaticSamplers = &sampler;
    root.Flags = D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
        D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;
    ID3DBlob* signature = nullptr;
    ID3DBlob* errors = nullptr;
    HRESULT result = D3D12SerializeRootSignature(
        &root, D3D_ROOT_SIGNATURE_VERSION_1, &signature, &errors);
    Release(&errors);
    if (SUCCEEDED(result))
      result = device_->CreateRootSignature(
          0, signature->GetBufferPointer(), signature->GetBufferSize(),
          __uuidof(ID3D12RootSignature),
          reinterpret_cast<void**>(&rootSignature_));
    Release(&signature);
    if (FAILED(result)) {
      Reset();
      return false;
    }

    static constexpr char shader[] =
        "cbuffer C:register(b0){float mode;float white;float studio;float srgb;"
        "float linearComposite;float sourceLinear;"
        "float sourceScreenAligned;float pad;"
        "float2 inverseTargetSize;float2 inverseTextureSize;"
        "float4 inverseRow0;float4 inverseRow1;"
        "float2 sourceOrigin;float2 sourceExtent;}"
        "Texture2D<float4> tex:register(t0);Texture2D<float4> scene:register(t1);"
        "SamplerState samp:register(s0);"
        "struct O{float4 p:SV_POSITION;float2 uv:TEXCOORD0;};"
        "O VS(uint id:SV_VertexID){float2 p=float2((id==1||id==2||id==4)?1:0,"
        "(id==2||id==4||id==5)?1:0);O o;o.p=float4(p.x*2-1,1-p.y*2,0,1);"
        "o.uv=p;return o;}"
        "float3 L(float3 c){float3 s=max(c,0);return lerp(pow((s+0.055)/1.055,"
        "2.4),s/12.92,step(s,float3(0.04045,0.04045,0.04045)));}"
        "float3 R(float3 c){return float3(dot(c,float3(0.627404,0.329282,0.043314)),"
        "dot(c,float3(0.069097,0.919540,0.011361)),"
        "dot(c,float3(0.016392,0.088013,0.895595)));}"
        "float3 P(float3 n){float3 x=pow(saturate(n/10000),0.1593017578);"
        "return pow((0.8359375+18.8515625*x)/(1+18.6875*x),78.84375);}"
        "float3 Q(float3 e){float3 p=pow(saturate(e),1.0/78.84375);"
        "float3 n=max(p-0.8359375,0)/(18.8515625-18.6875*p);"
        "return pow(max(n,0),1.0/0.1593017578)*10000;}"
        "float3 S(float3 c){float3 x=max(c,0);return lerp("
        "1.055*pow(x,1.0/2.4)-0.055,12.92*x,"
        "step(x,float3(0.0031308,0.0031308,0.0031308)));}"
        "float4 PS(O i):SV_Target{float2 destinationPixel=i.p.xy;"
        "float2 sourcePixel=inverseRow0.w>0.5?float2("
        "dot(inverseRow0.xyz,float3(destinationPixel,1)),"
        "dot(inverseRow1.xyz,float3(destinationPixel,1))):destinationPixel;"
        "float2 localPixel=sourceScreenAligned>0.5?sourcePixel:"
        "sourcePixel-sourceOrigin;"
        "float2 sourceUv=localPixel*inverseTextureSize;"
        "bool sourceInside=all(sourcePixel>=sourceOrigin)&&"
        "all(sourcePixel<sourceOrigin+sourceExtent);"
        // Geometry is rendered into a full-size screen-aligned layer. A Load
        // keeps its analytic coverage from being filtered a second time;
        // software-rasterized text continues to use the linear sampler.
        "float4 s=!sourceInside?0:"
        "((sourceScreenAligned>0.5&&inverseRow0.w<0.5)?"
        "tex.Load(int3(int2(sourcePixel),0)):tex.Sample(samp,sourceUv));"
        "float a=saturate(s.a);"
        "if(mode>1.5){"
        "float2 sceneUv=i.p.xy*inverseTargetSize;"
        "float4 d=sourceScreenAligned>0.5?"
        "scene.Load(int3(int2(i.p.xy),0)):scene.Sample(samp,sceneUv);"
        "float3 encoded=d.rgb;"
        "if(studio>0.5)encoded=saturate((encoded-(64.0/1023.0))"
        "/(876.0/1023.0));float3 destination=Q(encoded);"
        "if(a<=0.00001)return d;float3 sourceColor=s.rgb/a;"
        "if(sourceLinear<0.5)sourceColor=L(sourceColor);"
        "float3 source=R(sourceColor)*white;"
        "float3 encodedResult=P(destination*(1-a)+source*a);"
        "if(studio>0.5)encodedResult=encodedResult*(876.0/1023.0)"
        "+(64.0/1023.0);return float4(encodedResult,d.a);}"
        "if(linearComposite>0.5){"
        "float2 sceneUv=i.p.xy*inverseTargetSize;"
        "float4 d=sourceScreenAligned>0.5?"
        "scene.Load(int3(int2(i.p.xy),0)):scene.Sample(samp,sceneUv);"
        "if(a<=0.00001)return d;"
        "float3 sourceColor=s.rgb/a;if(sourceLinear<0.5)"
        "sourceColor=L(sourceColor);float3 result=L(d.rgb)*(1-a)"
        "+sourceColor*a;return float4(S(result),d.a);}"
        "if(a<=0.00001)return 0;float3 c=s.rgb/a;"
        "if(sourceLinear<0.5&&(mode>0.5||srgb>0.5))c=L(c);"
        "if(mode>0.5)c=c*(white/80.0);return float4(c*a,a);}";
    ID3DBlob* vs = nullptr;
    ID3DBlob* ps = nullptr;
    result = D3DCompile(shader, sizeof(shader), "CrimsonRouteD3D12Text",
                        nullptr, nullptr, "VS", "vs_5_0",
                        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vs, &errors);
    Release(&errors);
    if (SUCCEEDED(result))
      result = D3DCompile(shader, sizeof(shader), "CrimsonRouteD3D12Text",
                          nullptr, nullptr, "PS", "ps_5_0",
                          D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ps, &errors);
    Release(&errors);
    if (FAILED(result) || !vs || !ps) {
      Release(&vs);
      Release(&ps);
      Reset();
      return false;
    }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline{};
    pipeline.pRootSignature = rootSignature_;
    pipeline.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    pipeline.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    auto& blend = pipeline.BlendState.RenderTarget[0];
    blend.BlendEnable = TRUE;
    blend.SrcBlend = D3D12_BLEND_ONE;
    blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    blend.BlendOp = D3D12_BLEND_OP_ADD;
    blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pipeline.SampleMask = UINT_MAX;
    pipeline.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pipeline.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pipeline.RasterizerState.DepthClipEnable = TRUE;
    pipeline.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pipeline.NumRenderTargets = 1;
    pipeline.RTVFormats[0] = targetFormat;
    pipeline.SampleDesc.Count = 1;
    result = device_->CreateGraphicsPipelineState(
        &pipeline, __uuidof(ID3D12PipelineState),
        reinterpret_cast<void**>(&pipeline_));
    if (SUCCEEDED(result)) {
      // 地图文字与导航文字先在线性 FP16 私有层中和路线几何合成。该 PSO
      // 保持 premultiplied alpha 固定功能混合，只改变 RTV 格式。
      pipeline.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
      result = device_->CreateGraphicsPipelineState(
          &pipeline, __uuidof(ID3D12PipelineState),
          reinterpret_cast<void**>(&linearOverlayPipeline_));
    }
    if (SUCCEEDED(result)) {
      DXGI_FORMAT directSrgbFormat = DXGI_FORMAT_UNKNOWN;
      if (targetFormat == DXGI_FORMAT_R8G8B8A8_UNORM)
        directSrgbFormat = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
      else if (targetFormat == DXGI_FORMAT_B8G8R8A8_UNORM)
        directSrgbFormat = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
      if (directSrgbFormat != DXGI_FORMAT_UNKNOWN) {
        pipeline.RTVFormats[0] = directSrgbFormat;
        const HRESULT directResult = device_->CreateGraphicsPipelineState(
            &pipeline, __uuidof(ID3D12PipelineState),
            reinterpret_cast<void**>(&directSrgbPipeline_));
        if (FAILED(directResult)) Release(&directSrgbPipeline_);
      }
      // HDR10/PQ 仍需读取 scene 并写出完整编码结果。普通 SDR/G22 UNORM
      // 优先用上面的 sRGB RTV 固定功能线性混合，只有不可用时才回退这里。
      pipeline.RTVFormats[0] = targetFormat;
      blend.BlendEnable = FALSE;
      blend.SrcBlend = D3D12_BLEND_ONE;
      blend.DestBlend = D3D12_BLEND_ZERO;
      blend.SrcBlendAlpha = D3D12_BLEND_ONE;
      blend.DestBlendAlpha = D3D12_BLEND_ZERO;
      result = device_->CreateGraphicsPipelineState(
          &pipeline, __uuidof(ID3D12PipelineState),
          reinterpret_cast<void**>(&linearCompositePipeline_));
    }
    Release(&vs);
    Release(&ps);
    if (FAILED(result) || !pipeline_ || !linearOverlayPipeline_ ||
        !linearCompositePipeline_) {
      Reset();
      return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC descriptors{};
    descriptors.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    descriptors.NumDescriptors = static_cast<UINT>(
        kLayerCount + kMaximumFrames);
    descriptors.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    result = device_->CreateDescriptorHeap(
        &descriptors, __uuidof(ID3D12DescriptorHeap),
        reinterpret_cast<void**>(&descriptorHeap_));
    if (FAILED(result)) {
      Reset();
      return false;
    }
    descriptorSize_ = device_->GetDescriptorHandleIncrementSize(
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    D3D12_HEAP_PROPERTIES defaultHeap{};
    defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC texture{};
    texture.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture.Width = static_cast<UINT64>(width);
    texture.Height = static_cast<UINT>(height);
    texture.DepthOrArraySize = 1;
    texture.MipLevels = 1;
    texture.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    texture.SampleDesc.Count = 1;
    for (std::size_t layer = 0; layer < kTextLayerCount; ++layer) {
      result = device_->CreateCommittedResource(
          &defaultHeap, D3D12_HEAP_FLAG_NONE, &texture,
          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
          __uuidof(ID3D12Resource),
          reinterpret_cast<void**>(&textures_[layer]));
      if (FAILED(result)) {
        Reset();
        return false;
      }
      D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
      srv.Format = texture.Format;
      srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
      srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      srv.Texture2D.MipLevels = 1;
      D3D12_CPU_DESCRIPTOR_HANDLE cpu =
          descriptorHeap_->GetCPUDescriptorHandleForHeapStart();
      cpu.ptr += static_cast<SIZE_T>(layer) * descriptorSize_;
      device_->CreateShaderResourceView(textures_[layer], &srv, cpu);
    }
    // 生产几何先写入线性 FP16 premultiplied 私有层。它和文字层走同一个
    // 目标读取合成器，从而让 PQ 与 G22 UNORM 都在线性域应用 AA 覆盖率。
    D3D12_RESOURCE_DESC geometryTexture = texture;
    geometryTexture.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    geometryTexture.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_CLEAR_VALUE geometryClear{};
    geometryClear.Format = geometryTexture.Format;
    result = device_->CreateCommittedResource(
        &defaultHeap, D3D12_HEAP_FLAG_NONE, &geometryTexture,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &geometryClear,
        __uuidof(ID3D12Resource),
        reinterpret_cast<void**>(&textures_[kGeometryLayer]));
    if (FAILED(result)) {
      Reset();
      return false;
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC geometrySrv{};
    geometrySrv.Format = geometryTexture.Format;
    geometrySrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    geometrySrv.Shader4ComponentMapping =
        D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    geometrySrv.Texture2D.MipLevels = 1;
    D3D12_CPU_DESCRIPTOR_HANDLE geometrySrvCpu =
        descriptorHeap_->GetCPUDescriptorHandleForHeapStart();
    geometrySrvCpu.ptr += static_cast<SIZE_T>(kGeometryLayer) *
        descriptorSize_;
    device_->CreateShaderResourceView(
        textures_[kGeometryLayer], &geometrySrv, geometrySrvCpu);
    D3D12_DESCRIPTOR_HEAP_DESC geometryRtvDescriptors{};
    geometryRtvDescriptors.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    geometryRtvDescriptors.NumDescriptors = 1;
    result = device_->CreateDescriptorHeap(
        &geometryRtvDescriptors, __uuidof(ID3D12DescriptorHeap),
        reinterpret_cast<void**>(&geometryRtvHeap_));
    if (FAILED(result)) {
      Reset();
      return false;
    }
    device_->CreateRenderTargetView(
        textures_[kGeometryLayer], nullptr,
        geometryRtvHeap_->GetCPUDescriptorHandleForHeapStart());
    textureReady_[kGeometryLayer] = true;
    D3D12_RESOURCE_DESC sceneTexture = texture;
    sceneTexture.Format = targetFormat;
    for (std::size_t frame = 0; frame < frameCount_; ++frame) {
      result = device_->CreateCommittedResource(
          &defaultHeap, D3D12_HEAP_FLAG_NONE, &sceneTexture,
          D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
          __uuidof(ID3D12Resource),
          reinterpret_cast<void**>(&sceneTextures_[frame]));
      if (FAILED(result)) {
        Reset();
        return false;
      }
      D3D12_SHADER_RESOURCE_VIEW_DESC sceneSrv{};
      sceneSrv.Format = targetFormat;
      sceneSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
      sceneSrv.Shader4ComponentMapping =
          D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      sceneSrv.Texture2D.MipLevels = 1;
      D3D12_CPU_DESCRIPTOR_HANDLE cpu =
          descriptorHeap_->GetCPUDescriptorHandleForHeapStart();
      cpu.ptr += static_cast<SIZE_T>(kLayerCount + frame) * descriptorSize_;
      device_->CreateShaderResourceView(sceneTextures_[frame], &sceneSrv, cpu);
      sceneReady_[frame] = true;
    }
    return true;
  }

  // UploadCapacityBytes：测试与诊断只读当前槽的实际上传容量；初始化时为零，
  // 首次文字内容到达后才按有效矩形建立持久映射资源。
  UINT64 UploadCapacityBytes(std::size_t frame, std::size_t layer) const {
    if (frame >= frameCount_ || layer >= kTextLayerCount) return 0;
    return uploadCapacities_[frame][layer];
  }

  // BeginGeometryLayer/EndGeometryLayer：每帧清空并写入线性 FP16 几何层。
  // 调用方在两者之间使用 D3D12Renderer 记录生产 Batch。
  bool BeginGeometryLayer(
      ID3D12GraphicsCommandList* list,
      D3D12_CPU_DESCRIPTOR_HANDLE* target,
      const D3D12_RECT* clips = nullptr, UINT clipCount = 0) {
    if (!list || !target || !textures_[kGeometryLayer] ||
        !geometryRtvHeap_)
      return false;
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = textures_[kGeometryLayer];
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    list->ResourceBarrier(1, &barrier);
    *target = geometryRtvHeap_->GetCPUDescriptorHandleForHeapStart();
    constexpr float transparent[4]{0.0f, 0.0f, 0.0f, 0.0f};
    const UINT clearRectCount = clips ? (clipCount != 0 ? clipCount : 1u) : 0u;
    list->ClearRenderTargetView(
        *target, transparent, clearRectCount, clips);
    return true;
  }

  bool EndGeometryLayer(ID3D12GraphicsCommandList* list) {
    if (!list || !textures_[kGeometryLayer]) return false;
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = textures_[kGeometryLayer];
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    list->ResourceBarrier(1, &barrier);
    return true;
  }
  // RecordTextIntoGeometryLayer：把已上传的文字纹理解码成线性 premultiplied
  // 颜色并直接 blend 到 FP16 私有几何层。这样生产 Present 最终只需对游戏
  // backbuffer 做一次 scene capture/composite，而不是每个文字层重复复制目标。
  bool RecordTextIntoGeometryLayer(
      ID3D12GraphicsCommandList* list, std::size_t frame, std::size_t layer,
      D3D12_CPU_DESCRIPTOR_HANDLE geometryTarget, int width, int height,
      const D3D12_RECT& clip) {
    if (!list || frame >= frameCount_ || layer >= kTextLayerCount ||
        !textureReady_[layer] || !descriptorHeap_ || !rootSignature_ ||
        !linearOverlayPipeline_ || width != width_ || height != height_)
      return false;
    const int contentWidth = clip.right - clip.left;
    const int contentHeight = clip.bottom - clip.top;
    if (contentWidth <= 0 || contentHeight <= 0 || contentWidth > width_ ||
        contentHeight > height_)
      return false;
    ID3D12DescriptorHeap* heaps[] = {descriptorHeap_};
    list->SetDescriptorHeaps(1, heaps);
    list->SetPipelineState(linearOverlayPipeline_);
    list->SetGraphicsRootSignature(rootSignature_);
    D3D12_GPU_DESCRIPTOR_HANDLE sourceGpu =
        descriptorHeap_->GetGPUDescriptorHandleForHeapStart();
    sourceGpu.ptr += static_cast<UINT64>(layer) * descriptorSize_;
    list->SetGraphicsRootDescriptorTable(0, sourceGpu);
    D3D12_GPU_DESCRIPTOR_HANDLE sceneGpu =
        descriptorHeap_->GetGPUDescriptorHandleForHeapStart();
    sceneGpu.ptr += static_cast<UINT64>(kLayerCount + frame) * descriptorSize_;
    list->SetGraphicsRootDescriptorTable(1, sceneGpu);
    // mode=0 + srgb=1 让 shader 只把 DIB 的 sRGB 字色解码为线性值；
    // fixed-function premultiplied alpha 再把它合成进 FP16 overlay。
    const float constants[24]{
        0.0f, 80.0f, 0.0f, 1.0f,
        0.0f, 0.0f, 0.0f, 0.0f,
        1.0f / static_cast<float>(width_),
        1.0f / static_cast<float>(height_),
        1.0f / static_cast<float>(width_),
        1.0f / static_cast<float>(height_),
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        static_cast<float>(clip.left), static_cast<float>(clip.top),
        static_cast<float>(contentWidth), static_cast<float>(contentHeight)};
    list->SetGraphicsRoot32BitConstants(2, 24, constants, 0);
    D3D12_VIEWPORT viewport{};
    viewport.TopLeftX = static_cast<float>(clip.left);
    viewport.TopLeftY = static_cast<float>(clip.top);
    viewport.Width = static_cast<float>(contentWidth);
    viewport.Height = static_cast<float>(contentHeight);
    viewport.MaxDepth = 1.0f;
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &clip);
    list->OMSetRenderTargets(1, &geometryTarget, FALSE, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->IASetVertexBuffers(0, 0, nullptr);
    list->DrawInstanced(6, 1, 0, 0);
    return true;
  }


  bool Upload(ID3D12GraphicsCommandList* list, std::size_t frame,
              std::size_t layer, const void* pixels, UINT sourceStride,
              int copyWidth, int copyHeight) {
    if (!list || !pixels || frame >= frameCount_ ||
        layer >= kTextLayerCount ||
        copyWidth <= 0 || copyHeight <= 0 || copyWidth > width_ ||
        copyHeight > height_ ||
        sourceStride < static_cast<UINT>(copyWidth * 4))
      return false;
    const UINT64 rowBytes = static_cast<UINT64>(copyWidth) * 4u;
    const UINT64 alignedRowPitch =
        (rowBytes + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u) &
        ~(static_cast<UINT64>(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT) - 1u);
    const UINT64 requiredBytes =
        alignedRowPitch * static_cast<UINT64>(copyHeight);
    if (alignedRowPitch > std::numeric_limits<UINT>::max() ||
        !EnsureUploadCapacity(frame, layer, requiredBytes))
      return false;
    const UINT uploadRowPitch = static_cast<UINT>(alignedRowPitch);
    const auto* source = static_cast<const std::uint8_t*>(pixels);
    for (int row = 0; row < copyHeight; ++row)
      std::memcpy(mapped_[frame][layer] +
                      static_cast<std::size_t>(row) * uploadRowPitch,
                  source + static_cast<std::size_t>(row) * sourceStride,
                  static_cast<std::size_t>(copyWidth) * 4u);
    if (textureReady_[layer]) {
      D3D12_RESOURCE_BARRIER toCopy{};
      toCopy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      toCopy.Transition.pResource = textures_[layer];
      toCopy.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
      toCopy.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
      toCopy.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
      list->ResourceBarrier(1, &toCopy);
    }
    D3D12_TEXTURE_COPY_LOCATION destination{};
    destination.pResource = textures_[layer];
    destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION sourceLocation{};
    sourceLocation.pResource = uploads_[frame][layer];
    sourceLocation.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    sourceLocation.PlacedFootprint.Footprint.Format =
        DXGI_FORMAT_B8G8R8A8_UNORM;
    sourceLocation.PlacedFootprint.Footprint.Width =
        static_cast<UINT>(copyWidth);
    sourceLocation.PlacedFootprint.Footprint.Height =
        static_cast<UINT>(copyHeight);
    sourceLocation.PlacedFootprint.Footprint.Depth = 1;
    sourceLocation.PlacedFootprint.Footprint.RowPitch = uploadRowPitch;
    const D3D12_BOX sourceBox{
        0, 0, 0, static_cast<UINT>(copyWidth),
        static_cast<UINT>(copyHeight), 1};
    list->CopyTextureRegion(
        &destination, 0, 0, 0, &sourceLocation, &sourceBox);
    D3D12_RESOURCE_BARRIER toSample{};
    toSample.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    toSample.Transition.pResource = textures_[layer];
    toSample.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    toSample.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    toSample.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    list->ResourceBarrier(1, &toSample);
    textureReady_[layer] = true;
    return true;
  }

  bool Record(ID3D12GraphicsCommandList* list, std::size_t frame,
              std::size_t layer, ID3D12Resource* targetResource,
              D3D12_CPU_DESCRIPTOR_HANDLE target, int width, int height,
              const D3D12_RECT& clip, OutputColorTransform outputColor,
              bool sourceIsLinear = false,
              bool sourceScreenAligned = false,
              const ScreenAffineTransform& sourceTransform = {},
              const D3D12_RECT* sourceClip = nullptr) {
    if (!list || frame >= frameCount_ || layer >= kLayerCount ||
        !textureReady_[layer] || !descriptorHeap_ || !rootSignature_ ||
        !pipeline_ || !linearCompositePipeline_ ||
        width != width_ || height != height_)
      return false;
    const bool linearSceneComposite = outputColor.mode > 1.5f ||
        outputColor.targetNeedsLinearComposite > 0.5f;
    if (linearSceneComposite && !CaptureTargetRegion(
            list, frame, targetResource, clip))
      return false;
    ID3D12DescriptorHeap* heaps[] = {descriptorHeap_};
    list->SetDescriptorHeaps(1, heaps);
    list->SetPipelineState(
        linearSceneComposite ? linearCompositePipeline_ : pipeline_);
    list->SetGraphicsRootSignature(rootSignature_);
    D3D12_GPU_DESCRIPTOR_HANDLE gpu =
        descriptorHeap_->GetGPUDescriptorHandleForHeapStart();
    gpu.ptr += static_cast<UINT64>(layer) * descriptorSize_;
    list->SetGraphicsRootDescriptorTable(0, gpu);
    D3D12_GPU_DESCRIPTOR_HANDLE sceneGpu =
        descriptorHeap_->GetGPUDescriptorHandleForHeapStart();
    sceneGpu.ptr += static_cast<UINT64>(kLayerCount + frame) *
        descriptorSize_;
    list->SetGraphicsRootDescriptorTable(1, sceneGpu);
    const D3D12_RECT baselineClip = sourceClip ? *sourceClip : clip;
    const int contentWidth = baselineClip.right - baselineClip.left;
    const int contentHeight = baselineClip.bottom - baselineClip.top;
    const int destinationWidth = clip.right - clip.left;
    const int destinationHeight = clip.bottom - clip.top;
    if (contentWidth <= 0 || contentHeight <= 0 || contentWidth > width_ ||
        contentHeight > height_ || destinationWidth <= 0 ||
        destinationHeight <= 0)
      return false;
    std::array<float, 6> inverseTransform{};
    if (!ResolveInverseScreenAffineTransform(
            sourceTransform, &inverseTransform))
      return false;
    const float constants[24]{
        outputColor.mode, outputColor.referenceWhite,
        outputColor.studioRange, outputColor.targetIsSrgb,
        outputColor.targetNeedsLinearComposite,
        sourceIsLinear ? 1.0f : 0.0f,
        sourceScreenAligned ? 1.0f : 0.0f, 0.0f,
        1.0f / static_cast<float>(width_),
        1.0f / static_cast<float>(height_),
        1.0f / static_cast<float>(width_),
        1.0f / static_cast<float>(height_),
        inverseTransform[0], inverseTransform[1], inverseTransform[2],
        sourceTransform.enabled ? 1.0f : 0.0f,
        inverseTransform[3], inverseTransform[4], inverseTransform[5], 0.0f,
        static_cast<float>(baselineClip.left),
        static_cast<float>(baselineClip.top),
        static_cast<float>(contentWidth),
        static_cast<float>(contentHeight)};
    list->SetGraphicsRoot32BitConstants(2, 24, constants, 0);
    D3D12_VIEWPORT viewport{};
    viewport.TopLeftX = static_cast<float>(clip.left);
    viewport.TopLeftY = static_cast<float>(clip.top);
    viewport.Width = static_cast<float>(destinationWidth);
    viewport.Height = static_cast<float>(destinationHeight);
    viewport.MaxDepth = 1.0f;
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &clip);
    list->OMSetRenderTargets(1, &target, FALSE, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->IASetVertexBuffers(0, 0, nullptr);
    list->DrawInstanced(6, 1, 0, 0);
    return true;
  }

  // RecordRegions：聚合 overlay 已先在线性 FP16 层完成。编码 backbuffer 只
  // 做一次 COPY_SOURCE 状态窗口，在其中复制多个互不重叠的小脏矩形。
  bool RecordRegions(
      ID3D12GraphicsCommandList* list, std::size_t frame,
      std::size_t layer, ID3D12Resource* targetResource,
      D3D12_CPU_DESCRIPTOR_HANDLE target, int width, int height,
      const D3D12_RECT* clips, std::size_t clipCount,
      OutputColorTransform outputColor, bool sourceIsLinear = false,
      bool sourceScreenAligned = false,
      const ScreenAffineTransform& sourceTransform = {},
      const D3D12_RECT* sourceClips = nullptr) {
    if (!list || frame >= frameCount_ || layer >= kLayerCount ||
        !textureReady_[layer] || !descriptorHeap_ || !rootSignature_ ||
        !pipeline_ || !linearCompositePipeline_ ||
        width != width_ || height != height_ ||
        !clips || clipCount == 0 || clipCount > 8)
      return false;
    const bool linearSceneComposite = outputColor.mode > 1.5f ||
        outputColor.targetNeedsLinearComposite > 0.5f;
    if (linearSceneComposite && !CaptureTargetRegions(
            list, frame, targetResource, clips, clipCount))
      return false;
    for (std::size_t index = 0; index < clipCount; ++index) {
      if (!RecordCapturedRegion(
              list, frame, layer, target, width, height, clips[index],
              sourceClips ? sourceClips[index] : clips[index],
              outputColor, sourceIsLinear, sourceScreenAligned,
              sourceTransform))
        return false;
    }
    return true;
  }

  // RecordRegionsDirectSrgb：SDR/G22 8-bit backbuffer 可通过同族 sRGB RTV
  // 直接做线性固定功能混合。聚合 FP16 overlay 已是 linear premultiplied，
  // 因此无需复制/采样 scene；output-merger 会自动解码目标并在写回时重新编码。
  bool RecordRegionsDirectSrgb(
      ID3D12GraphicsCommandList* list, std::size_t frame,
      std::size_t layer, D3D12_CPU_DESCRIPTOR_HANDLE srgbTarget,
      int width, int height, const D3D12_RECT* clips, std::size_t clipCount,
      OutputColorTransform outputColor, bool sourceIsLinear = true,
      bool sourceScreenAligned = false,
      const ScreenAffineTransform& sourceTransform = {},
      const D3D12_RECT* sourceClips = nullptr) {
    if (!list || frame >= frameCount_ || layer >= kLayerCount ||
        !textureReady_[layer] || !directSrgbPipeline_ ||
        !clips || clipCount == 0 || clipCount > 8 ||
        width != width_ || height != height_ || srgbTarget.ptr == 0)
      return false;
    outputColor.mode = 0.0f;
    // The RTV is sRGB: it expects *linear* premultiplied RGB and encodes it
    // during the output-merger blend. Software Direct2D text/card layers are
    // BGRA8 containing sRGB bytes (sourceIsLinear=false), so leave this flag
    // set to decode them with L(c) in the pixel shader. The previous 0 made
    // the OM encode already-sRGB RGB a second time, washing red route cards
    // to pink. Linear geometry (sourceIsLinear=true) is left unchanged.
    outputColor.targetIsSrgb = 1.0f;
    outputColor.targetNeedsLinearComposite = 0.0f;
    for (std::size_t index = 0; index < clipCount; ++index) {
      if (!RecordCapturedRegion(
              list, frame, layer, srgbTarget, width, height, clips[index],
              sourceClips ? sourceClips[index] : clips[index],
              outputColor, sourceIsLinear, sourceScreenAligned,
              sourceTransform,
              directSrgbPipeline_))
        return false;
    }
    return true;
  }

  bool SupportsDirectSrgbComposite() const {
    return directSrgbPipeline_ != nullptr;
  }

  void Reset() {
    for (std::size_t frame = 0; frame < kMaximumFrames; ++frame)
      for (std::size_t layer = 0; layer < kLayerCount; ++layer) {
        if (uploads_[frame][layer] && mapped_[frame][layer])

          uploads_[frame][layer]->Unmap(0, nullptr);
        mapped_[frame][layer] = nullptr;
        Release(&uploads_[frame][layer]);
        uploadCapacities_[frame][layer] = 0;
    }
    for (ID3D12Resource*& texture : textures_) Release(&texture);
    for (ID3D12Resource*& texture : sceneTextures_) Release(&texture);
    textureReady_.fill(false);
    sceneReady_.fill(false);
    Release(&geometryRtvHeap_);
    Release(&descriptorHeap_);
    Release(&linearCompositePipeline_);
    Release(&directSrgbPipeline_);
    Release(&linearOverlayPipeline_);
    Release(&pipeline_);
    Release(&rootSignature_);
    Release(&device_);
    targetFormat_ = DXGI_FORMAT_UNKNOWN;
    width_ = 0;
    height_ = 0;
    frameCount_ = 0;
    descriptorSize_ = 0;
  }

 private:
  bool RecordCapturedRegion(
      ID3D12GraphicsCommandList* list, std::size_t frame,
      std::size_t layer, D3D12_CPU_DESCRIPTOR_HANDLE target,
      int width, int height, const D3D12_RECT& clip,
      const D3D12_RECT& sourceClip,
      OutputColorTransform outputColor, bool sourceIsLinear,
      bool sourceScreenAligned,
      const ScreenAffineTransform& sourceTransform,
      ID3D12PipelineState* pipelineOverride = nullptr) {
    if (!list || frame >= frameCount_ || layer >= kLayerCount ||
        !textureReady_[layer] || !descriptorHeap_ || !rootSignature_ ||
        !pipeline_ || !linearCompositePipeline_ ||
        width != width_ || height != height_)
      return false;
    const int contentWidth = sourceClip.right - sourceClip.left;
    const int contentHeight = sourceClip.bottom - sourceClip.top;
    const int destinationWidth = clip.right - clip.left;
    const int destinationHeight = clip.bottom - clip.top;
    if (clip.left < 0 || clip.top < 0 || clip.right > width_ ||
        clip.bottom > height_ || contentWidth <= 0 || contentHeight <= 0 ||
        destinationWidth <= 0 || destinationHeight <= 0)
      return false;
    const bool linearSceneComposite = outputColor.mode > 1.5f ||
        outputColor.targetNeedsLinearComposite > 0.5f;
    ID3D12DescriptorHeap* heaps[] = {descriptorHeap_};
    list->SetDescriptorHeaps(1, heaps);
    list->SetPipelineState(
        pipelineOverride ? pipelineOverride :
        (linearSceneComposite ? linearCompositePipeline_ : pipeline_));
    list->SetGraphicsRootSignature(rootSignature_);
    D3D12_GPU_DESCRIPTOR_HANDLE gpu =
        descriptorHeap_->GetGPUDescriptorHandleForHeapStart();
    gpu.ptr += static_cast<UINT64>(layer) * descriptorSize_;
    list->SetGraphicsRootDescriptorTable(0, gpu);
    D3D12_GPU_DESCRIPTOR_HANDLE sceneGpu =
        descriptorHeap_->GetGPUDescriptorHandleForHeapStart();
    sceneGpu.ptr += static_cast<UINT64>(kLayerCount + frame) * descriptorSize_;
    list->SetGraphicsRootDescriptorTable(1, sceneGpu);
    std::array<float, 6> inverseTransform{};
    if (!ResolveInverseScreenAffineTransform(
            sourceTransform, &inverseTransform))
      return false;
    const float constants[24]{
        outputColor.mode, outputColor.referenceWhite,
        outputColor.studioRange, outputColor.targetIsSrgb,
        outputColor.targetNeedsLinearComposite,
        sourceIsLinear ? 1.0f : 0.0f,
        sourceScreenAligned ? 1.0f : 0.0f, 0.0f,
        1.0f / static_cast<float>(width_),
        1.0f / static_cast<float>(height_),
        1.0f / static_cast<float>(width_),
        1.0f / static_cast<float>(height_),
        inverseTransform[0], inverseTransform[1], inverseTransform[2],
        sourceTransform.enabled ? 1.0f : 0.0f,
        inverseTransform[3], inverseTransform[4], inverseTransform[5], 0.0f,
        static_cast<float>(sourceClip.left),
        static_cast<float>(sourceClip.top),
        static_cast<float>(contentWidth),
        static_cast<float>(contentHeight)};
    list->SetGraphicsRoot32BitConstants(2, 24, constants, 0);
    D3D12_VIEWPORT viewport{};
    viewport.TopLeftX = static_cast<float>(clip.left);
    viewport.TopLeftY = static_cast<float>(clip.top);
    viewport.Width = static_cast<float>(destinationWidth);
    viewport.Height = static_cast<float>(destinationHeight);
    viewport.MaxDepth = 1.0f;
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &clip);
    list->OMSetRenderTargets(1, &target, FALSE, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->IASetVertexBuffers(0, 0, nullptr);
    list->DrawInstanced(6, 1, 0, 0);
    return true;
  }

  // CaptureTargetRegions：PQ 与普通 G22 UNORM 都是非线性目标。一次切到
  // COPY_SOURCE 后可复制多个互不重叠的小区域，再一次性恢复资源状态。
  bool CaptureTargetRegions(ID3D12GraphicsCommandList* list,
                            std::size_t frame,
                            ID3D12Resource* targetResource,
                            const D3D12_RECT* clips,
                            std::size_t clipCount) {
    if (!list || frame >= frameCount_ || !targetResource ||
        !sceneTextures_[frame] || !clips || clipCount == 0 || clipCount > 8)
      return false;
    for (std::size_t index = 0; index < clipCount; ++index) {
      const D3D12_RECT& clip = clips[index];
      if (clip.left < 0 || clip.top < 0 || clip.right > width_ ||
          clip.bottom > height_ || clip.left >= clip.right ||
          clip.top >= clip.bottom)
        return false;
    }
    std::array<D3D12_RESOURCE_BARRIER, 2> before{};
    UINT beforeCount = 0;
    if (sceneReady_[frame]) {
      D3D12_RESOURCE_BARRIER& sceneBarrier = before[beforeCount++];
      sceneBarrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      sceneBarrier.Transition.pResource = sceneTextures_[frame];
      sceneBarrier.Transition.Subresource =
          D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
      sceneBarrier.Transition.StateBefore =
          D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
      sceneBarrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
    }
    D3D12_RESOURCE_BARRIER& targetBarrier = before[beforeCount++];
    targetBarrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    targetBarrier.Transition.pResource = targetResource;
    targetBarrier.Transition.Subresource =
        D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    targetBarrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    targetBarrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    list->ResourceBarrier(beforeCount, before.data());

    D3D12_TEXTURE_COPY_LOCATION destination{};
    destination.pResource = sceneTextures_[frame];
    destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION source{};
    source.pResource = targetResource;
    source.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    for (std::size_t index = 0; index < clipCount; ++index) {
      const D3D12_RECT& clip = clips[index];
      const D3D12_BOX sourceBox{
          static_cast<UINT>(clip.left), static_cast<UINT>(clip.top), 0,
          static_cast<UINT>(clip.right), static_cast<UINT>(clip.bottom), 1};
      list->CopyTextureRegion(
          &destination, static_cast<UINT>(clip.left),
          static_cast<UINT>(clip.top), 0, &source, &sourceBox);
    }

    std::array<D3D12_RESOURCE_BARRIER, 2> after{};
    after[0] = targetBarrier;
    std::swap(after[0].Transition.StateBefore,
              after[0].Transition.StateAfter);
    after[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    after[1].Transition.pResource = sceneTextures_[frame];
    after[1].Transition.Subresource =
        D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    after[1].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    after[1].Transition.StateAfter =
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    list->ResourceBarrier(static_cast<UINT>(after.size()), after.data());
    sceneReady_[frame] = true;
    return true;
  }

  bool CaptureTargetRegion(ID3D12GraphicsCommandList* list,
                           std::size_t frame,
                           ID3D12Resource* targetResource,
                           const D3D12_RECT& clip) {
    return CaptureTargetRegions(list, frame, targetResource, &clip, 1);
  }

  // EnsureUploadCapacity：只在当前 fence 已空闲的命令槽中建立或扩容上传
  // 资源。按实际文字矩形增长并保留映射，避免为每个槽复制全屏容量。
  bool EnsureUploadCapacity(std::size_t frame, std::size_t layer,
                            UINT64 requiredBytes) {
    if (!device_ || frame >= frameCount_ || layer >= kTextLayerCount ||
        requiredBytes == 0)
      return false;
    if (uploads_[frame][layer] && mapped_[frame][layer] &&
        uploadCapacities_[frame][layer] >= requiredBytes)
      return true;
    const UINT64 fullRowPitch =
        (static_cast<UINT64>(width_) * 4u +
         D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u) &
        ~(static_cast<UINT64>(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT) - 1u);
    const UINT64 maximumBytes =
        fullRowPitch * static_cast<UINT64>(height_);
    if (requiredBytes > maximumBytes) return false;
    UINT64 capacity = std::max(
        uploadCapacities_[frame][layer], kMinimumUploadCapacityBytes);
    while (capacity < requiredBytes) {
      if (capacity > maximumBytes / 2u) {
        capacity = maximumBytes;
        break;
      }
      capacity *= 2u;
    }
    capacity = std::min(std::max(capacity, requiredBytes), maximumBytes);

    D3D12_HEAP_PROPERTIES uploadHeap{};
    uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC upload{};
    upload.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    upload.Width = capacity;
    upload.Height = 1;
    upload.DepthOrArraySize = 1;
    upload.MipLevels = 1;
    upload.SampleDesc.Count = 1;
    upload.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* replacement = nullptr;
    std::uint8_t* replacementMapped = nullptr;
    HRESULT result = device_->CreateCommittedResource(
        &uploadHeap, D3D12_HEAP_FLAG_NONE, &upload,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
        __uuidof(ID3D12Resource), reinterpret_cast<void**>(&replacement));
    const D3D12_RANGE noCpuReads{0, 0};
    if (SUCCEEDED(result) && replacement)
      result = replacement->Map(
          0, &noCpuReads, reinterpret_cast<void**>(&replacementMapped));
    else if (SUCCEEDED(result))
      result = E_FAIL;
    if (FAILED(result) || !replacementMapped) {
      Release(&replacement);
      return false;
    }
    if (uploads_[frame][layer] && mapped_[frame][layer])
      uploads_[frame][layer]->Unmap(0, nullptr);
    Release(&uploads_[frame][layer]);
    uploads_[frame][layer] = replacement;
    mapped_[frame][layer] = replacementMapped;
    uploadCapacities_[frame][layer] = capacity;
    return true;
  }

  template <typename Interface>
  static void Release(Interface** value) {
    if (value && *value) {
      (*value)->Release();
      *value = nullptr;
    }
  }

  ID3D12Device* device_ = nullptr;
  ID3D12RootSignature* rootSignature_ = nullptr;
  ID3D12PipelineState* pipeline_ = nullptr;
  ID3D12PipelineState* linearOverlayPipeline_ = nullptr;
  ID3D12PipelineState* directSrgbPipeline_ = nullptr;
  ID3D12PipelineState* linearCompositePipeline_ = nullptr;
  ID3D12DescriptorHeap* descriptorHeap_ = nullptr;
  ID3D12DescriptorHeap* geometryRtvHeap_ = nullptr;
  std::array<ID3D12Resource*, kLayerCount> textures_{};
  std::array<ID3D12Resource*, kMaximumFrames> sceneTextures_{};
  std::array<bool, kLayerCount> textureReady_{};
  std::array<bool, kMaximumFrames> sceneReady_{};
  std::array<std::array<ID3D12Resource*, kLayerCount>, kMaximumFrames>
      uploads_{};
  std::array<std::array<std::uint8_t*, kLayerCount>, kMaximumFrames> mapped_{};
  std::array<std::array<UINT64, kLayerCount>, kMaximumFrames>
      uploadCapacities_{};
  DXGI_FORMAT targetFormat_ = DXGI_FORMAT_UNKNOWN;
  int width_ = 0;
  int height_ = 0;
  std::size_t frameCount_ = 0;
  UINT descriptorSize_ = 0;
  static constexpr UINT64 kMinimumUploadCapacityBytes = 64u * 1024u;
};

}  // namespace crimson_route_gpu_batch
