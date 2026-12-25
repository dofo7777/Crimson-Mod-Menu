#include "cmm_gfx.h"

#include "core/cmm_log.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>
#include <unordered_map>

// 本文件：gfx 绘制目标实现 —— 变换、裁剪、图层不透明度在此折算为实例，绘制保持单次调用。
// This file: the gfx drawing target — transforms, clipping and layer opacity fold into instances here so a
// frame stays a single draw call.

namespace cmm::gfx {
namespace {

// 常驻图像登记表：位图标识到实例的映射。位图创建时登记、析构时移除，因此提供者不会返回悬空指针，
// 也不会因为地址复用而把旧像素交给新位图。
// Registry of resident images: bitmap identity to instance. Bitmaps register on creation and unregister on
// destruction, so the provider never returns a dangling pointer and an address reuse cannot hand old pixels to a new
// bitmap.
std::mutex g_imageRegistryMutex;
std::unordered_map<std::uint64_t, Bitmap*> g_imageRegistry;
// 提供者调用次数：每次向提供者索取像素都计数，测试据此区分“首帧登记”与“每帧重传”。
// Provider invocation count: every pixel request is counted, so a test can tell a first-frame registration apart from
// a per-frame re-upload.
std::atomic<std::uint64_t> g_imageProviderCalls{0};

// 宿主自有位图的提供者：把 CRIMSON_DRAW_IMAGE 的标识解析回位图像素、尺寸、行距与版本。
// 批次只在首次使用某个标识时调用它，之后每帧只有一条命令，因此是一张图登记一次而不是每帧上传。
// Provider for the host's own bitmaps: resolves a CRIMSON_DRAW_IMAGE identity back to pixels, size, stride and
// revision. The batch calls it only the first time an identity is used, so each image is registered once and later
// frames cost one command instead of an upload.
// 返回的像素指针指向本线程的暂存副本而不是位图自身：锁释放后到批次把像素复制进图集之间，另一线程完全可能
// 释放位图，直接返回 Pixels().data() 会让批次的 memcpy 读取悬空内存。暂存副本覆盖整个复制过程，
// 等价于一份拥有所有权的句柄。
// The returned pixel pointer refers to a thread-local staging copy rather than the bitmap itself: between the lock
// release and the batch copying the pixels into the atlas, another thread may release the bitmap, and returning
// Pixels().data() directly would let the batch's memcpy read dangling memory. The staging copy spans the whole
// copy operation, which is equivalent to an ownership handle.
thread_local std::vector<std::uint8_t> g_providerPixelStaging;

bool HostImageProvider(void*, std::uint64_t id, const std::uint8_t** pixels, unsigned* width, unsigned* height,
                       unsigned* stride, std::uint64_t* revision) {
    g_imageProviderCalls.fetch_add(1, std::memory_order_relaxed);
    if (!pixels || !width || !height || !stride || !revision) return false;
    std::lock_guard<std::mutex> lock(g_imageRegistryMutex);
    const auto found = g_imageRegistry.find(id);
    if (found == g_imageRegistry.end() || !found->second) return false;
    const Bitmap* bitmap = found->second;
    // 锁内完成暂存复制：析构在同一把锁下先从登记表移除、再销毁像素向量，因此这里读到的像素必然有效。
    // Stage the copy while holding the lock: destruction erases from the registry under the same lock before the
    // pixel vector is destroyed, so the pixels read here are necessarily alive.
    const auto& source = bitmap->Pixels();
    g_providerPixelStaging.assign(source.begin(), source.end());
    *pixels = g_providerPixelStaging.empty() ? nullptr : g_providerPixelStaging.data();
    *width = bitmap->GetWidth();
    *height = bitmap->GetHeight();
    *stride = bitmap->Stride();
    *revision = bitmap->GetRevision();
    return true;
}

// 画刷不透明度在发射前折进颜色的 alpha：公共命令与私有实例因此看到同一个值，
// 两条路径不会再出现‘公共路淡、私有路全强度’的差别。
// The brush opacity folds into the colour's alpha before emission, so the public command and the private
// instance see the same value and the two routes can no longer disagree.
Color Faded(const Color& color, float brushOpacity) {
    Color faded = color;
    faded.a = std::clamp(faded.a, 0.0f, 1.0f) * std::clamp(brushOpacity, 0.0f, 1.0f);
    return faded;
}

Color Faded(const Brush& brush) { return Faded(brush.GetColor(), brush.GetOpacity()); }

CrimsonColorRGBA Pack(const Color& color, float opacity) {
    const auto channel = [](float value) {
        return static_cast<std::uint8_t>(std::clamp(std::lround(value * 255.0f), 0L, 255L));
    };
    return {channel(color.r), channel(color.g), channel(color.b),
            channel(std::clamp(color.a * opacity, 0.0f, 1.0f))};
}

Rect Intersect(const Rect& left, const Rect& right) {
    return {(std::max)(left.left, right.left), (std::max)(left.top, right.top),
            (std::min)(left.right, right.right), (std::min)(left.bottom, right.bottom)};
}

constexpr float kPi = 3.14159265358979323846f;
// 路径图元的点数上限与批次共用同一个常量，因此宿主路径不会在批次之前被悄悄截断。
// The path point cap is the batch's own constant, so a host path is never silently cut before the batch sees it.
constexpr unsigned kMaxSurfacePathPoints = rendering::GpuDrawBatch::MaxPathPoints;

// 变换后的矩形角点，顺序为左上、右上、右下、左下。
// Transformed rectangle corners in the order top-left, top-right, bottom-right, bottom-left.
void TransformedCorners(const Matrix& matrix, const Rect& rect, Point corners[4]) {
    corners[0] = matrix.Apply(rect.left, rect.top);
    corners[1] = matrix.Apply(rect.right, rect.top);
    corners[2] = matrix.Apply(rect.right, rect.bottom);
    corners[3] = matrix.Apply(rect.left, rect.bottom);
}

// 圆角矩形轮廓：四条边加四段四分之一圆弧，圆弧按当前缩放展平。
// 顶点序列不重复首点：填充按隐式闭合处理，描边靠 closed 补上收尾边。
// Rounded-rectangle outline: four edges plus four quarter arcs flattened against the current scale. The vertex list
// does not repeat its first point: fills close implicitly and a stroke adds the closing edge through closed.
std::vector<Point> RoundedRectOutline(const Rect& rect, float radius, float scale) {
    const float width = rect.Width();
    const float height = rect.Height();
    const float limit = 0.5f * (std::min)(width, height);
    const float r = std::clamp(radius, 0.0f, (std::max)(0.0f, limit));
    if (r <= 0.0f)
        return {{rect.left, rect.top}, {rect.right, rect.top},
                {rect.right, rect.bottom}, {rect.left, rect.bottom}};
    rendering::CubicPath path(scale);
    const float quarter = kPi * 0.5f;
    path.MoveTo({rect.left + r, rect.top});
    path.LineTo({rect.right - r, rect.top});
    path.Arc({rect.right - r, rect.top + r}, r, r, -quarter, quarter);
    path.LineTo({rect.right, rect.bottom - r});
    path.Arc({rect.right - r, rect.bottom - r}, r, r, 0.0f, quarter);
    path.LineTo({rect.left + r, rect.bottom});
    path.Arc({rect.left + r, rect.bottom - r}, r, r, quarter, quarter);
    path.LineTo({rect.left, rect.top + r});
    path.Arc({rect.left + r, rect.top + r}, r, r, kPi, quarter);
    // 末段回到起点，但不重复首点；填充与描边各自闭合。
    // The last leg ends on the start point without repeating it; fills and strokes close on their own.
    return path.Points();
}

// 椭圆轮廓：整圈按容差展平，旋转后的椭圆不再依赖轴对齐椭圆实例。
// Ellipse outline flattened around the whole turn, so a rotated ellipse no longer needs an axis-aligned instance.
std::vector<Point> EllipseOutline(const Point& center, float radiusX, float radiusY, float scale) {
    rendering::CubicPath path(scale);
    path.MoveTo({center.x + radiusX, center.y});
    path.Arc(center, radiusX, radiusY, 0.0f, 2.0f * kPi);
    return path.Points();
}

} // namespace

void Surface::Attach(rendering::GpuDrawBatch* batch, rendering::FontStack* fonts, unsigned width, unsigned height) {
    batch_ = batch;
    fonts_ = fonts;
    width_ = width;
    height_ = height;
    transform_ = {};
    aliased_ = false;
    clips_.clear();
    ellipseClips_.clear();
    layers_.clear();
    opacity_ = 1.0f;
    if (batch_) {
        batch_->SetFonts(fonts);
        batch_->SetAliased(aliased_);
    }
}

void Surface::SetAntialiasMode(bool aliased) noexcept {
    aliased_ = aliased;
    if (batch_) batch_->SetAliased(aliased);
}

void Surface::Detach() {
    batch_ = nullptr;
    fonts_ = nullptr;
    clips_.clear();
    ellipseClips_.clear();
    layers_.clear();
    opacity_ = 1.0f;
}

void Surface::Clear(const Color& color) {
    if (!batch_) return;
    const auto packed = Pack(color, opacity_);
    if (packed.a == 0) return;
    batch_->Shape({0.0f, 0.0f, float(width_), float(height_)}, packed, 0.0f, 0.0f, 0.0f, nullptr);
}

bool Surface::CreateSolidColorBrush(const Color& color, Brush** out) const {
    if (!out) return false;
    auto* brush = new (std::nothrow) Brush;
    if (!brush) return false;
    brush->color_ = color;
    *out = brush;
    return true;
}

bool Surface::CreateLinearGradientBrush(const Color& start, const Color& end, const Point& from, const Point& to,
                                        Brush** out) const {
    if (!out) return false;
    auto* brush = new (std::nothrow) Brush;
    if (!brush) return false;
    brush->gradient_ = true;
    brush->color_ = start;
    brush->end_ = to;
    brush->start_ = from;
    // 渐变终点颜色保存在 color_ 的 alpha 之外，用独立字段记录以保持 SetColor 语义。
    // The stop colour lives beside the solid colour so SetColor keeps its meaning.
    brush->SetEndColor(end);
    *out = brush;
    return true;
}

bool Surface::CreateBitmapFromPixels(const std::uint8_t* pixels, unsigned width, unsigned height, unsigned stride,
                                     Bitmap** out) const {
    if (!out) return false;
    // 入口先清空输出：任何失败路径都不会把野指针交给调用方。
    // Clear the output at the entry so no failure path hands a wild pointer to the caller.
    *out = nullptr;
    if (!pixels || !width || !height) return false;
    // 乘法先提升到 64 位再比较：width * 4u 在 32 位无符号下会先溢出，让超大宽度绕过检查，
    // 随后的 resize 与 memcpy 却按真实尺寸计算，因而越界。
    // Widen before multiplying: width * 4u overflows in 32-bit unsigned and would let an huge width past
    // the check, while the resize and memcpy below use the real size and run out of bounds.
    const std::uint64_t rowBytes = std::uint64_t(width) * 4u;
    const std::uint64_t maxSize = std::numeric_limits<std::size_t>::max();
    if (rowBytes > maxSize || std::uint64_t(height) > maxSize / rowBytes) return false;
    if (std::uint64_t(stride) > maxSize / std::uint64_t(height)) return false;
    if (std::uint64_t(stride) < rowBytes) return false;
    // 单张位图的像素预算：更大的尺寸没有合法用途（界面图集单片就是 2048x2048），却会让下面的 resize 抛出
    // bad_alloc 并穿过渲染与 C API 调用路径。
    // Per-bitmap pixel budget: larger sizes have no legitimate use (one UI atlas slice is 2048x2048 already) and
    // would make the resize below throw bad_alloc across the rendering and C API call path.
    constexpr std::uint64_t kMaxBitmapBytes = 256ull * 1024 * 1024;
    if (rowBytes * std::uint64_t(height) > kMaxBitmapBytes) return false;
    // 单调递增的身份，保证图集登记与地址复用无关。
    // A monotonic identity keeps atlas registration independent of address reuse.
    static std::atomic<std::uint64_t> s_nextBitmapId{1};
    // 注册成功前由带删除器的 unique_ptr 持有：resize 或登记表插入抛出的异常不会让原始 Bitmap* 泄漏。
    // Held by a unique_ptr with a deleter until registration succeeds: an exception from the resize or the
    // registry insert cannot leak the raw Bitmap*.
    BitmapHolder holder(new (std::nothrow) Bitmap);
    if (!holder) return false;
    Bitmap* const bitmap = holder.get();
    try {
        bitmap->id_ = s_nextBitmapId.fetch_add(1, std::memory_order_relaxed);
        bitmap->width_ = width;
        bitmap->height_ = height;
        bitmap->pixels_.resize(size_t(width) * height * 4);
        for (unsigned y = 0; y < height; ++y)
            std::memcpy(bitmap->pixels_.data() + size_t(y) * width * 4, pixels + size_t(y) * stride, size_t(width) * 4);
        bitmap->revision_ = 1;
        // 登记进常驻图像表：打开位图公共路径时，CRIMSON_DRAW_IMAGE 按这个标识取回像素。
        // Register in the resident image table: with the bitmap route open, CRIMSON_DRAW_IMAGE resolves pixels by this
        // identity.
        std::lock_guard<std::mutex> lock(g_imageRegistryMutex);
        g_imageRegistry[bitmap->id_] = bitmap;
    } catch (...) {
        // 分配失败（bad_alloc/length_error）在这里吞掉并报告失败，异常不再穿过渲染或 C API 调用路径；
        // 持有者析构时_release 位图，～Bitmap 会把登记表里可能已存在的项一并移除。
        // Swallow allocation failures (bad_alloc/length_error) here and report failure; the exception no longer
        // crosses the rendering or C API call path. The holder releases the bitmap on destruction and ~Bitmap
        // removes any registry entry that may already exist.
        return false;
    }
    *out = bitmap;
    holder.release();
    return true;
}

Bitmap::~Bitmap() {
    std::lock_guard<std::mutex> lock(g_imageRegistryMutex);
    g_imageRegistry.erase(id_);
}

bool Surface::CreateBitmap(unsigned width, unsigned height, const void* pixels, unsigned pitch, Bitmap** out) const {
    return CreateBitmapFromPixels(static_cast<const std::uint8_t*>(pixels), width, height, pitch, out);
}

bool Surface::CreateBitmapBrush(Bitmap* bitmap, Brush** out) const {
    if (!bitmap || !out) return false;
    auto* brush = new (std::nothrow) Brush;
    if (!brush) return false;
    brush->bitmap_ = bitmap;
    brush->tiled_ = true;
    // 位图画刷默认白色直通染色：位图已携带自身颜色（烘焙染色/预乘材质），kind-6 着色器把实例颜色
    // 的 rgb 乘进 texel，默认黑色会把 rgb 全部归零（量尺空槽渲染成不透黑）。需要染色的调用方显式 SetColor。
    // Bitmap brushes default to a white pass-through tint: the bitmap already carries its own colours
    // (baked tints / premultiplied materials), and the kind-6 shader multiplies the instance colour's rgb
    // into the texel, so the default black would zero rgb entirely (the gauge empty slot rendered opaque
    // black). Callers that want a tint call SetColor explicitly.
    brush->SetColor(Color{1.0f, 1.0f, 1.0f, 1.0f});
    *out = brush;
    return true;
}

bool Surface::CreateLayer(Layer** out) const {
    if (!out) return false;
    auto* layer = new (std::nothrow) Layer;
    if (!layer) return false;
    *out = layer;
    return true;
}

void Surface::FillOpacityMask(Bitmap* bitmap, Brush* brush, int, const Rect& destination, const Rect& source) {
    if (!brush) return;
    FillBitmap(bitmap, destination, source, Faded(*brush));
}

// 位图填充：画刷带位图时按画刷变换平铺，否则绘制单张图。
// Bitmap fill: a brush carrying a bitmap tiles by its transform, otherwise a single image is drawn.
// 平铺在逻辑空间计算，瓦片矩形以逻辑坐标交给 FillBitmap，由它统一施加一次绘制变换（私有路径与
// RouteBitmap 都对 destination 做 TransformRect，约定即逻辑坐标）。此前这里先 TransformRect 再调用
// FillBitmap，变换被施加两次：scale≠1（如 1200p 的 10/9）时所有平铺位图落在 logical×scale² 的位置，
// 坐标越大偏移越大——滑条轨道下方杂散亮条、输入槽斜纹错位的根因。1080p 下变换为单位矩阵所以此前未显形。
// Tiling is computed in LOGICAL space and tile rects are handed to FillBitmap in logical coordinates,
// which applies the draw transform exactly once (both the private path and RouteBitmap TransformRect the
// destination — the convention is logical). This function used to TransformRect first and then call
// FillBitmap, applying the transform twice: at scale≠1 (e.g. 10/9 at 1200p) every tiled bitmap fill landed
// at logical×scale², drifting further the larger the coordinate — the root cause of the stray bars below
// slider tracks and the misplaced input-well diagonals. At 1080p the transform is identity, which is why
// this stayed invisible.
void Surface::FillRectangleBitmap(const Rect& rect, Brush* brush) {
    Bitmap* bitmap = brush->GetBitmap();
    if (!bitmap) return;
    const Matrix& transform = brush->GetTransform();
    const float tileWidth = float(bitmap->GetWidth()) * (std::isfinite(transform.m11) ? transform.m11 : 1.0f);
    const float tileHeight = float(bitmap->GetHeight()) * (std::isfinite(transform.m22) ? transform.m22 : 1.0f);
    if (rect.Empty() || tileWidth < 1.0f || tileHeight < 1.0f) return;
    // 裁剪框以设备空间保存；逆变换回逻辑空间求交。平移+等比缩放下精确；旋转下取四角包围盒（保守偏大），
    // 最终发射仍由批次按设备裁剪框裁剪，采样保持 1:1。
    // Clips are stored in device space; transform the clip back to logical space for intersection. Exact
    // under translation+scale; under rotation a conservative corner bbox (slightly larger) — the batch
    // still clips the emission by the device clip, keeping sampling 1:1.
    Rect logicalClip;
    const Rect* clip = Clips();
    if (clip) {
        if (clip->Empty()) return;
        const Matrix& t = transform_;
        const float det = t.m11 * t.m22 - t.m12 * t.m21;
        if (std::fabs(det) > 1e-12f) {
            const auto toLogical = [&t, det](float u, float v) {
                return Point{((u - t.dx) * t.m22 - (v - t.dy) * t.m21) / det,
                             ((v - t.dy) * t.m11 - (u - t.dx) * t.m12) / det};
            };
            const Point a = toLogical(clip->left, clip->top);
            const Point b = toLogical(clip->right, clip->top);
            const Point c = toLogical(clip->right, clip->bottom);
            const Point d = toLogical(clip->left, clip->bottom);
            logicalClip = {(std::min)((std::min)(a.x, b.x), (std::min)(c.x, d.x)),
                           (std::min)((std::min)(a.y, b.y), (std::min)(c.y, d.y)),
                           (std::max)((std::max)(a.x, b.x), (std::max)(c.x, d.x)),
                           (std::max)((std::max)(a.y, b.y), (std::max)(c.y, d.y))};
            clip = &logicalClip;
        } else {
            // 奇异变换无法逆解：跳过裁剪求交，批次仍会按设备裁剪框裁剪。
            // Singular transform cannot be inverted: skip clip intersection; the batch still clips.
            clip = nullptr;
        }
    }
    const float offsetX = std::fmod(transform.dx, tileWidth);
    const float offsetY = std::fmod(transform.dy, tileHeight);
    const float startX = rect.left + offsetX - (offsetX > 0.0f ? tileWidth : 0.0f);
    const float startY = rect.top + offsetY - (offsetY > 0.0f ? tileHeight : 0.0f);
    const float bmpWidth = float(bitmap->GetWidth());
    const float bmpHeight = float(bitmap->GetHeight());
    // 循环改成「先主体、再检查是否真正前进」：浮点累加在坐标绝对值大而瓦片小时可能不改变 x 或 y，
    // 原来的 for(;;x+=tileWidth) 会因此死循环；超大填充区还会打出天量瓦片，总瓦片数设上限，超出即停止。
    // The loops became "body first, then verify real progress": float accumulation can leave x or y unchanged when
    // the coordinate magnitude is large and the tile small, which made the original for(;;x+=tileWidth) spin
    // forever; a huge fill area would also emit an unbounded tile count, so a total tile cap stops the tiling.
    constexpr std::uint64_t kMaxTiles = 262144;
    std::uint64_t tiles = 0;
    for (float y = startY; y < rect.bottom;) {
        for (float x = startX; x < rect.right;) {
            // 每个瓦片先与填充目标和活动裁剪求交，源矩形按相同比例裁剪以保持 1:1 采样；否则 3px 高的
            // 填充会整块画出 128px 瓦片，溢出到轨道之外并盖住空轨。
            // Intersect every tile with the fill destination and the active clip, clamping the source rect
            // by the same proportion so sampling stays 1:1; otherwise a 3px-tall fill paints whole 128px
            // tiles, spilling far outside the track and covering the empty gauge.
            const float left = (std::max)(x, rect.left);
            const float top = (std::max)(y, rect.top);
            float right = (std::min)(x + tileWidth, rect.right);
            float bottom = (std::min)(y + tileHeight, rect.bottom);
            float emitLeft = left;
            float emitTop = top;
            if (clip) {
                emitLeft = (std::max)(left, clip->left);
                emitTop = (std::max)(top, clip->top);
                right = (std::min)(right, clip->right);
                bottom = (std::min)(bottom, clip->bottom);
            }
            // 空交集跳过发射但仍要推进游标：continue 会跳过下面的进度检查而死循环。
            // An empty intersection skips the emission but must still advance the cursor: a continue would skip
            // the progress check below and spin forever.
            if (right > emitLeft && bottom > emitTop) {
                const Rect tileSource{
                    (emitLeft - x) / tileWidth * bmpWidth,
                    (emitTop - y) / tileHeight * bmpHeight,
                    (right - x) / tileWidth * bmpWidth,
                    (bottom - y) / tileHeight * bmpHeight};
                FillBitmap(bitmap, {emitLeft, emitTop, right, bottom}, tileSource, Faded(*brush));
                if (++tiles > kMaxTiles) return;
            }
            const float nextX = x + tileWidth;
            // 累加不再让 x 增大（精度停滞或溢出）就退出内层循环，而不是永远转下去。
            // If the accumulation no longer increases x (precision stall or overflow), leave the inner loop
            // instead of spinning forever.
            if (!(nextX > x)) break;
            x = nextX;
        }
        const float nextY = y + tileHeight;
        if (!(nextY > y)) break;
        y = nextY;
    }
}

Rect Surface::TransformRect(const Rect& rect) const {
    if (transform_.IsIdentity()) return rect;
    const Point a = transform_.Apply(rect.left, rect.top);
    const Point b = transform_.Apply(rect.right, rect.top);
    const Point c = transform_.Apply(rect.right, rect.bottom);
    const Point d = transform_.Apply(rect.left, rect.bottom);
    return {(std::min)((std::min)(a.x, b.x), (std::min)(c.x, d.x)),
            (std::min)((std::min)(a.y, b.y), (std::min)(c.y, d.y)),
            (std::max)((std::max)(a.x, b.x), (std::max)(c.x, d.x)),
            (std::max)((std::max)(a.y, b.y), (std::max)(c.y, d.y))};
}

void Surface::Emit(const Rect& rect, const Color& color, float kind, float stroke, float radius, const Rect* clip) {
    if (!batch_) return;
    if (clip && clip->Empty()) return;
    // 公共命令路径：图形先按公共类型发射，表达不了的情况在这里计缺口并落到下面的私有发射。
    // Public route: the shape goes out as a public kind first, and anything the command set cannot express is
    // counted here and lands on the private emitter below.
    if (publicRoute_ && RouteShape(rect, color, kind, stroke, radius, clip)) return;
    // 含旋转的变换无法用轴对齐包围框描述，改走三角形的真实角点；其余情况保持原来的记录。
    // A rotating transform cannot be described by an axis-aligned box, so the real corners go out as triangles;
    // every other case records what it recorded before.
    if (rendering::HasRotation(transform_)) {
        EmitRotated(rect, color, kind, stroke, radius, clip);
        return;
    }
    const auto bounds = TransformRect(rect);
    if (bounds.Empty()) return;
    batch_->Shape(bounds, Pack(color, opacity_), kind, stroke, radius, clip);
}

// 旋转下的图形：矩形走两个三角形，圆角矩形与椭圆按容差展平成轮廓后填充或描边。
// Shapes under rotation: a rectangle becomes two triangles, and a rounded rectangle or ellipse flattens into an
// outline that is then filled or stroked.
void Surface::EmitRotated(const Rect& rect, const Color& color, float kind, float stroke, float radius,
                          const Rect* clip) {
    if (!batch_) return;
    if (clip && clip->Empty()) return;
    if (rect.Empty()) return;
    const auto packed = Pack(color, opacity_);
    const float scale = rendering::MatrixScale(transform_);
    const auto strokeDevice = stroke > 0.0f ? stroke : 0.0f;
    if (kind >= 0.5f) {
        // 椭圆（kind 1）：整圈展平后填充或描边。
        // Ellipse (kind 1): flatten the whole turn, then fill or stroke it.
        const Point center{0.5f * (rect.left + rect.right), 0.5f * (rect.top + rect.bottom)};
        auto outline = EllipseOutline(center, 0.5f * rect.Width(), 0.5f * rect.Height(), scale);
        for (auto& point : outline) point = transform_.Apply(point.x, point.y);
        if (!outline.empty()) {
            const auto count = static_cast<unsigned>(outline.size());
            if (strokeDevice > 0.0f) batch_->StrokePath(outline.data(), count, packed, strokeDevice, true, clip);
            else batch_->FillPath(outline.data(), count, packed, clip);
        }
        return;
    }
    if (strokeDevice <= 0.0f && radius <= 0.5f) {
        // 纯矩形：两个三角形正好覆盖旋转后的四个角，与轴对齐快路径的矩形实例像素等价。
        // A plain rectangle: two triangles cover exactly the four rotated corners, pixel-equivalent to the
        // axis-aligned rectangle instance.
        Point corners[4];
        TransformedCorners(transform_, rect, corners);
        batch_->Triangle(corners[0], corners[1], corners[2], packed, clip);
        batch_->Triangle(corners[0], corners[2], corners[3], packed, clip);
        return;
    }
    auto outline = RoundedRectOutline(rect, radius, scale);
    for (auto& point : outline) point = transform_.Apply(point.x, point.y);
    if (outline.empty()) return;
    const auto count = static_cast<unsigned>(outline.size());
    if (strokeDevice > 0.0f) batch_->StrokePath(outline.data(), count, packed, strokeDevice, true, clip);
    else batch_->FillPath(outline.data(), count, packed, clip);
}

void Surface::FillPath(const Point* points, unsigned count, Brush* brush) {
    if (!batch_ || !brush || !points || count < 3 || count > kMaxSurfacePathPoints) return;
    const Rect* clip = Clips();
    if (clip && clip->Empty()) return;
    // 公共命令路径：点集先变换到设备空间，再由公共路径命令走同一套三角化。
    // Public route: the point list is transformed into device space and the public path command runs the same
    // triangulation.
    if (publicRoute_ && RoutePath(points, count, Faded(*brush), 0.0f, false, true)) return;
    // 先变换再三角化：旋转、缩放后的路径按设备坐标一角一角地铺开。
    // Transform first, triangulate second, so a rotated or scaled path lays out corner by corner in device space.
    std::vector<Point> device(count);
    for (unsigned i = 0; i < count; ++i) device[i] = transform_.Apply(points[i].x, points[i].y);
    batch_->FillPath(device.data(), count, Pack(Faded(*brush), opacity_), clip);
}

void Surface::DrawPath(const Point* points, unsigned count, Brush* brush, float stroke, bool closed) {
    if (!batch_ || !brush || !points || count < 2 || count > CRIMSON_DRAW_MAX_STROKE_POINTS) return;
    const Rect* clip = Clips();
    if (clip && clip->Empty()) return;
    // 公共命令路径：描边路径走公共折线描边；闭合折线没有公共参数，计缺口后回退。
    // Public route: a stroke path goes out as the public polyline stroke; a closed polyline has no public parameter,
    // so it counts a gap and falls back.
    if (publicRoute_ && RoutePath(points, count, Faded(*brush), stroke, closed, false)) return;
    std::vector<Point> device(count);
    for (unsigned i = 0; i < count; ++i) device[i] = transform_.Apply(points[i].x, points[i].y);
    batch_->StrokePath(device.data(), count, Pack(Faded(*brush), opacity_), stroke, closed, clip);
}

// 网格填充：直通目标的三角形发射器。与 FillPath 同样的口径 —— 先变换后发射、不透明度折进颜色、
// 裁剪取当前栈顶 —— 之后走与实例批次共用的 kind 8 发射，逐角颜色与逐角 uv 因此两条路线一致。
// Mesh fill: the direct target's triangle emitter. Same contract as FillPath — transform first, emit second,
// opacity folded into the colours, clip taken from the stack top — then the kind 8 emission shared with the
// instance batch runs, so per-corner colours and uvs match on both routes.
bool Surface::FillMesh(const CrimsonDrawCommand& command) {
    // 没有挂批次时与 FillPath 等兄弟方法一样静默跳过，不算失败；数据本身不合法才返回假。
    // With no batch attached this silently skips like the sibling FillPath and friends, which is not a failure;
    // only invalid data returns false.
    if (!batch_) return true;
    if (!command.mesh_vertices || !command.mesh_indices || command.mesh_vertex_count < 3 ||
        command.mesh_vertex_count > CRIMSON_DRAW_MAX_PATH_POINTS || !command.mesh_index_count ||
        command.mesh_index_count % 3 || command.mesh_index_count > CRIMSON_DRAW_MAX_PATH_POINTS * 3u ||
        !command.pixels || !command.pixel_width || !command.pixel_height ||
        std::uint64_t(command.pixel_width) * 4u > command.stride ||
        std::uint64_t(command.stride) * command.pixel_height > command.byte_count) return false;
    for (std::uint32_t i = 0; i < command.mesh_index_count; ++i)
        if (command.mesh_indices[i] >= command.mesh_vertex_count) return false;
    const Rect* clip = Clips();
    // 空裁剪与私有路径一样不发射，但不算失败：实例批次路线对空裁剪也是跳过命令、整批照常接受。
    // An empty clip emits nothing, same as the private path, and is not a failure: the instance-batch route also
    // skips the command under an empty clip and still accepts the batch.
    if (clip && clip->Empty()) return true;
    // 单位变换且不透明度为 1 时顶点数据可直接借用，录制的实例与实例批次路线逐字节相同。
    // With an identity transform and full opacity the vertex data is borrowed as-is, so the recorded instances
    // are byte-identical to the instance-batch route.
    if (transform_.IsIdentity() && opacity_ >= 1.0f)
        return batch_->Mesh(command.mesh_vertices, command.mesh_vertex_count, command.mesh_indices,
                            command.mesh_index_count, command.pixels, command.pixel_width, command.pixel_height,
                            command.stride, clip);
    std::vector<CrimsonDrawMeshVertex> device(command.mesh_vertex_count);
    for (std::uint32_t i = 0; i < command.mesh_vertex_count; ++i) {
        const auto& vertex = command.mesh_vertices[i];
        const Point point = transform_.Apply(vertex.x, vertex.y);
        // 不透明度折进每个角的 alpha：与 Pack 对单色的折算同口径，旋转与缩放只改位置，uv 保持逐角插值。
        // Opacity folds into every corner alpha, the same rule Pack applies to a single colour; rotation and
        // scale only move positions, while uv keeps interpolating per corner.
        const auto alpha = static_cast<std::uint8_t>(
            std::clamp(std::lround(vertex.color.a * opacity_), 0L, 255L));
        device[i] = CrimsonDrawMeshVertex{point.x, point.y,
                                          CrimsonColorRGBA{vertex.color.r, vertex.color.g, vertex.color.b, alpha},
                                          vertex.u, vertex.v};
    }
    return batch_->Mesh(device.data(), command.mesh_vertex_count, command.mesh_indices, command.mesh_index_count,
                        command.pixels, command.pixel_width, command.pixel_height, command.stride, clip);
}

bool Surface::Submit(const CrimsonDrawCommand* commands, unsigned count) {
    if (!batch_ || !commands || !count) return false;
    // 每次提交前重申宿主自有位图的提供者：模组提交会在 API 入口换成另一份提供者，宿主路径不能依赖上一次的状态。
    // Re-assert the host bitmap provider before every submission: a mod submission swaps in a different provider at
    // the API entry, so the host path cannot rely on whatever provider was left behind.
    batch_->SetImageProvider(&HostImageProvider, nullptr);
    return batch_->Append(commands, count);
}

bool Surface::SubmitWithProvider(const CrimsonDrawCommand* commands, unsigned count,
                                 rendering::GpuDrawBatch::ImageProvider provider, void* context) {
    if (!batch_ || !commands || !count) return false;
    batch_->SetImageProvider(provider, context);
    // 模组命令按绘制目标的当前基线解释：直通路线在 BeginDrawState 取目标变换作基线、私有发射器把变换与
    // 不透明度烘进实例，委托进批次的命令必须看到同样的基线，否则菜单位口变换下的自绘行/自绘页内容会落错
    // 位置、菜单淡入淡出的不透明度也会丢失。批次自身的变换与不透明度在 Begin 时复位、此后只由 Append 内的
    // 状态命令改变；宿主公共路线提交的命令已把设备空间坐标烘进命令本身、依赖批次基线为单位变换，因此这里
    // 把批次基线保存并在提交后恢复，两条路线互不干扰，模组漏弹的变换也随恢复一并回卷（与直通路线
    // EndDrawState 回卷同口径）。
    // Mod commands are interpreted against the drawing target's current baseline: the direct route captures the
    // target transform in BeginDrawState and its private emitters bake transform and opacity into the instances,
    // so commands delegated into the batch must see the same baseline — otherwise custom-row/page content under
    // the menu viewport transform lands in the wrong place and the menu fade opacity is lost. The batch's own
    // transform and opacity reset at Begin and afterwards change only through state commands inside Append; host
    // public-route submissions carry pre-baked device-space coordinates and rely on an identity batch baseline,
    // so the batch baseline is saved here and restored after the submission. The two routes never interfere, and
    // a transform a mod forgot to pop unwinds with the restore, matching the direct route's EndDrawState unwind.
    const Matrix savedTransform = batch_->CurrentTransform();
    const float savedOpacity = batch_->CurrentOpacity();
    batch_->SetTransform(transform_);
    batch_->SetOpacity(opacity_);
    const bool accepted = batch_->AppendSubmission(commands, count);
    batch_->SetTransform(savedTransform);
    batch_->SetOpacity(savedOpacity);
    return accepted;
}

void Surface::SetImageProvider(rendering::GpuDrawBatch::ImageProvider provider, void* context) {
    if (batch_) batch_->SetImageProvider(provider, context);
}

// 公共命令路径的兼容开关；原子量让诊断线程也能读取而不影响帧线程。
// The compatibility switch for the public route; an atomic lets a diagnostic thread read it without disturbing the
// frame thread.
std::atomic<bool> g_publicRouteEnabled{true};

void Surface::SetPublicRouteEnabled(bool enabled) noexcept {
    g_publicRouteEnabled.store(enabled, std::memory_order_relaxed);
}

bool Surface::PublicRouteEnabled() noexcept {
    return g_publicRouteEnabled.load(std::memory_order_relaxed);
}

// 文字路径开关；默认关闭，公共文字命令逐行自行排版，与宿主排版器的结果并不逐点相同。
// The text route switch; it defaults to off because the public text command lays lines out itself and its result is
// not point-for-point identical to the host layout engine's.
std::atomic<bool> g_publicRouteText{false};

void Surface::SetPublicRouteText(bool enabled) noexcept {
    g_publicRouteText.store(enabled, std::memory_order_relaxed);
}

bool Surface::PublicRouteText() noexcept {
    return g_publicRouteText.load(std::memory_order_relaxed);
}

std::uint64_t Surface::ImageProviderCalls() noexcept {
    return g_imageProviderCalls.load(std::memory_order_relaxed);
}

// 常驻图像命令的发射器：按位图标识绘制，源矩形、乘算色与不透明度都显式给出。
// 乘算色取 alpha 为 255 的颜色、不透明度单独给出，这样批次算出的实例颜色与私有 Pack 逐位相同；
// 退化源矩形、旋转变换与登记表里没有的标识都回退私有路径，避免出现画法不同的静默变化。
// Emitter for the resident image command: draws by bitmap identity with an explicit source box, tint and opacity.
// The tint carries alpha 255 and the opacity travels separately, so the instance colour the batch computes is byte
// for byte the private Pack result; a degenerate source box, a rotated transform and an identity missing from the
// registry all fall back to the private path instead of silently changing how the draw looks.
bool Surface::RouteBitmap(Bitmap* bitmap, const Rect& destination, const Rect& source, const Color& tint) {
    if (!bitmap) {
        CountGap(&PublicRouteStats::gapBitmap);
        return false;
    }
    if (rendering::HasRotation(transform_)) {
        // 私有路径按真实四个角发射，公共图像命令没有角点字段。
        // The private path emits the real four corners; the public image command has no corner fields.
        CountGap(&PublicRouteStats::gapBitmap);
        return false;
    }
    if (!(source.right > source.left) || !(source.bottom > source.top)) {
        // 退化源矩形在私有路径里是零面积 uv，公共命令却按整张图像处理。
        // A degenerate source box is a zero-area uv on the private path but means the whole image to the command.
        CountGap(&PublicRouteStats::gapBitmap);
        return false;
    }
    const auto bounds = TransformRect(destination);
    if (bounds.Empty()) {
        // 空包围框不能发成命令（类型检查要求左小于右、上小于下），回退私有路径：私有路径 এখানেই把位图登记进图集，
        // 回退能让两条路径的登记顺序一致，图集 uv 因此不会错位。
        // An empty box cannot be emitted (validation requires left < right and top < bottom), so fall back: the
        // private path still registers the bitmap into the atlas here, which keeps the registration order — and
        // therefore the atlas uvs — identical between the two paths.
        return false;
    }
    {
        // 提交前自查登记表：标识解析不了会让整批返回 0，与其中毒整批不如回退私有路径。
        // Check the registry before submitting: an unresolvable identity fails the whole batch, so fall back to the
        // private path rather than poisoning it.
        std::lock_guard<std::mutex> lock(g_imageRegistryMutex);
        if (g_imageRegistry.find(bitmap->GetId()) == g_imageRegistry.end()) {
            CountGap(&PublicRouteStats::gapBitmap);
            return false;
        }
    }
    // 没有活动裁剪时私有路径用整个绘制面裁剪，公共命令没有裁剪字段，因此用一对状态命令补上同样的框。
    // With no active clip the private path clips to the whole surface while the command has no clip field, so a pair
    // of state commands supplies the same box.
    const bool unclipped = Clips() == nullptr;
    if (unclipped) {
        CrimsonDrawCommand push{};
        push.kind = CRIMSON_DRAW_STATE_CLIP;
        push.left = 0.0f;
        push.top = 0.0f;
        push.right = float(width_);
        push.bottom = float(height_);
        // 推入失败就不再发图像命令：批次已拒绝本帧，继续提交只会让裁剪状态更乱。
        // If the push fails, do not send the image command either: the batch has already refused this frame, and
        // submitting further would only desynchronize the clip state further.
        if (!Submit(&push, 1)) return false;
        if (routeStats_) ++routeStats_->clips;
    }
    const auto solid = Pack(tint, 1.0f);
    CrimsonDrawCommand command{};
    command.kind = CRIMSON_DRAW_IMAGE;
    command.image_id = bitmap->GetId();
    command.left = bounds.left;
    command.top = bounds.top;
    command.right = bounds.right;
    command.bottom = bounds.bottom;
    command.source_left = source.left;
    command.source_top = source.top;
    command.source_right = source.right;
    command.source_bottom = source.bottom;
    command.tint = CrimsonColorRGBA{solid.r, solid.g, solid.b, 255};
    command.image_opacity = std::clamp(tint.a * opacity_, 0.0f, 1.0f);
    // 统计只在提交成功后累加；弹出仍然无条件执行，把前面成功的推入配平。
    // Counters only accumulate after a successful submit; the pop still runs unconditionally to pair with the push
    // that succeeded earlier.
    const bool accepted = Submit(&command, 1);
    if (accepted && routeStats_) {
        ++routeStats_->commands;
        ++routeStats_->images;
    }
    if (unclipped) {
        CrimsonDrawCommand pop{};
        pop.kind = CRIMSON_DRAW_STATE_POP;
        if (routeStats_) ++routeStats_->clips;
        Submit(&pop, 1);
    }
    return accepted;
}


// 公共文字命令的发射器：把已排版的文本重新交给公共文字命令，由它按行排版。
// 返回真表示这次绘制已经由公共命令发出，返回假表示命令集表达不了，调用方回退到私有排版发射。
// Emitter for the public text command: it hands the already laid-out text back to the public text command, which lays
// the lines out itself. A true result means the draw went out as a command and a false result means the command set
// cannot express it, so the caller falls back to the private layout emitter.
bool Surface::RouteText(const Point& origin, const TextLayoutView* layout, const Color& color, int decoration,
                        const TextStyleEx* ex) {
    if (!layout || layout->Source().empty() || (decoration & ~1)) {
        CountGap(&PublicRouteStats::gapText);
        return false;
    }
    // 保留原排版框，显式行距或非等比变换由已有的布局绘制路径处理。
    // Keep the original layout box. Explicit line spacing and nonuniform transforms use the existing layout draw.
    const auto& sourceStyle = layout->sourceStyle_;
    const float width = layout->sourceWidth_;
    const float height = layout->sourceHeight_;
    if (width <= 0.f || height <= 0.f || sourceStyle.lineHeight != 0.f ||
        sourceStyle.baseline != 0.f || transform_.m11 <= 0.f ||
        transform_.m11 != transform_.m22 || transform_.m12 != 0.f || transform_.m21 != 0.f) {
        CountGap(&PublicRouteStats::gapText);
        return false;
    }
    const auto packed = Pack(color, 1.f);
    CrimsonDrawTextParams params{};
    params.struct_size = sizeof(CrimsonDrawTextParams);
    params.font_size = sourceStyle.size;
    params.text_alignment = sourceStyle.align == TextAlign::Center ? 1 :
                           sourceStyle.align == TextAlign::Trailing ? 2 : 0;
    params.paragraph_alignment = sourceStyle.paragraph == ParagraphAlign::Center ? 1 :
                                sourceStyle.paragraph == ParagraphAlign::Far ? 2 : 0;
    params.no_wrap = sourceStyle.wrap == TextWrap::None;
    params.color = &packed;
    params.shadowed = (decoration & 1) ? 1 : 0;
    if (ex) {
        params.bold = ex->bold ? 1 : 0;
        params.stroke_width = ex->strokeWidth;
        params.stroke_color = ex->strokeColor;
    }
    CrimsonDrawCommand command{};
    command.kind = CRIMSON_DRAW_TEXT_WIDE;
    command.left = origin.x;
    command.top = origin.y;
    command.right = command.left + width;
    command.bottom = command.top + height;
    command.color = packed;
    command.wide = layout->Source().c_str();
    command.text_style = &params;
    if (routeStats_) {
        ++routeStats_->commands;
        ++routeStats_->texts;
    }
    return SubmitWithProvider(&command, 1, &HostImageProvider, nullptr);
}

// 公共命令路径的开关与统计。页面自行持有统计对象，逐帧从零开始，因此每帧的数字只描述这一页。
// The public route switch and its counters. A page owns the counter object and starts from zero every frame, so the
// numbers describe that page alone.
void Surface::BeginPublicRoute(PublicRouteStats* stats) {
    if (publicRoute_ || !PublicRouteEnabled()) return;
    publicRoute_ = true;
    routeStats_ = stats ? stats : &localRouteStats_;
    *routeStats_ = PublicRouteStats{};
}

void Surface::EndPublicRoute() {
    publicRoute_ = false;
    routeStats_ = nullptr;
}

const PublicRouteStats& Surface::RouteStats() const noexcept {
    return routeStats_ ? *routeStats_ : emptyRouteStats_;
}

PublicRouteScope::PublicRouteScope(Surface* surface, PublicRouteStats* stats) : surface_(surface) {
    if (surface_) surface_->BeginPublicRoute(stats);
}

PublicRouteScope::~PublicRouteScope() {
    if (surface_) surface_->EndPublicRoute();
}

void Surface::CountGap(unsigned PublicRouteStats::*counter) {
    if (!routeStats_) return;
    ++routeStats_->gaps;
    ++(routeStats_->*counter);
}

// 公共命令路径的图形发射：类型、描边与圆角按公共枚举一一对应，得到与私有 Shape 相同的实例。
// 表达不了的情况在此计数并返回假，由调用方回退，外观因此不变。
// Shape emission on the public route: the kind, stroke and radius map one for one onto the public enum and produce
// the instance the private Shape call would. Anything the command set cannot express is counted here and reported as
// false so the caller falls back, which leaves the look untouched.
bool Surface::RouteShape(const Rect& rect, const Color& color, float kind, float stroke, float radius,
                         const Rect* clip) {
    // 空裁剪与空矩形在私有路径上本来就不发射，这里既不发命令也不算缺口。
    // An empty clip or an empty rectangle emits nothing on the private path, so nothing is sent here and no gap is
    // counted either.
    if (clip && clip->Empty()) return true;
    // 旋转变换要靠三角形与展平后的路径表达，公共命令没有等价图元。
    // A rotated transform needs triangles and flattened paths, which no public command expresses.
    if (rendering::HasRotation(transform_)) {
        CountGap(&PublicRouteStats::gapShape);
        return false;
    }
    const auto bounds = TransformRect(rect);
    if (bounds.Empty()) return true;
    CrimsonDrawCommand command{};
    command.left = bounds.left;
    command.top = bounds.top;
    command.right = bounds.right;
    command.bottom = bounds.bottom;
    command.color = Pack(color, opacity_);
    if (kind >= 0.5f) {
        // 椭圆按包围框描述，填充与描边分成两个类型。
        // An ellipse is described by its box, with separate fill and stroke types.
        if (stroke > 0.0f) {
            command.kind = CRIMSON_DRAW_ELLIPSE;
            command.stroke_width = stroke;
        } else {
            command.kind = CRIMSON_DRAW_FILL_ELLIPSE;
        }
    } else if (radius > 0.0f) {
        // 公共命令把圆角半径限制到半宽半高，私有路径原样下发；超过上限时两者记录不同，回退保持原样。
        // The command clamps the radius to half the shorter side while the private path sends it unchanged, so a
        // radius above that bound records a different value and falls back to keep the original look.
        if (radius > 0.5f * (std::min)(bounds.Width(), bounds.Height())) {
            CountGap(&PublicRouteStats::gapShape);
            return false;
        }
        command.kind = stroke > 0.0f ? CRIMSON_DRAW_ROUNDED_RECT : CRIMSON_DRAW_FILL_ROUNDED_RECT;
        command.stroke_width = stroke > 0.0f ? stroke : 0.0f;
        command.radius = radius;
    } else if (stroke > 0.0f) {
        command.kind = CRIMSON_DRAW_RECT;
        command.stroke_width = stroke;
    } else {
        command.kind = CRIMSON_DRAW_FILL_RECT;
    }
    // 提交结果原样返回：失败时调用方执行私有回退，统计只在成功后累加，避免已拒绝的命令还占着计数。
    // Return the submit result verbatim: on failure the caller takes the private fallback, and the counters only
    // accumulate after success so a refused command does not keep its count.
    if (!Submit(&command, 1)) return false;
    if (routeStats_) {
        ++routeStats_->commands;
        ++routeStats_->shapes;
    }
    return true;
}

// 直线两端点已经过变换，公共命令用同样的两点作包围框，与私有 Shape 记录完全一致。
// The endpoints are already transformed and the command reuses them as its box, recording exactly what the private
// Shape call records.
bool Surface::RouteLine(const Point& a, const Point& b, const Color& color, float stroke) {
    // 公共命令把零描边折算成一像素，私有路径原样下发，两者只在正描边下一致。
    // The command turns a zero stroke into one pixel while the private path sends it unchanged, so only a positive
    // stroke matches.
    if (stroke <= 0.0f) {
        CountGap(&PublicRouteStats::gapShape);
        return false;
    }
    CrimsonDrawCommand command{};
    command.kind = CRIMSON_DRAW_LINE;
    command.left = a.x;
    command.top = a.y;
    command.right = b.x;
    command.bottom = b.y;
    command.stroke_width = stroke;
    command.color = Pack(color, opacity_);
    // 提交结果原样返回：失败时调用方执行私有回退，统计只在成功后累加。
    // Return the submit result verbatim: on failure the caller takes the private fallback, and the counters only
    // accumulate after success.
    if (!Submit(&command, 1)) return false;
    if (routeStats_) {
        ++routeStats_->commands;
        ++routeStats_->shapes;
    }
    return true;
}

// 双色渐变：私有路径与公共命令都落到同一个 Gradient 发射器，实例逐字节相同。
// Two-stop gradient: the private path and the public command both reach the same Gradient emitter, so the instance
// is byte for byte the same.
bool Surface::RouteGradient(const Rect& rect, const Color& start, const Color& end, bool vertical) {
    const auto bounds = TransformRect(rect);
    if (bounds.Empty()) return true;
    CrimsonDrawCommand command{};
    command.kind = CRIMSON_DRAW_FILL_RECT_GRADIENT;
    command.left = bounds.left;
    command.top = bounds.top;
    command.right = bounds.right;
    command.bottom = bounds.bottom;
    command.color = Pack(start, opacity_);
    command.color_secondary = Pack(end, opacity_);
    command.gradient_vertical = vertical ? 1.0f : 0.0f;
    if (!Submit(&command, 1)) return false;
    if (routeStats_) {
        ++routeStats_->commands;
        ++routeStats_->shapes;
    }
    return true;
}

// 矩形填充按画刷种类分流：纯色走图形发射，渐变按停靠点逐段发射，位图画刷没有公共表达。
// A rectangle fill branches on the brush: a solid colour takes the shape emitter, a gradient emits one span per stop
// pair, and a bitmap brush has no public expression.
bool Surface::RouteFillRectangle(const Rect& rect, Brush* brush) {
    if (brush->GetBitmap()) {
        // 位图画刷按画刷变换平铺；这里不计数也不发射，回退后由 FillRectangleBitmap 逐块调用 FillBitmap，
        // 每一块在 FillBitmap 里单独决定走 CRIMSON_DRAW_IMAGE 还是私有路径。
        // A bitmap brush tiles through its transform; nothing is counted or emitted here. The fallback lets
        // FillRectangleBitmap call FillBitmap tile by tile, and each tile decides in FillBitmap whether it goes out as
        // CRIMSON_DRAW_IMAGE or stays on the private path.
        return false;
    }
    if (!brush->IsGradient()) return RouteShape(rect, Faded(*brush), 0.0f, 0.0f, 0.0f, Clips());
    const auto& stops = brush->Stops();
    // 少于两个停靠点的渐变画刷等价于起点到终点色的线性渐变。
    // A gradient brush with fewer than two stops equals the two-stop span from its start colour to its end colour.
    if (stops.size() < 2) return RouteGradient(rect, Faded(*brush), Faded(brush->EndColor(), brush->GetOpacity()), brush->Vertical());
    // 多段渐变：与私有路径一样逐段线性插值，每段一条公共渐变命令。
    // A multi-stop gradient interpolates span by span like the private path, one public gradient command per span.
    const auto bounds = TransformRect(rect);
    const bool vertical = brush->Vertical();
    const float span = vertical ? bounds.Height() : bounds.Width();
    for (std::size_t i = 0; i + 1 < stops.size(); ++i) {
        const float t0 = std::clamp(stops[i].offset, 0.0f, 1.0f);
        const float t1 = std::clamp(stops[i + 1].offset, 0.0f, 1.0f);
        if (t1 <= t0 || span <= 0.0f) continue;
        Rect part = bounds;
        if (vertical) {
            part.top = bounds.top + span * t0;
            part.bottom = bounds.top + span * t1;
        } else {
            part.left = bounds.left + span * t0;
            part.right = bounds.left + span * t1;
        }
        if (part.Empty()) continue;
        CrimsonDrawCommand command{};
        command.kind = CRIMSON_DRAW_FILL_RECT_GRADIENT;
        command.left = part.left;
        command.top = part.top;
        command.right = part.right;
        command.bottom = part.bottom;
        command.color = Pack(Faded(stops[i].color, brush->GetOpacity()), opacity_);
        command.color_secondary = Pack(Faded(stops[i + 1].color, brush->GetOpacity()), opacity_);
        command.gradient_vertical = vertical ? 1.0f : 0.0f;
        // 任一段提交失败就整段回退私有路径：批次已拒绝本帧，继续发剩余分段只会让记录更乱。
        // If any span fails to submit, fall back to the private path for the whole rectangle: the batch has
        // already refused this frame, and sending the remaining spans would only desynchronize the record further.
        if (!Submit(&command, 1)) return false;
        if (routeStats_) {
            ++routeStats_->commands;
            ++routeStats_->shapes;
        }
    }
    return true;
}

// 路径：点集先按当前变换落到设备空间，再交给公共路径命令，与私有发射走同一个三角化与描边展开。
// 闭合折线、负描边、相邻重复点与首尾闭合点都由公共命令自行处理成别的记录，因此这些情况回退。
// Paths: the point list is transformed into device space and handed to the public path command, which takes the same
// triangulation and stroke expansion as the private emitter. A closed polyline, a negative stroke, adjacent
// duplicate points and a repeated closing point all record something different in the command path, so they fall
// back.
bool Surface::RoutePath(const Point* points, unsigned count, const Color& color, float stroke, bool closed,
                        bool fill) {
    if (closed) {
        CountGap(&PublicRouteStats::gapShape);
        return false;
    }
    if (stroke < 0.0f) {
        CountGap(&PublicRouteStats::gapShape);
        return false;
    }
    std::vector<CrimsonPathPoint> device(count);
    float left = 0.0f, top = 0.0f, right = 0.0f, bottom = 0.0f;
    for (unsigned i = 0; i < count; ++i) {
        const Point point = transform_.Apply(points[i].x, points[i].y);
        if (!std::isfinite(point.x) || !std::isfinite(point.y)) {
            CountGap(&PublicRouteStats::gapShape);
            return false;
        }
        device[i] = {point.x, point.y};
        if (i == 0) {
            left = right = point.x;
            top = bottom = point.y;
        } else {
            // 公共路径命令会丢掉相邻重复点，重复点因此改变实例列表。
            // The public path command drops adjacent duplicates, so a repeated point changes the instance list.
            if (device[i - 1].x == point.x && device[i - 1].y == point.y) {
                CountGap(&PublicRouteStats::gapShape);
                return false;
            }
            left = (std::min)(left, point.x);
            top = (std::min)(top, point.y);
            right = (std::max)(right, point.x);
            bottom = (std::max)(bottom, point.y);
        }
    }
    // 填充路径自动闭合，首尾重复点在公共命令里被去掉，私有路径则多出零长度边。
    // A fill closes implicitly and the command drops a repeated closing point, while the private path adds a
    // zero-length edge.
    if (fill && count > 1 && device[0].x == device[count - 1].x && device[0].y == device[count - 1].y) {
        CountGap(&PublicRouteStats::gapShape);
        return false;
    }
    CrimsonDrawCommand command{};
    command.kind = fill ? CRIMSON_DRAW_PATH_FILL : CRIMSON_DRAW_PATH_STROKE;
    command.left = left;
    command.top = top;
    command.right = right;
    command.bottom = bottom;
    command.stroke_width = fill ? 0.0f : stroke;
    command.color = Pack(color, opacity_);
    command.path_points = device.data();
    command.path_point_count = count;
    if (!Submit(&command, 1)) return false;
    if (routeStats_) {
        ++routeStats_->commands;
        ++routeStats_->shapes;
    }
    return true;
}

// 裁剪栈：公共命令里的裁剪状态与私有 clips_ 栈同步压入弹出，因此回退绘制与公共命令看到同一个裁剪框。
// The clip stack: the public clip state is pushed and popped together with the private clips_ stack, so a fallback
// draw and the public commands see the same box.
bool Surface::RoutePushClip(const Rect& rect) {
    const auto bounds = TransformRect(rect);
    CrimsonDrawCommand command{};
    command.kind = CRIMSON_DRAW_STATE_CLIP;
    command.left = bounds.left;
    command.top = bounds.top;
    command.right = bounds.right;
    command.bottom = bounds.bottom;
    if (routeStats_) ++routeStats_->clips;
    return Submit(&command, 1);
}

void Surface::RoutePopClip() {
    CrimsonDrawCommand command{};
    command.kind = CRIMSON_DRAW_STATE_POP;
    if (routeStats_) ++routeStats_->clips;
    Submit(&command, 1);
}

bool Surface::RoutePushEllipseClip(const Rect& rect) {
    const auto bounds = TransformRect(rect);
    CrimsonDrawCommand command{};
    command.kind = CRIMSON_DRAW_STATE_CLIP_ELLIPSE;
    command.left = bounds.left;
    command.top = bounds.top;
    command.right = bounds.right;
    command.bottom = bounds.bottom;
    if (routeStats_) ++routeStats_->clips;
    return Submit(&command, 1);
}

void Surface::FillRectangle(const Rect& rect, Brush* brush) {
    if (!brush) return;
    // 公共命令路径：纯色、渐变与位图画刷分别按公共能力分流，位图画刷计缺口后回退。
    // Public route: solid colours, gradients and bitmap brushes branch on what the command set offers, and a bitmap
    // brush counts a gap before falling back.
    if (publicRoute_ && RouteFillRectangle(rect, brush)) return;
    if (brush->GetBitmap()) {
        FillRectangleBitmap(rect, brush);
        return;
    }
    if (brush->IsGradient()) {
        const auto& stops = brush->Stops();
        if (stops.size() >= 2) {
            // 多段渐变：逐段线性插值，区间与停靠点偏移一致。
            // Piecewise gradient: interpolate each span between consecutive stops.
            const auto bounds = TransformRect(rect);
            const bool vertical = brush->Vertical();
            const float span = vertical ? bounds.Height() : bounds.Width();
            for (std::size_t i = 0; i + 1 < stops.size(); ++i) {
                const float t0 = std::clamp(stops[i].offset, 0.0f, 1.0f);
                const float t1 = std::clamp(stops[i + 1].offset, 0.0f, 1.0f);
                if (t1 <= t0 || span <= 0.0f) continue;
                Rect part = bounds;
                if (vertical) {
                    part.top = bounds.top + span * t0;
                    part.bottom = bounds.top + span * t1;
                } else {
                    part.left = bounds.left + span * t0;
                    part.right = bounds.left + span * t1;
                }
                if (part.Empty()) continue;
                batch_->Gradient(part.left, part.top, part.right, part.bottom,
                                 Pack(Faded(stops[i].color, brush->GetOpacity()), opacity_), Pack(Faded(stops[i + 1].color, brush->GetOpacity()), opacity_), vertical);
            }
            return;
        }
        FillGradient(rect, Faded(*brush), Faded(brush->EndColor(), brush->GetOpacity()), brush->Vertical());
        return;
    }
    Emit(rect, Faded(*brush), 0.0f, 0.0f, 0.0f, Clips());
}

void Surface::DrawRectangle(const Rect& rect, Brush* brush, float stroke) {
    if (!brush) return;
    Emit(rect, Faded(*brush), 0.0f, stroke, 0.0f, Clips());
}

void Surface::FillRoundedRectangle(const RoundedRect& shape, Brush* brush) {
    if (!brush) return;
    Emit(shape.rect, Faded(*brush), 0.0f, 0.0f, shape.radiusX, Clips());
}

void Surface::DrawRoundedRectangle(const RoundedRect& shape, Brush* brush, float stroke) {
    if (!brush) return;
    Emit(shape.rect, Faded(*brush), 0.0f, stroke, shape.radiusX, Clips());
}

void Surface::FillEllipse(const Ellipse& shape, Brush* brush) {
    if (!brush) return;
    const Rect bounds{shape.center.x - shape.radiusX, shape.center.y - shape.radiusY,
                      shape.center.x + shape.radiusX, shape.center.y + shape.radiusY};
    Emit(bounds, Faded(*brush), 1.0f, 0.0f, 0.0f, Clips());
}

void Surface::DrawEllipse(const Ellipse& shape, Brush* brush, float stroke) {
    if (!brush) return;
    const Rect bounds{shape.center.x - shape.radiusX, shape.center.y - shape.radiusY,
                      shape.center.x + shape.radiusX, shape.center.y + shape.radiusY};
    Emit(bounds, Faded(*brush), 1.0f, stroke, 0.0f, Clips());
}

void Surface::DrawLine(const Point& from, const Point& to, Brush* brush, float stroke) {
    if (!brush || !batch_) return;
    const Point a = transform_.Apply(from.x, from.y);
    const Point b = transform_.Apply(to.x, to.y);
    // 公共命令路径：两端点已落在设备空间，公共直线命令用同样的两点作包围框。
    // Public route: the endpoints already sit in device space and the public line command reuses them as its box.
    if (publicRoute_ && RouteLine(a, b, Faded(*brush), stroke)) return;
    batch_->Shape({a.x, a.y, b.x, b.y}, Pack(Faded(*brush), opacity_), 2.0f, stroke, 0.0f, Clips());
}

void Surface::FillGradient(const Rect& rect, const Color& start, const Color& end, bool vertical) {
    if (!batch_) return;
    // 公共命令路径：双色矩形渐变与公共渐变命令落到同一个发射器。
    // Public route: a two-stop rectangle gradient reaches the same emitter as the public gradient command.
    if (publicRoute_ && RouteGradient(rect, start, end, vertical)) return;
    const auto bounds = TransformRect(rect);
    if (bounds.Empty()) return;
    batch_->Gradient(bounds.left, bounds.top, bounds.right, bounds.bottom,
                     Pack(start, opacity_), Pack(end, opacity_), vertical);
}

void Surface::DrawBitmap(Bitmap* bitmap, const Rect& destination, float opacity) {
    if (!bitmap) return;
    DrawBitmap(bitmap, destination,
               {0.0f, 0.0f, float(bitmap->GetWidth()), float(bitmap->GetHeight())}, opacity);
}

void Surface::DrawBitmap(Bitmap* bitmap, const Rect& destination, const Rect& source, float opacity) {
    if (!bitmap) return;
    FillBitmap(bitmap, destination, source, {1.0f, 1.0f, 1.0f, opacity});
}

void Surface::FillBitmap(Bitmap* bitmap, const Rect& destination, const Rect& source, const Color& tint) {
    if (!batch_ || !bitmap) return;
    // 公共命令路径：位图先交给常驻图像命令；表达不了（旋转、退化源矩形、标识未登记）时 RouteBitmap 已计缺口，
    // 这里直接走私有路径，外观看不出差别。
    // Public route: bitmaps go to the resident image command first; when it cannot express the draw (rotation, a
    // degenerate source box, an unregistered identity) RouteBitmap has already counted the gap and this falls through
    // to the private path, so the look never changes.
    if (publicRoute_ && RouteBitmap(bitmap, destination, source, tint)) return;
    if (!batch_->AddUiBitmap(bitmap->GetId(), bitmap->Pixels().data(), bitmap->GetWidth(), bitmap->GetHeight(),
                             bitmap->Stride(), bitmap->GetRevision())) return;
    const Rect clip = Clips() ? *Clips() : Rect{0.0f, 0.0f, float(width_), float(height_)};
    if (rendering::HasRotation(transform_)) {
        // 旋转的位图按真实四个角发射，每角自带 uv：贴图内容与未旋转时一致，只是摆放精确。
        // The same branch covers shear and non-uniform scale, so rotated images and quad mapping both come here.
        Point corners[4];
        TransformedCorners(transform_, destination, corners);
        batch_->UiQuadCorners(bitmap->GetId(), corners[0], corners[1], corners[2], corners[3], source,
                              Pack(tint, opacity_), clip);
        return;
    }
    const auto bounds = TransformRect(destination);
    if (bounds.Empty()) return;
    batch_->UiQuad(bitmap->GetId(), bounds.left, bounds.top, bounds.right, bounds.bottom, source,
                   Pack(tint, opacity_), clip);
}

TextLayoutView* Surface::CreateTextLayout(std::wstring_view text, TextFormat* format, float maxWidth,
                                          float maxHeight) {
    if (!format) return nullptr;
    // 样式带栈时连同引用一起沿用；样式没有栈才退回绘制目标的栈（借用本帧的栈）。
    // When the style carries a stack, inherit the reference with it; only a style without one falls back to the
    // surface stack, which is borrowed for this frame.
    const auto holder = format->FontsHolder();
    rendering::FontStack* stack = holder ? holder.get() : fonts_;
    if (!stack || !stack->Size()) return nullptr;
    auto* view = new (std::nothrow) TextLayoutView;
    if (!view) return nullptr;
    if (!view->layout_.Build(*stack, text, format->Style(), maxWidth, maxHeight)) {
        delete view;
        return nullptr;
    }
    // 记住源文本：打开文字公共路径时，公共文字命令要按字符串重新排版。
    // Keep the source text: with the public text route open, the public text command lays the string out again.
    view->source_.assign(text);
    view->sourceStyle_ = format->Style();
    view->sourceWidth_ = maxWidth;
    view->sourceHeight_ = maxHeight;
    // 视图持有字体栈引用，因此缓存失效后已排好的文字仍能安全绘制。
    // The view holds the stack reference, so laid-out text still draws safely after a cache invalidation.
    // A surface can lend a stack without an owning pointer. Retain its faces too.
    view->stack_ = holder ? holder : std::make_shared<rendering::FontStack>(*stack);
    return view;
}

void Surface::DrawText(std::wstring_view text, TextFormat* format, const Rect& box, Brush* brush) {
    if (!format || !brush || !batch_) return;
    const float width = box.Width();
    const float height = box.Height();
    if (width <= 0.0f || height <= 0.0f) return;
    TextLayoutHolder layout(CreateTextLayout(text, format, width, height));
    if (!layout) return;
    DrawTextLayout({box.left, box.top}, layout.get(), brush);
}

void Surface::DrawTextLayout(const Point& origin, TextLayoutView* layout, Brush* brush, int decoration,
                             float strokeAlpha, const TextStyleEx* ex) {
    if (!batch_ || !layout || !brush) return;
    // 公共命令路径：文字路径打开时先交给公共文字命令，由它按行排版；关着或表达不了才按私有排版发射。
    // 两种结果并不逐点相同，因此默认关闭，由测试量出差值后再决定。
    // Public route: with the text route open the draw goes to the public text command, which lays the lines out
    // itself; with it closed, or when the command cannot express the draw, the private layout emitter keeps it. The
    // two results are not point-for-point identical, so it stays off until a test has measured the delta.
    const bool canRoute = publicRoute_ && PublicRouteText() && fonts_ && layout->stack_->SameFaces(*fonts_);
    if (canRoute && RouteText(origin, layout, Faded(*brush), decoration, ex)) return;
    if (publicRoute_ && !canRoute) CountGap(&PublicRouteStats::gapText);
    const auto color = Pack(Faded(*brush), opacity_);
    const Rect clip = Clips() ? *Clips() : Rect{0.0f, 0.0f, float(width_), float(height_)};
    // 文字按逻辑坐标排版，绘制时按当前变换的缩放在设备像素栅格化。
    // Text lays out in logical coordinates and rasterizes in device pixels at the transform's scale.
    const float scale = std::isfinite(transform_.m11) && transform_.m11 > 0.0f ? transform_.m11 : 1.0f;
    // 原点按完整仿射变换落点：只用 m11、dx、dy 会让非等比缩放下的 Y 坐标出错，旋转与错切时文字也不会
    // 随变换正确放置。字形本身仍按 m11 单一缩放栅格化（完整仿射字形变换是架构级改动，此处先修正落点）。
    // The origin lands through the full affine transform: using only m11, dx and dy misplaces Y under non-uniform
    // scale and misplaces text under rotation or shear. Glyphs still rasterize at the single m11 scale (a full
    // affine glyph transform is an architectural change; the landing point is fixed here first).
    const Point deviceOrigin = transform_.Apply(origin.x, origin.y);
    batch_->AddLayout(layout->Layout(), deviceOrigin.x, deviceOrigin.y,
                      scale, color, clip, decoration, layout->stack_.get(), strokeAlpha, ex);
}

void Surface::PushAxisAlignedClip(const Rect& rect) {
    // 公共命令路径：裁剪同时压入公共裁剪状态，回退绘制与公共命令因此看到同一个裁剪框。
    // Public route: the clip also pushes the public clip state, so a fallback draw and the public commands see the
    // same box.
    bool accepted = false;
    if (clips_.size() < static_cast<std::size_t>(CRIMSON_MAX_CLIP_DEPTH) && publicRoute_)
        accepted = RoutePushClip(rect);
    else if (clips_.size() < static_cast<std::size_t>(CRIMSON_MAX_CLIP_DEPTH)) {
        CrimsonDrawCommand command{};
        command.kind = CRIMSON_DRAW_STATE_CLIP;
        const auto bounds = TransformRect(rect);
        command.left = bounds.left; command.top = bounds.top;
        command.right = bounds.right; command.bottom = bounds.bottom;
        if (batch_) accepted = batch_->Append(&command, 1);
    }
    const Rect bounds = TransformRect(rect);
    clips_.push_back(clips_.empty() ? bounds : Intersect(clips_.back(), bounds));
    ellipseClips_.push_back(accepted);
}

bool Surface::PushEllipseClip(const Rect& rect) {
    if (!batch_ || clips_.size() >= static_cast<std::size_t>(CRIMSON_MAX_CLIP_DEPTH)) return false;
    if (!std::isfinite(rect.left) || !std::isfinite(rect.top) || !std::isfinite(rect.right) ||
        !std::isfinite(rect.bottom) || rect.right <= rect.left || rect.bottom <= rect.top) return false;
    const Rect bounds = TransformRect(rect);
    if (!std::isfinite(bounds.left) || !std::isfinite(bounds.top) || !std::isfinite(bounds.right) ||
        !std::isfinite(bounds.bottom) || bounds.Empty()) return false;
    if (publicRoute_) {
        if (!RoutePushEllipseClip(rect)) return false;
    } else {
        CrimsonDrawCommand command{};
        command.kind = CRIMSON_DRAW_STATE_CLIP_ELLIPSE;
        command.left = bounds.left; command.top = bounds.top;
        command.right = bounds.right; command.bottom = bounds.bottom;
        if (!batch_->Append(&command, 1)) return false;
    }
    clips_.push_back(clips_.empty() ? bounds : Intersect(clips_.back(), bounds));
    ellipseClips_.push_back(true);
    return true;
}

bool Surface::PushPathClip(const CrimsonPathPoint* points, unsigned count, const Rect& bounds) {
    if (!batch_ || !points || count < 3 || count > CRIMSON_DRAW_MAX_CLIP_PATH_POINTS ||
        clips_.size() >= static_cast<std::size_t>(CRIMSON_MAX_CLIP_DEPTH)) return false;
    if (!std::isfinite(bounds.left) || !std::isfinite(bounds.top) || !std::isfinite(bounds.right) ||
        !std::isfinite(bounds.bottom) || bounds.right <= bounds.left || bounds.bottom <= bounds.top) return false;
    CrimsonDrawCommand command{};
    command.kind = CRIMSON_DRAW_STATE_CLIP_PATH;
    const Rect deviceBounds = TransformRect(bounds);
    command.left = deviceBounds.left; command.top = deviceBounds.top;
    command.right = deviceBounds.right; command.bottom = deviceBounds.bottom;
    std::vector<CrimsonPathPoint> devicePoints;
    devicePoints.reserve(count);
    for (unsigned i = 0; i < count; ++i) {
        const Point point = transform_.Apply(points[i].x, points[i].y);
        if (!std::isfinite(point.x) || !std::isfinite(point.y)) return false;
        devicePoints.push_back({point.x, point.y});
    }
    command.path_points = devicePoints.data();
    command.path_point_count = count;
    if (publicRoute_) {
        if (routeStats_) ++routeStats_->clips;
        if (!Submit(&command, 1)) return false;
    } else if (!batch_->Append(&command, 1)) return false;
    clips_.push_back(clips_.empty() ? deviceBounds : Intersect(clips_.back(), deviceBounds));
    ellipseClips_.push_back(true);
    return true;
}

void Surface::PopAxisAlignedClip() {
    const bool pushed = !ellipseClips_.empty() && ellipseClips_.back();
    if (publicRoute_ && pushed) RoutePopClip();
    else if (!publicRoute_ && batch_ && pushed) {
        CrimsonDrawCommand command{};
        command.kind = CRIMSON_DRAW_STATE_POP;
        batch_->Append(&command, 1);
    }
    if (!clips_.empty()) clips_.pop_back();
    if (!ellipseClips_.empty()) ellipseClips_.pop_back();
}

void Surface::PushLayer(float opacity) {
    layers_.push_back(opacity_);
    layerScopes_.push_back(0);
    opacity_ *= std::clamp(opacity, 0.0f, 1.0f);
}

// 带滤镜的图层：把范围和滤镜记录成公共图层命令，真实工作（模糊、投影、颜色矩阵）落在记录器里。
// 记录失败或后端做不到时，这里已经按调用点声明的回退方式给出了可解释的结果，而不是丢掉整帧。
// A filtered layer records its bounds and filters as a public layer command and the real work — blur, drop
// shadow, colour matrix — happens in the recorder. Where that cannot happen, the fallback named at the call site
// already describes the result, so a whole frame is never lost.
void Surface::PushLayer(const Rect& bounds, float opacity, const CrimsonLayerFilter* filters,
                        unsigned filterCount, LayerFallback fallback, bool includeGameFrame) {
    const float alpha = std::clamp(opacity, 0.0f, 1.0f);
    const unsigned count = filters ? (std::min)(filterCount, static_cast<unsigned>(CRIMSON_MAX_LAYER_FILTERS)) : 0u;
    // 层深已达上限时退回旧形状：裁剪加不透明度；此时公开图层命令会让整批被拒，代价远大于少一层滤镜。
    // Past the depth limit the call falls back to the old shape, a clip plus an opacity push: a public layer
    // command here would make the batch reject everything, which costs far more than one missing filter.
    const bool tooDeep = layerDepth_ >= static_cast<unsigned>(CRIMSON_MAX_LAYER_DEPTH);
    if (!batch_ || bounds.Empty() || tooDeep) {
        if (tooDeep) {
            static std::atomic<bool> warned{false};
            if (!warned.exchange(true, std::memory_order_relaxed))
                cmm::LogError("Crimson Mod Menu: layer nesting passed %u; the layer kept its clip and opacity "
                              "but the filters were not applied.", CRIMSON_MAX_LAYER_DEPTH);
        }
        // 跳过整层时用空裁剪：框内内容不产生任何实例，与整层不画等价。
        // Skipping the layer uses an empty clip: the content emits no instance, which is the same as not drawing it.
        PushAxisAlignedClip(fallback == LayerFallback::Skip
                                ? Rect{bounds.left, bounds.top, bounds.left, bounds.top}
                                : bounds);
        layers_.push_back(opacity_);
        layerScopes_.push_back(2);
        opacity_ *= alpha;
        return;
    }
    const Rect device = TransformRect(bounds);
    CrimsonLayerEffect effect{};
    effect.struct_size = sizeof(effect);
    effect.left = device.left;
    effect.top = device.top;
    effect.right = device.right;
    effect.bottom = device.bottom;
    effect.opacity = alpha;
    effect.filter_count = count;
    effect.filters = count ? filters : nullptr;
    // 游戏帧底图随调用点声明下发：后端本帧拷下副本时铺进层目标，取不到时由记录器按既有口径降级。
    // The game-frame backdrop travels with the call site's declaration: seeded into the layer target when the
    // backend took a copy this frame, degraded by the recorder under the existing rule when it did not.
    effect.include_game_frame = includeGameFrame ? 1 : 0;
    CrimsonDrawPaint paint{};
    paint.struct_size = sizeof(paint);
    paint.layer = &effect;
    // 回退方式随命令下发：位 1 让后端在无法执行滤镜时跳过该层，而不是不带滤镜画出来。
    // The fallback travels with the command: bit 1 asks the backend to skip the layer when it cannot run the
    // filters instead of drawing it unfiltered.
    if (fallback == LayerFallback::Skip) paint.flags |= CRIMSON_PAINT_LAYER_SKIP_FALLBACK;
    CrimsonDrawCommand command{};
    command.kind = CRIMSON_DRAW_LAYER_BEGIN;
    command.left = device.left;
    command.top = device.top;
    command.right = device.right;
    command.bottom = device.bottom;
    command.paint = &paint;
    // 图层命令的收起由 PopLayer 负责；即使记录被拒，栈的配对也保持一致。
    // PopLayer closes the layer command; the stack stays paired even when the batch refuses the record.
    // 记录被拒时不推进图层深度、把作用域记成纯不透明度（0）：PopLayer 因此不发不配对的 LAYER END，
    // Surface 自身的压弹栈仍然成对解开。
    // When the record is refused, do not advance the layer depth and mark the scope as plain opacity (0), so
    // PopLayer emits no unpaired LAYER END while the surface's own push/pop stacks still unwind in pairs.
    const bool recorded = Submit(&command, 1);
    if (recorded && routeStats_) ++routeStats_->clips;
    layers_.push_back(opacity_);
    layerScopes_.push_back(recorded ? 1 : 0);
    opacity_ *= alpha;
    if (recorded) ++layerDepth_;
}

void Surface::PopLayer() {
    if (layers_.empty()) return;
    unsigned char scope = 0;
    if (!layerScopes_.empty()) {
        scope = layerScopes_.back();
        layerScopes_.pop_back();
    }
    opacity_ = layers_.back();
    layers_.pop_back();
    if (scope == 1) {
        CrimsonDrawCommand command{};
        command.kind = CRIMSON_DRAW_LAYER_END;
        Submit(&command, 1);
        if (layerDepth_) --layerDepth_;
    } else if (scope == 2) {
        PopAxisAlignedClip();
    }
}

TextFormatHolder CreateTextFormat() { return TextFormatHolder(new (std::nothrow) TextFormat); }

} // namespace cmm::gfx
