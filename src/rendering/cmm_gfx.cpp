#include "cmm_gfx.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <new>

// 本文件：gfx 绘制目标实现 —— 变换、裁剪、图层不透明度在此折算为实例，绘制保持单次调用。
// This file: the gfx drawing target — transforms, clipping and layer opacity fold into instances here so a
// frame stays a single draw call.

namespace cmm::gfx {
namespace {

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

} // namespace

void Surface::Attach(rendering::GpuDrawBatch* batch, rendering::FontStack* fonts, unsigned width, unsigned height) {
    batch_ = batch;
    fonts_ = fonts;
    width_ = width;
    height_ = height;
    transform_ = {};
    aliased_ = false;
    clips_.clear();
    layers_.clear();
    opacity_ = 1.0f;
    if (batch_) batch_->SetFonts(fonts);
}

void Surface::Detach() {
    batch_ = nullptr;
    fonts_ = nullptr;
    clips_.clear();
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
    if (!out || !pixels || !width || !height || stride < size_t(width) * 4u) return false;
    // 单调递增的身份，保证图集登记与地址复用无关。
    // A monotonic identity keeps atlas registration independent of address reuse.
    static std::atomic<std::uint64_t> s_nextBitmapId{1};
    auto* bitmap = new (std::nothrow) Bitmap;
    if (!bitmap) return false;
    bitmap->id_ = s_nextBitmapId.fetch_add(1, std::memory_order_relaxed);
    bitmap->width_ = width;
    bitmap->height_ = height;
    bitmap->pixels_.resize(size_t(width) * height * 4);
    for (unsigned y = 0; y < height; ++y)
        std::memcpy(bitmap->pixels_.data() + size_t(y) * width * 4, pixels + size_t(y) * stride, size_t(width) * 4);
    bitmap->revision_ = 1;
    *out = bitmap;
    return true;
}

bool Surface::CreateBitmap(unsigned width, unsigned height, const void* pixels, unsigned pitch, Bitmap** out) const {
    return CreateBitmapFromPixels(static_cast<const std::uint8_t*>(pixels), width, height, pitch, out);
}

bool Surface::CreateBitmapBrush(Bitmap* bitmap, Brush** out) const {
    if (!bitmap || !out) return false;
    auto* brush = new (std::nothrow) Brush;
    if (!brush) return false;
    brush->color_ = {1, 1, 1, 1};
    brush->bitmap_ = bitmap;
    brush->tiled_ = true;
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
    FillBitmap(bitmap, destination, source, brush->PaintedColor());
}

// 位图填充：画刷带位图时按画刷变换平铺，否则绘制单张图。
// Bitmap fill: a brush carrying a bitmap tiles by its transform, otherwise a single image is drawn.
void Surface::FillRectangleBitmap(const Rect& rect, Brush* brush) {
    Bitmap* bitmap = brush->GetBitmap();
    if (!bitmap) return;
    const Matrix& transform = brush->GetTransform();
    const float tileWidth = float(bitmap->GetWidth()) * (std::isfinite(transform.m11) ? transform.m11 : 1.0f);
    const float tileHeight = float(bitmap->GetHeight()) * (std::isfinite(transform.m22) ? transform.m22 : 1.0f);
    const auto& bounds = rect;
    if (bounds.Empty() || tileWidth < 1.0f || tileHeight < 1.0f) return;
    PushAxisAlignedClip(rect);
    const float offsetX = std::fmod(transform.dx, tileWidth);
    const float offsetY = std::fmod(transform.dy, tileHeight);
    const float startX = bounds.left + offsetX - (offsetX > 0.0f ? tileWidth : 0.0f);
    const float startY = bounds.top + offsetY - (offsetY > 0.0f ? tileHeight : 0.0f);
    const Rect source{0.0f, 0.0f, float(bitmap->GetWidth()), float(bitmap->GetHeight())};
    for (float y = startY; y < bounds.bottom; y += tileHeight) {
        for (float x = startX; x < bounds.right; x += tileWidth) {
            if (x + tileWidth <= bounds.left || y + tileHeight <= bounds.top) continue;
            FillBitmap(bitmap, {x, y, x + tileWidth, y + tileHeight}, source, brush->PaintedColor());
        }
    }
    PopAxisAlignedClip();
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
    const auto bounds = TransformRect(rect);
    if (bounds.Empty()) return;
    batch_->Shape(bounds, Pack(color, opacity_), kind, stroke, radius, clip);
}

void Surface::FillRectangle(const Rect& rect, Brush* brush) {
    if (!brush) return;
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
                                 Pack(stops[i].color, opacity_ * brush->GetOpacity()),
                                 Pack(stops[i + 1].color, opacity_ * brush->GetOpacity()), vertical);
            }
            return;
        }
        auto end = brush->EndColor();
        end.a *= brush->GetOpacity();
        FillGradient(rect, brush->PaintedColor(), end, brush->Vertical());
        return;
    }
    Emit(rect, brush->PaintedColor(), 0.0f, 0.0f, 0.0f, Clips());
}

