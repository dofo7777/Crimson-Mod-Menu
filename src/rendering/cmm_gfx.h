#pragma once

#include "cmm_gpu_draw.h"
#include "cmm_text_layout.h"
#include "cmm_types.h"

#include <algorithm>
#include <atomic>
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
using rendering::TextStyleEx;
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
    // 计数是原子的：提供者线程可以在登记表锁内 AddRef，释放线程在另一线程 Release，
    // 普通自增自减会丢失更新并可能提前 delete this。
    // The count is atomic: a provider thread can AddRef inside the registry lock while another thread
    // Releases; a plain increment/decrement would lose updates and could run delete this early.
    unsigned long AddRef() const noexcept {
        return refs_.fetch_add(1, std::memory_order_relaxed) + 1;
    }
    unsigned long Release() const noexcept {
        const auto refs = refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (refs == 0) delete this;
        return refs;
    }

protected:
    RefCounted() = default;
    virtual ~RefCounted() = default;

private:
    mutable std::atomic<unsigned long> refs_{1};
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
    // 析构时从常驻图像登记表移除，提供者因此不会返回悬空指针。
    // Unregisters from the resident image registry on destruction, so the provider never returns a dangling pointer.
    ~Bitmap() override;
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
    // 栈按引用持有：字体缓存失效只让缓存放弃自己那份，样式与已排好的视图仍然安全。
    // The stack is held by reference: a font-cache invalidation only drops the cache's share, so styles and laid-out
    // views stay safe.
    void SetFonts(std::shared_ptr<rendering::FontStack> value) noexcept { stack_ = value; }
    rendering::FontStack* Fonts() const noexcept { return stack_.get(); }
    // 栈的共享引用，供排版视图沿用；空表示跟随绘制目标的栈。
    // The shared stack reference reused by created layouts; empty means the layout follows the surface stack.
    const std::shared_ptr<rendering::FontStack>& FontsHolder() const noexcept { return stack_; }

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
    // 排版用的源文本：公共文字命令按字符串重新排版，因此这里留一份。
    // The source text the layout was built from: a public text command lays the string out again, so it is kept here.
    const std::wstring& Source() const noexcept { return source_; }
    const rendering::TextLayout& Layout() const noexcept { return layout_; }

private:
    friend class Surface;
    TextLayoutView() = default;
    rendering::TextLayout layout_{};
    rendering::TextStyle sourceStyle_{};
    float sourceWidth_ = 0.f;
    float sourceHeight_ = 0.f;
    // 排版用的源文本：公共文字命令按字符串重新排版，因此这里留一份。
    // The source text the layout was built from: a public text command lays the string out again, so it is kept here.
    std::wstring source_{};
    // 排版所用的字体栈；视图持有引用，缓存失效后已排好的结果仍能安全绘制。
    // The font stack the layout was built with; holding it keeps a laid-out view safe after a cache invalidation.
    std::shared_ptr<rendering::FontStack> stack_;
};

