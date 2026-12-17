#pragma once

#include "cmm_gpu_draw.h"
#include "cmm_text_layout.h"
#include "cmm_types.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// 本文件：gfx 绘制目标声明 —— 宿主界面把绘制调用记录为 GPU 批次，不再经过 Direct2D 与 DirectWrite。
// This file: declares the gfx drawing target — the host UI records draw calls into a GPU batch instead of
// going through Direct2D and DirectWrite.

namespace cmm::gfx {

// 几何与颜色值类型与渲染层共用一套定义，避免两套坐标语义。
// Geometry and colour value types share one definition with the render layer so coordinates stay uniform.
using rendering::Color;
using rendering::Matrix;
using rendering::ParagraphAlign;
using rendering::Point;
using rendering::Rect;
using rendering::TextAlign;
using rendering::TextStyle;
using rendering::TextWrap;

// 椭圆；与圆角矩形共用同一套几何语义。
// An ellipse; rounded rectangles share the same geometry semantics.
struct Ellipse {
    Point center{};
    float radiusX = 0.0f;
    float radiusY = 0.0f;
};

struct RoundedRect {
    Rect rect{};
    float radiusX = 0.0f;
    float radiusY = 0.0f;
};

// 绘制目标把调用折算成实例；引用计数让调用方沿用既有的 AddRef/Release 习惯。
// The drawing target folds calls into instances; reference counting keeps the existing AddRef/Release habit.
class RefCounted {
public:
    // 与 COM 一致的引用计数签名，使既有的 ComPtr 用法可以继续持有这些对象。
    // COM-compatible reference counting so existing ComPtr usage can hold these objects.
    unsigned long AddRef() const noexcept { return ++refs_; }
    unsigned long Release() const noexcept {
        const auto refs = --refs_;
        if (refs == 0) delete this;
        return refs;
    }

protected:
    RefCounted() = default;
    virtual ~RefCounted() = default;

private:
    mutable unsigned long refs_ = 1;
};

class Brush;
class Bitmap;
class TextFormat;
class TextLayout;

using BrushPtr = Brush*;

// 纯色或双色线性渐变；渐变端点在绘制时读取，便于底部渐隐带按行高调整。
// A solid colour or a two-stop linear gradient; the gradient stops are read at draw time so the bottom
// fade band can follow the current layout.
// 渐变停靠点；多段线性插值与 Direct2D 的渐变集合等价。
// A gradient stop; piecewise linear interpolation matches a Direct2D gradient collection.
struct GradientStop {
    float offset = 0.0f;
    Color color{};
};

class Brush final : public RefCounted {
public:
    // 设置多段渐变；最多 8 段，按偏移升序绘制。
    // Set the piecewise gradient; up to 8 stops, drawn in ascending offset order.
    void SetStops(const GradientStop* stops, unsigned count) {
        stops_.assign(stops, stops + (std::min)(count, 8u));
        std::sort(stops_.begin(), stops_.end(),
                  [](const GradientStop& left, const GradientStop& right) { return left.offset < right.offset; });
        gradient_ = true;
    }
    const std::vector<GradientStop>& Stops() const noexcept { return stops_; }
    void SetColor(const Color& value) noexcept { color_ = value; }
    const Color& GetColor() const noexcept { return color_; }
    void SetOpacity(float value) noexcept { opacity_ = value; }
    float GetOpacity() const noexcept { return opacity_; }
    Color PaintedColor() const noexcept { return {color_.r, color_.g, color_.b, color_.a * opacity_}; }
    void SetStartPoint(const Point& value) noexcept { start_ = value; gradient_ = true; }
    void SetEndPoint(const Point& value) noexcept { end_ = value; gradient_ = true; }
    // 渐变终点颜色与纯色分开保存，纯色画刷的 SetColor 语义不受影响。
    // The gradient stop colour is kept apart from the solid colour so SetColor keeps its meaning.
    void SetEndColor(const Color& value) noexcept { endColor_ = value; }
    const Color& EndColor() const noexcept { return endColor_; }
    Point GetStartPoint() const noexcept { return start_; }
    Point GetEndPoint() const noexcept { return end_; }
    bool IsGradient() const noexcept { return gradient_; }
    // 渐变方向是否为垂直（按端点 Y 跨度大于 X 跨度判断）。
    // Whether the gradient axis is vertical, decided by the stop span.
    bool Vertical() const noexcept {
        return std::abs(end_.y - start_.y) >= std::abs(end_.x - start_.x);
    }
    void SetBitmap(Bitmap* value) noexcept { bitmap_ = value; }
    Bitmap* GetBitmap() const noexcept { return bitmap_; }
    void SetExtendTiled(bool value) noexcept { tiled_ = value; }
    bool Tiled() const noexcept { return tiled_; }
    // 画刷变换只平移与缩放位图填充，用于滚动时的背景位移。
    // The brush transform only offsets and scales a bitmap fill, used for scrolling backgrounds.
    void SetTransform(const Matrix& value) noexcept { transform_ = value; }
    const Matrix& GetTransform() const noexcept { return transform_; }

private:
    friend class Surface;
    Brush() = default;
    Color color_{};
    float opacity_ = 1.0f;
    bool gradient_ = false;
    Color endColor_{};
    std::vector<GradientStop> stops_;
    Point start_{};
    Point end_{};
    Bitmap* bitmap_ = nullptr;
    bool tiled_ = false;
    Matrix transform_{};
};

// 图层句柄：不透明度由绘制目标维护，句柄仅保留既有调用形状。
// Layer handle; the drawing target tracks opacity and the handle only keeps the existing call shape.
class Layer final : public RefCounted {
private:
    friend class Surface;
    Layer() = default;
};

// 预乘 BGRA 位图；revision 变化时重新上传到常驻界面图集。
// A premultiplied BGRA bitmap; a changed revision re-uploads it into the resident UI atlas.
class Bitmap final : public RefCounted {
public:
    unsigned GetWidth() const noexcept { return width_; }
    unsigned GetHeight() const noexcept { return height_; }
    std::uint64_t GetRevision() const noexcept { return revision_; }
    // 进程内唯一的位图身份：图集按它登记，释放后地址被复用时不会命中旧内容。
    // Process-wide unique bitmap identity: the atlas registers by it, so a reused address cannot read stale pixels.
    std::uint64_t GetId() const noexcept { return id_; }
    const std::vector<std::uint8_t>& Pixels() const noexcept { return pixels_; }
    unsigned Stride() const noexcept { return width_ * 4u; }

private:
    friend class Surface;
    Bitmap() = default;
    unsigned width_ = 0;
    unsigned height_ = 0;
    std::uint64_t id_ = 0;
    std::uint64_t revision_ = 1;
    std::vector<std::uint8_t> pixels_;
};

// 文本样式：字体回退栈 + 字号 + 对齐 + 换行 + 行距。
// Text style: fallback font stack, size, alignment, wrapping and line spacing.
class TextFormat final : public RefCounted {
public:
    // 文本样式无必须初始化的状态，直接构造后由持有者设置各项。
    // A text style has no state that must be seeded, so it is constructed and configured by its holder.
    TextFormat() = default;