void Surface::DrawRectangle(const Rect& rect, Brush* brush, float stroke) {
    if (!brush) return;
    Emit(rect, brush->PaintedColor(), 0.0f, stroke, 0.0f, Clips());
}

void Surface::FillRoundedRectangle(const RoundedRect& shape, Brush* brush) {
    if (!brush) return;
    Emit(shape.rect, brush->PaintedColor(), 0.0f, 0.0f, shape.radiusX, Clips());
}

void Surface::DrawRoundedRectangle(const RoundedRect& shape, Brush* brush, float stroke) {
    if (!brush) return;
    Emit(shape.rect, brush->PaintedColor(), 0.0f, stroke, shape.radiusX, Clips());
}

void Surface::FillEllipse(const Ellipse& shape, Brush* brush) {
    if (!brush) return;
    const Rect bounds{shape.center.x - shape.radiusX, shape.center.y - shape.radiusY,
                      shape.center.x + shape.radiusX, shape.center.y + shape.radiusY};
    Emit(bounds, brush->PaintedColor(), 1.0f, 0.0f, 0.0f, Clips());
}

void Surface::DrawEllipse(const Ellipse& shape, Brush* brush, float stroke) {
    if (!brush) return;
    const Rect bounds{shape.center.x - shape.radiusX, shape.center.y - shape.radiusY,
                      shape.center.x + shape.radiusX, shape.center.y + shape.radiusY};
    Emit(bounds, brush->PaintedColor(), 1.0f, stroke, 0.0f, Clips());
}

void Surface::DrawLine(const Point& from, const Point& to, Brush* brush, float stroke) {
    if (!brush || !batch_) return;
    const Point a = transform_.Apply(from.x, from.y);
    const Point b = transform_.Apply(to.x, to.y);
    batch_->Shape({a.x, a.y, b.x, b.y}, Pack(brush->PaintedColor(), opacity_), 2.0f, stroke, 0.0f, Clips());
}

void Surface::FillGradient(const Rect& rect, const Color& start, const Color& end, bool vertical) {
    if (!batch_) return;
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
    if (!batch_ || !bitmap || (Clips() && Clips()->Empty())) return;
    const auto bounds = TransformRect(destination);
    const Rect clip = Clips() ? *Clips() : Rect{0.0f, 0.0f, float(width_), float(height_)};
    if (Intersect(bounds, clip).Empty()) return;
    batch_->UiQuad(bitmap->GetId(), bitmap->GetRevision(), bitmap->Pixels().data(),
                   bitmap->GetWidth(), bitmap->GetHeight(), bounds, source,
                   {tint.r, tint.g, tint.b, std::clamp(tint.a * opacity_, 0.f, 1.f)}, clip);
}

TextLayoutView* Surface::CreateTextLayout(std::wstring_view text, TextFormat* format, float maxWidth,
                                          float maxHeight) {
    if (!format) return nullptr;
    rendering::FontStack* stack = format->Fonts() ? format->Fonts() : fonts_;
    if (!stack || !stack->Size()) return nullptr;
    auto* view = new (std::nothrow) TextLayoutView;
    if (!view) return nullptr;
    view->stack_ = format->stack_;
    if (!view->layout_.Build(*stack, text, format->Style(), maxWidth, maxHeight)) {
        delete view;
        return nullptr;
    }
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
                             float shadowAlpha, float strokeAlpha) {
    if (!batch_ || !layout || !brush || (Clips() && Clips()->Empty())) return;
    const auto color = Pack(brush->PaintedColor(), opacity_);
    const Rect clip = Clips() ? *Clips() : Rect{0.0f, 0.0f, float(width_), float(height_)};
    // 文字按逻辑坐标排版，绘制时按当前变换的缩放在设备像素栅格化。
    // Text lays out in logical coordinates and rasterizes in device pixels at the transform's scale.
    const float scale = std::isfinite(transform_.m11) && transform_.m11 > 0.0f ? transform_.m11 : 1.0f;
    if (layout->stack_) batch_->SetFonts(layout->stack_.get());
    batch_->AddLayout(layout->Layout(), origin.x * scale + transform_.dx, origin.y * scale + transform_.dy,
                      scale, color, clip, decoration, shadowAlpha * opacity_, strokeAlpha * opacity_);
    if (layout->stack_) batch_->SetFonts(fonts_);
}

void Surface::PushAxisAlignedClip(const Rect& rect) {
    const Rect bounds = TransformRect(rect);
    clips_.push_back(clips_.empty() ? bounds : Intersect(clips_.back(), bounds));
}

void Surface::PopAxisAlignedClip() {
    if (!clips_.empty()) clips_.pop_back();
}

void Surface::PushLayer(float opacity) {
    layers_.push_back(opacity_);
    opacity_ *= std::clamp(opacity, 0.0f, 1.0f);
}

void Surface::PopLayer() {
    if (layers_.empty()) return;
    opacity_ = layers_.back();
    layers_.pop_back();
}

TextFormatHolder CreateTextFormat() { return TextFormatHolder(new (std::nothrow) TextFormat); }

} // namespace cmm::gfx