// 公共命令路径的覆盖统计：一个页面切换到公共命令后，宿主可以逐项报告发出了多少命令、
// 有多少次绘制因为公共命令表达不了而回退到私有发射，缺口按原因分类。
// Coverage counters for the public command route: once a page switches to public commands the host reports how many
// commands went out and how many draws fell back to the private emitter because no public command expresses them,
// with the gaps split by cause.
struct PublicRouteStats {
    // 已发出的公共命令总数与其中的图形、渐变与路径条数。
    // Total public commands emitted and how many of them were shapes, gradients or paths.
    unsigned commands = 0;
    unsigned shapes = 0;
    // 裁剪压入与弹出条数。
    // Clip pushes and pops.
    unsigned clips = 0;
    // 回退总数。
    // Total fallback count.
    unsigned gaps = 0;
    // 位图缺口：公共命令没有常驻图身份、源矩形与乘算色，单个位图绘制无法表达。
    // Bitmap gaps: the command set has no resident image identity, source rectangle or multiply tint, so one bitmap
    // draw is not expressible.
    unsigned gapBitmap = 0;
    // 文字缺口：公共文字命令自带按行排版，与宿主的排版器不是同一套结果。
    // Text gaps: a public text command lays lines out itself, which is not the host layout's result.
    unsigned gapText = 0;
    // 已走公共文字命令的条数与文字缺口条数。
    // How many draws went through the public text command and how many text gaps there were.
    unsigned texts = 0;
    // 已走 CRIMSON_DRAW_IMAGE 的常驻图像条数，与仍留在私有路径的位图缺口分开计数。
    // How many draws went through CRIMSON_DRAW_IMAGE, counted apart from the bitmap gaps still on the private path.
    unsigned images = 0;
    // 图形缺口：描边宽度为零、圆角超过半宽半高、闭合折线与旋转变换。
    // Shape gaps: a zero stroke width, a radius above half the shorter side, a closed polyline and a rotated
    // transform.
    unsigned gapShape = 0;
};

// 公共命令路径的作用域：构造时打开，析构时恢复上一层状态，因此一个页面可以单独切换而不影响其他页面。
// Scope for the public command route: construction opens it and destruction restores the previous state, so one page
// switches without touching the others.
struct PublicRouteScope {
    explicit PublicRouteScope(Surface* surface, PublicRouteStats* stats = nullptr);
    ~PublicRouteScope();
    PublicRouteScope(const PublicRouteScope&) = delete;
    PublicRouteScope& operator=(const PublicRouteScope&) = delete;

private:
    Surface* surface_ = nullptr;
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
    // 当前不透明度：PushLayer(float) 压栈相乘、PopLayer 还原后的值，供对齐测试读取。
    // The active opacity: the value PushLayer(float) multiplies into and PopLayer restores, readable for parity tests.
    float GetOpacity() const noexcept { return opacity_; }
    // 抗锯齿模式同时转发给 GPU 批次，使着色器按实例关闭解析抗锯齿。
    // The antialias mode is also forwarded to the GPU batch so the shader disables analytical AA per instance.
    void SetAntialiasMode(bool aliased) noexcept;
    bool GetAntialiasMode() const noexcept { return aliased_; }
    unsigned Width() const noexcept { return width_; }
    unsigned Height() const noexcept { return height_; }
    bool Ready() const noexcept { return batch_ != nullptr; }
    Surface* excludedTarget = nullptr;
    rendering::GpuDrawBatch* Batch() const noexcept { return batch_; }
    std::size_t ClipDepth() const noexcept { return clips_.size(); }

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
    // 闭合多边形填充：每个点先按当前矩阵变换再三角化，因此旋转后的路径仍然正确；
    // 耳切法处理凹简单多边形，自相交输入退化为扇形三角化而不是被丢弃。
    // 渐变与位图画刷在这里按自身纯色参与填充，路径本身不参与渐变插值。
    // Closed polygon fill: every point is transformed by the current matrix before triangulation, so rotated
    // paths stay correct. Ear clipping handles concave simple polygons and a self-intersecting input degrades to a
    // fan instead of being dropped. A gradient or bitmap brush contributes its own solid color here; the path
    // itself carries no gradient interpolation.
    void FillPath(const Point* points, unsigned count, Brush* brush);
    // 折线描边：每条边一个线段实例，内部顶点补圆形连接，开放路径两端补圆形端帽；closed 为真时自动闭合。
    // Polyline stroke: one segment instance per edge, a round join per interior vertex and a round cap at each end
    // of an open path; closed adds the closing edge.
    void DrawPath(const Point* points, unsigned count, Brush* brush, float stroke, bool closed);
    // 网格填充：直通绘制目标自己的三角形发射器，让 CRIMSON_DRAW_MESH 在直通路线上也能绘制。
    // 顶点位置先按当前变换落到设备空间、当前不透明度折进每个角的 alpha，之后走与实例批次同一条
    // kind 8 发射（GpuDrawBatch::Mesh），两条路线外观一致。返回假表示发射失败（例如图集放不下纹理），
    // 与实例批次路线 AddMesh 失败让整批返回 0 的口径一致。
    // Mesh fill: the direct drawing target's own triangle emitter, letting CRIMSON_DRAW_MESH draw on the direct
    // route too. Vertex positions are transformed into device space and the active opacity folds into every
    // corner alpha, then the same kind 8 emission as the instance batch runs (GpuDrawBatch::Mesh), so both routes
    // look identical. A false result means the emission failed (for example the atlas cannot hold the texture),
    // matching the instance-batch route where an AddMesh failure returns 0 for the whole batch.
    bool FillMesh(const CrimsonDrawCommand& command);
    // 提交公共绘制命令：已经按公共命令思考的宿主代码走同一条 Append，测试也能让两条路径共用一个批次。
    // 返回值是批次的接受标志，与 GpuDrawBatch::Append 一致。
    // Submit public draw commands: host code that already thinks in public commands takes the same Append, and a
    // test can drive both paths against one batch. The result is the batch's accepted flag, as Append returns it.
    bool Submit(const CrimsonDrawCommand* commands, unsigned count);
    // Mod-callback submission: same Append as Submit, but the resident image provider is supplied
    // by the caller (API LookupResidentImage) instead of being overwritten with the host provider.
    bool SubmitWithProvider(const CrimsonDrawCommand* commands, unsigned count,
                            rendering::GpuDrawBatch::ImageProvider provider, void* context);
    // 常驻图像提供者：公共命令 CRIMSON_DRAW_IMAGE 只携带身份，批次第一次遇到某个身份时来这里取像素。
    // 宿主在装好登记表之后调用一次即可，之后每帧的常驻图像命令不再传输像素。
    // Resident image provider: the public CRIMSON_DRAW_IMAGE command carries an identity only, and the batch asks
    // here for the pixels the first time it meets one. The host installs it once next to its registry, and resident
    // image commands stop moving pixels afterwards.
    void SetImageProvider(rendering::GpuDrawBatch::ImageProvider provider, void* context);