    float GetFontSize() const noexcept { return style_.size; }
    void SetFontSize(float value) noexcept { style_.size = value; }
    TextAlign GetTextAlignment() const noexcept { return style_.align; }
    void SetTextAlignment(TextAlign value) noexcept { style_.align = value; }
    ParagraphAlign GetParagraphAlignment() const noexcept { return style_.paragraph; }
    void SetParagraphAlignment(ParagraphAlign value) noexcept { style_.paragraph = value; }
    TextWrap GetWordWrapping() const noexcept { return style_.wrap; }
    void SetWordWrapping(TextWrap value) noexcept { style_.wrap = value; }
    void SetLineSpacing(float height, float baseline) noexcept {
        style_.lineHeight = height;
        style_.baseline = baseline;
    }
    const rendering::TextStyle& Style() const noexcept { return style_; }
    rendering::TextStyle& Style() noexcept { return style_; }
    // 独立的字体栈用于字体预览等显式选择字体的场景；为空时跟随绘制目标的栈。
    // An explicit font stack serves font previews that choose a face themselves; empty follows the surface stack.
    void SetFonts(std::shared_ptr<rendering::FontStack> value) noexcept { stack_ = std::move(value); }
    rendering::FontStack* Fonts() const noexcept { return stack_.get(); }

private:
    friend class Surface;
    rendering::TextStyle style_{};
    std::shared_ptr<rendering::FontStack> stack_;
};

// 已排版文本；度量与命中测试沿用 TextLayout 的 UTF-16 口径。
// Laid-out text; metrics and hit testing keep TextLayout's UTF-16 conventions.
class TextLayoutView final : public RefCounted {
public:
    const rendering::LayoutMetrics& GetMetrics() const noexcept { return layout_.Metrics(); }
    bool GetLineMetrics(std::size_t line, rendering::LayoutLineMetrics& out) const {
        return layout_.LineMetrics(line, out);
    }
    bool HitTestPoint(float x, float y, rendering::TextHit& out) const {
        return layout_.HitTestPoint(x, y, out);
    }
    bool HitTestRange(std::uint32_t start, std::uint32_t length, std::vector<Rect>& out) const {
        return layout_.HitTestRange(start, length, out);
    }
    std::uint32_t GetLineCount() const noexcept { return layout_.Metrics().lineCount; }
    const rendering::TextLayout& Layout() const noexcept { return layout_; }

private:
    friend class Surface;
    TextLayoutView() = default;
    std::shared_ptr<rendering::FontStack> stack_;
    rendering::TextLayout layout_{};
};

// 绘制目标：把界面绘制折算成 GPU 实例，保持一次绘制调用。
// The drawing target folds UI drawing into GPU instances so the frame stays one draw call.
class Surface {
public:
    void Attach(rendering::GpuDrawBatch* batch, rendering::FontStack* fonts, unsigned width, unsigned height);
    void Detach();