    // 公共命令路径：打开后本绘制目标的绘制调用改为发出公共命令，与模组走同一条提交入口与同一份实例列表。
    // 表达不了的调用按缺口计数并回退到私有发射，因此外观不变；统计由调用方持有，便于逐页核对覆盖范围。
    // Public command route: while it is open this drawing target emits public commands instead of private instances,
    // taking the same submission entry and the same instance list a mod uses. A call the command set cannot express
    // is counted as a gap and falls back to the private emitter, so the look never changes; the caller owns the
    // counters and can check coverage page by page.
    void BeginPublicRoute(PublicRouteStats* stats = nullptr);
    void EndPublicRoute();
    bool PublicRouteActive() const noexcept { return publicRoute_; }
    // 兼容开关：关掉后即使页面要求公共命令路径也按私有发射记录，出问题时一次调用即可退回旧记录方式。
    // Compatibility switch: turning it off records through the private emitter even when a page asks for the public
    // route, so a problem reverts the recording style with one call.
    static void SetPublicRouteEnabled(bool enabled) noexcept;
    static bool PublicRouteEnabled() noexcept;
    // 文字路径开关：打开后文字也走公共文字命令，逐行自行排版；默认关闭，先由测试量出与宿主排版的差。
    // Text route switch: when open, text also goes through the public text command, which lays lines out itself. It
    // defaults to off so a test measures the delta against the host layout first.
    static void SetPublicRouteText(bool enabled) noexcept;
    static bool PublicRouteText() noexcept;
    // 常驻图像提供者的调用次数：把“登记一次，之后每帧一条命令”从读代码变成测试可以打印的证据。
    // Invocation count of the resident image provider: turns "registered once, then one command per frame" from a
    // claim read out of the batch code into evidence a test can print.
    static std::uint64_t ImageProviderCalls() noexcept;
    // 当前统计；未打开公共命令路径时返回全零的静态对象。
    // The active counters, or a zeroed static object while the public route is closed.
    const PublicRouteStats& RouteStats() const noexcept;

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

    // decoration 为位掩码：1 阴影、2 描边、4 仅阴影；阴影为 2px 偏移加九点模糊核，
    // 描边为九邻域膨胀核，strokeAlpha 为描边 alpha（0 表示不描边）。
    // ex 携带 API 扩展装饰（加粗与按宽度/颜色描边，来自 CrimsonDrawTextParams 新增尾字段），
    // 透传给实例批次的 AddLayout；公共文字路线表达不了它时回退私有发射。
    // decoration is a bitmask: 1 shadow, 2 stroke, 4 shadow only; the shadow is a 2px offset with the nine-tap
    // blur kernel, the stroke the nine-neighbour dilation kernel, and strokeAlpha is the stroke alpha (0 disables).
    // ex carries the API extra decoration (bold and width/color stroke, from the new tail fields of
    // CrimsonDrawTextParams) through to the instance batch's AddLayout; the public text route falls back to the
    // private emitter when it cannot express it.
    void DrawTextLayout(const Point& origin, TextLayoutView* layout, Brush* brush, int decoration = 0,
                        float strokeAlpha = 102.0f / 255.0f, const TextStyleEx* ex = nullptr);
    // 一次性排版并绘制；返回排版结果供调用方复用度量。
    TextLayoutView* CreateTextLayout(std::wstring_view text, TextFormat* format, float maxWidth, float maxHeight);
    void DrawText(std::wstring_view text, TextFormat* format, const Rect& box, Brush* brush);

    void PushAxisAlignedClip(const Rect& rect);
    bool PushEllipseClip(const Rect& rect);
    bool PushPathClip(const CrimsonPathPoint* points, unsigned count, const Rect& bounds);
    void PopAxisAlignedClip();
    void PushLayer(float opacity);
    // 兼容 Direct2D 的图层调用形状：不透明度取参数，图层句柄可忽略。
    // Compatible with the Direct2D layer call shape: opacity comes from the argument and the handle may be null.
    void PushLayer(float opacity, Layer*) { PushLayer(opacity); }
    // 后端拿不到滤镜时怎么办，由调用点显式选择，因此没有默认值。
    // What a backend does when it cannot run the filters, chosen explicitly at the call site, hence no default.
    enum class LayerFallback { DrawUnfiltered, Skip };
    // 带滤镜的图层：范围与滤镜一起进入实例批次，模糊、投影与颜色矩阵由记录器执行；不透明度栈的语义与
    // 无滤镜重载完全一致。includeGameFrame 声明游戏帧底图：后端本帧拷下副本时把游戏画面铺进层目标，
    // 滤镜因此连背景一起处理；取不到时按 fallback 降级。
    // A filtered layer: bounds and filters enter the instance batch together and the recorder runs the blur, the
    // drop shadow and the colour matrix; the opacity stack keeps exactly the plain overload's behaviour.
    // includeGameFrame declares a game-frame backdrop: when the backend took a copy this frame, the game frame
    // is seeded into the layer target so filters process the background too; when it is unavailable the layer
    // degrades per fallback.
    void PushLayer(const Rect& bounds, float opacity, const CrimsonLayerFilter* filters, unsigned filterCount,
                   LayerFallback fallback, bool includeGameFrame = false);
    void PopLayer();

private:
    Rect TransformRect(const Rect& rect) const;
    // 当前裁剪矩形；空栈返回空指针表示不裁剪。
    // The active clip rectangle, or null when the stack is empty.
    const Rect* Clips() const noexcept { return clips_.empty() ? nullptr : &clips_.back(); }
    void Emit(const Rect& rect, const Color& color, float kind, float stroke, float radius, const Rect* clip);
    // 变换含旋转时，包围框会把内容画成盒子；此时按真实角点改用三角形与路径图元发射。
    // 仅平移与轴向缩放的变换继续走 Emit 的轴对齐快路径，逐帧记录与之前完全一致。
    // With rotation the bounding box would turn the shape into a box, so the real corners go out as triangles and
    // path primitives instead. A translation or axis-scaling transform keeps Emit's axis-aligned fast path, so an
    // unrotated frame records exactly what it recorded before.
    void EmitRotated(const Rect& rect, const Color& color, float kind, float stroke, float radius,
                     const Rect* clip);
    void FillRectangleBitmap(const Rect& rect, Brush* brush);