    void BeginDraw() {}
    void EndDraw() {}
    void Clear(const Color& color);

    void SetTransform(const Matrix& value) noexcept { transform_ = value; }
    const Matrix& GetTransform() const noexcept { return transform_; }
    void SetAntialiasMode(bool aliased) noexcept { aliased_ = aliased; }
    bool GetAntialiasMode() const noexcept { return aliased_; }
    unsigned Width() const noexcept { return width_; }
    unsigned Height() const noexcept { return height_; }
    bool Ready() const noexcept { return batch_ != nullptr; }

    bool CreateSolidColorBrush(const Color& color, Brush** out) const;
    bool CreateLinearGradientBrush(const Color& start, const Color& end, const Point& from, const Point& to,
                                   Brush** out) const;
    bool CreateBitmapFromPixels(const std::uint8_t* pixels, unsigned width, unsigned height, unsigned stride,
                                Bitmap** out) const;
    bool CreateBitmap(unsigned width, unsigned height, const void* pixels, unsigned pitch, Bitmap** out) const;
    bool CreateBitmapBrush(Bitmap* bitmap, Brush** out) const;
    bool CreateLayer(Layer** out) const;

    // 文本抗锯齿与渲染参数在本后端固定为灰阶，接口保留以兼容既有调用点。
    // Text antialiasing and rendering parameters are fixed to grayscale here; the setters keep existing call sites.
    void SetTextAntialiasMode(int) noexcept {}
    void SetTextRenderingParams(void*) noexcept {}
    Point GetSize() const noexcept { return {float(width_), float(height_)}; }
    void GetDpi(float* x, float* y) const noexcept {
        if (x) *x = 96.0f;
        if (y) *y = 96.0f;
    }

    void FillRectangle(const Rect& rect, Brush* brush);
    void DrawRectangle(const Rect& rect, Brush* brush, float stroke = 1.0f);
    void FillRoundedRectangle(const RoundedRect& shape, Brush* brush);
    void DrawRoundedRectangle(const RoundedRect& shape, Brush* brush, float stroke = 1.0f);
    void FillEllipse(const Ellipse& shape, Brush* brush);
    void DrawEllipse(const Ellipse& shape, Brush* brush, float stroke = 1.0f);
    void DrawLine(const Point& from, const Point& to, Brush* brush, float stroke = 1.0f);
    // 双色渐变填充；用于渐隐线与底部渐隐带，替代 Direct2D 渐变画刷。
    // Two-stop gradient fill, replacing Direct2D gradient brushes for fade lines and the bottom band.
    void FillGradient(const Rect& rect, const Color& start, const Color& end, bool vertical);

    void DrawBitmap(Bitmap* bitmap, const Rect& destination, float opacity = 1.0f);
    void DrawBitmap(Bitmap* bitmap, const Rect& destination, const Rect& source, float opacity = 1.0f);
    // 以画刷色乘算位图；对应 Direct2D 的不透明遮罩着色用法。
    // Multiply the bitmap by a brush colour, covering the Direct2D opacity-mask tinting use.
    void FillBitmap(Bitmap* bitmap, const Rect& destination, const Rect& source, const Color& tint);
    // 以不透明遮罩着色绘制位图；等价于 FillBitmap 的 Direct2D 形状。
    // Draw a bitmap tinted through its coverage, the shaped equivalent of FillBitmap.
    void FillOpacityMask(Bitmap* bitmap, Brush* brush, int /*content*/, const Rect& destination, const Rect& source);
    void DrawBitmap(Bitmap* bitmap, const Rect& destination, float opacity, int /*interpolation*/) {
        DrawBitmap(bitmap, destination, opacity);
    }
    void DrawBitmap(Bitmap* bitmap, const Rect& destination, const Rect& source, float opacity,
                    int /*interpolation*/) {
        DrawBitmap(bitmap, destination, source, opacity);
    }