    // 公共命令路径的发射器：返回真表示这次调用已经由公共命令表达（或按空几何跳过），
    // 返回假表示命令集表达不了，调用方回退到私有发射，缺口已在此计数。
    // Emitters for the public command route: a true result means the call was expressed by public commands (or
    // skipped because the geometry is empty), and a false result means the command set cannot express it, so the
    // caller falls back to the private emitter with the gap already counted.
    bool RouteShape(const Rect& rect, const Color& color, float kind, float stroke, float radius, const Rect* clip);
    bool RouteLine(const Point& a, const Point& b, const Color& color, float stroke);
    bool RouteFillRectangle(const Rect& rect, Brush* brush);
    bool RouteGradient(const Rect& rect, const Color& start, const Color& end, bool vertical);
    bool RoutePath(const Point* points, unsigned count, const Color& color, float stroke, bool closed, bool fill);
    // 状态命令：裁剪栈就是公共命令里的裁剪状态，弹栈时恢复上一层。
    // State commands: the clip stack is the public clip state and popping restores the previous level.
    bool RouteText(const Point& origin, const TextLayoutView* layout, const Color& color, int decoration,
                   const TextStyleEx* ex = nullptr);
    // 常驻图像命令：按位图标识绘制，源矩形、乘算色与不透明度都由调用方给出。
    // Resident image command: draws by bitmap identity with the source box, tint and opacity supplied by the caller.
    bool RouteBitmap(Bitmap* bitmap, const Rect& destination, const Rect& source, const Color& tint);
    bool RoutePushClip(const Rect& rect);
    bool RoutePushEllipseClip(const Rect& rect);
    void RoutePopClip();
    void CountGap(unsigned PublicRouteStats::*counter);

    rendering::GpuDrawBatch* batch_ = nullptr;
    rendering::FontStack* fonts_ = nullptr;
    unsigned width_ = 0;
    unsigned height_ = 0;
    Matrix transform_{};
    bool aliased_ = false;
    std::vector<Rect> clips_;
    std::vector<bool> ellipseClips_;
    std::vector<float> layers_;
    // 每层的作用域：0 只压不透明度（旧形状），1 记了公共图层命令，2 记了裁剪。
    // Per-layer scope: 0 pushed opacity only (the old shape), 1 recorded a public layer command, 2 recorded a clip.
    std::vector<unsigned char> layerScopes_;
    // 已经记下的公共图层层数，用于在层深上限处退回纯不透明度，而不是让整批被拒。
    // Public layer depth already recorded, so hitting the depth limit falls back to plain opacity instead of
    // letting the batch reject everything.
    unsigned layerDepth_ = 0;
    float opacity_ = 1.0f;
    // 公共命令路径开关与统计；统计对象由调用方持有，缺省落在绘制目标自己身上。
    // Public route switch and counters; the caller owns the counter object and it defaults to the target's own.
    bool publicRoute_ = false;
    PublicRouteStats* routeStats_ = nullptr;
    PublicRouteStats localRouteStats_{};
    PublicRouteStats emptyRouteStats_{};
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