    // decoration 为位掩码：1 阴影、2 描边、4 仅阴影，样式沿用主题的 2px 阴影与 1px 描边。
    // decoration is a bitmask: 1 shadow, 2 stroke, 4 shadow only, matching the theme's 2px shadow and 1px stroke.
    void DrawTextLayout(const Point& origin, TextLayoutView* layout, Brush* brush, int decoration = 0,
                        float shadowAlpha = 1.f, float strokeAlpha = .4f);
    // 一次性排版并绘制；返回排版结果供调用方复用度量。
    TextLayoutView* CreateTextLayout(std::wstring_view text, TextFormat* format, float maxWidth, float maxHeight);
    void DrawText(std::wstring_view text, TextFormat* format, const Rect& box, Brush* brush);

    void PushAxisAlignedClip(const Rect& rect);
    void PopAxisAlignedClip();
    void PushLayer(float opacity);
    // 兼容 Direct2D 的图层调用形状：不透明度取参数，图层句柄可忽略。
    // Compatible with the Direct2D layer call shape: opacity comes from the argument and the handle may be null.
    void PushLayer(float opacity, Layer*) { PushLayer(opacity); }
    void PopLayer();

private:
    Rect TransformRect(const Rect& rect) const;
    // 当前裁剪矩形；空栈返回空指针表示不裁剪。
    // The active clip rectangle, or null when the stack is empty.
    const Rect* Clips() const noexcept { return clips_.empty() ? nullptr : &clips_.back(); }
    void Emit(const Rect& rect, const Color& color, float kind, float stroke, float radius, const Rect* clip);
    void FillRectangleBitmap(const Rect& rect, Brush* brush);

    rendering::GpuDrawBatch* batch_ = nullptr;
    rendering::FontStack* fonts_ = nullptr;
    unsigned width_ = 0;
    unsigned height_ = 0;
    Matrix transform_{};
    bool aliased_ = false;
    std::vector<Rect> clips_;
    std::vector<float> layers_;
    float opacity_ = 1.0f;
};

// 通过引用计数持有画刷，等价于既有的 ComPtr 用法。
// Hold a brush through reference counting, equivalent to the existing ComPtr habit.
struct BrushReleaser {
    void operator()(Brush* value) const noexcept {
        if (value) value->Release();
    }
};
struct BitmapReleaser {
    void operator()(Bitmap* value) const noexcept {
        if (value) value->Release();
    }
};
struct TextLayoutReleaser {
    void operator()(TextLayoutView* value) const noexcept {
        if (value) value->Release();
    }
};
struct TextFormatReleaser {
    void operator()(TextFormat* value) const noexcept {
        if (value) value->Release();
    }
};
using BrushHolder = std::unique_ptr<Brush, BrushReleaser>;
using BitmapHolder = std::unique_ptr<Bitmap, BitmapReleaser>;
using TextLayoutHolder = std::unique_ptr<TextLayoutView, TextLayoutReleaser>;
using TextFormatHolder = std::unique_ptr<TextFormat, TextFormatReleaser>;

// 构造辅助：保持既有调用点的字面写法，避免逐处展开聚合初始化。
// Construction helpers so existing call sites keep their literal shape instead of open-coded aggregates.
inline Rect MakeRect(float left, float top, float right, float bottom) noexcept {
    return {left, top, right, bottom};
}
inline Point MakePoint(float x, float y) noexcept { return {x, y}; }
inline Ellipse MakeEllipse(const Point& center, float radiusX, float radiusY) noexcept {
    return {center, radiusX, radiusY};
}
inline RoundedRect MakeRoundedRect(const Rect& rect, float radiusX, float radiusY) noexcept {
    return {rect, radiusX, radiusY};
}
// 浮点分量或 0xRRGGBB 十六进制；与既有画刷创建的两种写法一致。
// Float channels or a 0xRRGGBB literal, matching both existing brush-creation spellings.
inline Color MakeColor(float r, float g, float b, float a = 1.0f) noexcept { return {r, g, b, a}; }
inline Color MakeColor(unsigned rgb, float a = 1.0f) noexcept {
    return {float((rgb >> 16) & 0xFFu) / 255.0f, float((rgb >> 8) & 0xFFu) / 255.0f,
            float(rgb & 0xFFu) / 255.0f, a};
}

// 创建文本样式对象，由持有者释放；字体栈由绘制目标提供，符合宿主统一选字体的策略。
// Create a text style owned by the caller; the drawing target supplies the font stack, matching the host
// font policy.
TextFormatHolder CreateTextFormat();

} // namespace cmm::gfx
