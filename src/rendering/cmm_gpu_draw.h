#pragma once

#include "crimson_mod_menu_api.h"
#include "cmm_native_text.h"
#include "cmm_text_layout.h"
#include "cmm_text_params.h"
#include "overlay/ui/cmm_ui_text_shadow.h"

#include <d3d11.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>
#include <unordered_map>

namespace cmm::rendering {

// 命名离屏表面的名称常量："@aux" 与 "@aux2" 是可写的离屏渲染目标，"@background" 是只读表面，
// 采样 Present 后端拷下的游戏帧副本（与 include_game_frame 图层底图同一份副本）。三处名称判断
// （批次校验、公开提交路由、两个后端的渲染期）都引用这里的常量，避免字面量漂移。
// Named offscreen surface name constants: "@aux" and "@aux2" are writable offscreen render targets,
// "@background" is a read-only surface sampling the game-frame copy the Present backend captures (the
// same copy that seeds include_game_frame layer backdrops). Every name check (batch validation, the
// public submission route, both backends at render time) references these constants so the literals
// cannot drift apart.
inline constexpr char kSurfaceAux[] = "@aux";
inline constexpr char kSurfaceAux2[] = "@aux2";
inline constexpr char kSurfaceBackground[] = "@background";

// 滤镜常量：两个后端共用同一份打包，字段次序与滤镜着色器的 b0 一一对应。
// Filter constants: one packing shared by both backends, matching the filter shader's b0 field order.
struct FilterConstants {
    float dst[4];        // xy 目标区域左上角像素，zw 目标区域宽高
    float src[4];        // xy 源区域左上角像素，zw 源区域宽高
    float params[4];     // x 模式，y 采样步数，z sigma，w 矩阵混合比（模式 2）或噪点强度（模式 3）
    float dir[4];        // xy 采样方向，z 噪点种子（模式 3），w 保留
    float tint[4];       // 投影颜色，直通 alpha
    float size[4];       // xy 源纹理尺寸，zw 目标纹理尺寸
    float offset[4];     // xy 投影偏移像素，zw 保留
    float matrix[5][4];  // 5x4 颜色矩阵（5 行 4 列），行主序，最后一行是加性偏移
                         // 5x4 colour matrix (5 rows, 4 columns), row major, last row additive
};
static_assert(sizeof(FilterConstants) == 12 * 16, "filter constants must match the HLSL block");

// 滤镜模式：与滤镜着色器的分支一一对应。
// Filter modes, one to one with the filter shader's branches.
enum class FilterMode : std::uint32_t { Blur = 0, Shadow = 1, Grade = 2, Noise = 3 };

// 混合模式：作为绘制参数随实例携带，落在实例参数块里唯一空闲的第四个 float，
// 因此实例布局不变。模式在录制期随实例分组，提交时每种连续模式一次绘制调用。
// Blend mode: carried as a drawing parameter on each instance in the parameter block's only unused fourth
// float, so the instance layout does not change. The mode groups instances while recording and each
// continuous stretch of equal mode costs one draw call at submission.
enum class BlendMode : std::uint32_t {
    Normal = 0,   // 预乘 src over dst，既有默认行为
                  // Premultiplied source over destination, the existing default
    Multiply,     // 正片叠底，用于贴图着色
                  // Multiply, for tinting artwork
    Screen,       // 滤色，用于提亮
                  // Screen, for lightening
    Add,          // 加色，用于发光
                  // Add, for glow
    DstOut,       // 目标保留源未覆盖的部分，用于挖孔
                  // Destination keeps what the source does not cover, for cut-outs
    DstIn,        // 目标乘以源 alpha，用于模板
                  // Destination times source alpha, for stencils
    SrcIn,        // 源乘以目标 alpha，用于在模板内绘制
                  // Source times destination alpha, for drawing inside a stencil
    Clear, Src, Dst, DstOver, SrcOut, SrcAtop, DstAtop, Xor,
    Count
};
constexpr unsigned kBlendModeCount = static_cast<unsigned>(BlendMode::Count);

// CPU 批次在提交期间复制模组数据。GPU 用实例带生成两个三角形。
// The CPU batch copies mod data during submission. The GPU generates two triangles per instance.
class GpuDrawBatch {
public:
    static constexpr unsigned AtlasWidth = 2048;
    static constexpr unsigned AtlasHeight = 2048;
    // 界面位图独立于字形图集常驻，跨帧不重传。图集是一张纹理数组：每片是独立的 2048x2048 BGRA8（16MB），
    // 货架装包在当前片装不下时按需追加新切片，最多 2048 片（D3D11/D3D12 纹理数组上限）；只有触顶仍放不下
    // 才挂起帧边界重排并跳过当条登记，常规多模组场景不会再出现“每帧重排、图像被跳过”。每片拥有独立的
    // 0..1 UV 空间，kind 6 实例携带 sliceIndex 指向所在切片，着色器按 float3(uv, slice) 采样，因此加片
    // 不影响任何已发射实例的 UV，也绝不需要重缩放。容量只增不减（保留高水位），帧边界重排只清内容不清容量。
    // UI bitmaps live in their own resident atlas so they are not re-uploaded per frame. The atlas is a
    // texture array: each slice is an independent 2048x2048 BGRA8 texture (16MB), and shelf packing that no
    // longer fits in the current slice appends a new slice on demand, up to 2048 slices (the D3D11/D3D12
    // array cap); only hitting the cap with no fit pends a frame-boundary repack and skips that one
    // registration, so routine multi-mod scenarios no longer see per-frame repacks with skipped images.
    // Every slice owns an independent 0..1 UV space and each kind 6 instance carries a sliceIndex pointing at
    // its slice, sampled as float3(uv, slice), so adding slices never affects the UVs of already-emitted
    // instances and no rescaling is ever needed. Capacity only grows (high-water mark retained) and a
    // frame-boundary repack clears contents but never capacity.
    static constexpr unsigned UiAtlasWidth = 2048;
    static constexpr unsigned UiAtlasHeight = 2048;
    // 纹理数组的硬上限：D3D11/D3D12 纹理数组最多 2048 片。
    // Hard cap of the texture array: D3D11/D3D12 allow at most 2048 array slices.
    static constexpr unsigned UiAtlasMaxSlices = 2048;
    // 界面图集总字节预算：格式上限允许 2048 片 × 16MiB ≈ 32GiB，对目标机器而言完全不现实；
    // 切片数同时受这道总预算约束（CPU 向量与 GPU 纹理数组各占一份）。
    // Total byte budget for the UI atlas: the format cap alone would allow 2048 slices x 16 MiB ≈ 32 GiB,
    // which is unrealistic for the target machines; the slice count is also bounded by this budget (the CPU
    // vector and the GPU texture array each hold one copy).
    static constexpr std::uint64_t UiAtlasByteBudget = 512ull * 1024 * 1024;
    static constexpr unsigned UiAtlasBudgetSlices =
        static_cast<unsigned>(UiAtlasByteBudget / (std::uint64_t(UiAtlasWidth) * UiAtlasHeight * 4));
    GpuDrawBatch() = default;
    explicit GpuDrawBatch(unsigned uiAtlasSliceLimit)
        : uiAtlasSliceLimit_(std::clamp(uiAtlasSliceLimit, 1u, UiAtlasBudgetSlices)) {}
    // kind 6 实例 sliceIndex 的哨兵值：表示本实例不采样图集数组，走 t2 的二维表面采样路径
    // （命名离屏表面、图层合成与游戏帧副本）。作为成员默认值，新建实例默认走表面路径，位图发射点再改写。
    // Sentinel sliceIndex for kind 6 instances: the instance samples no atlas array slice and takes the t2 2D
    // surface path (named offscreen surfaces, layer composites, game-frame copy). As a member default, fresh
    // instances take the surface path unless a bitmap emitter overwrites it.
    static constexpr std::uint32_t kUiSliceNone = 0xFFFFFFFFu;
    static constexpr unsigned MaxInstances = 524288;
    static constexpr unsigned MaxClipPathVertices = CRIMSON_DRAW_MAX_COMMANDS * CRIMSON_DRAW_MAX_CLIP_PATH_POINTS;
    // 内部路径点数上限：批次与绘制目标共用这一个数，高于 ABI 的 CRIMSON_DRAW_MAX_PATH_POINTS(1024)。
    // The internal path point cap, shared by the batch and the drawing target, above the ABI's
    // CRIMSON_DRAW_MAX_PATH_POINTS (1024).
    static constexpr unsigned MaxPathPoints = 4096;

    struct Instance {
        float bounds[4];
        float color[4];
        float params[4];
        // 图集 UV 矩形；细分路径三角形借前三项存储顶点覆盖率。
        // Atlas UV rectangle; tessellated path triangles store their vertex coverage in the first three entries.
        float texture[4];
        float clip[4];
        // 旋转位图的 UV 基底：xy 为左上角出发的第一条边向量，zw 为第二条边向量，原点取 bounds 的左上角。
        // 全零表示未旋转，着色器据此继续走原来的轴对齐矩形路径，因此轴对齐位图逐像素不变。
        // UV basis for a rotated bitmap: xy holds the first edge vector from the top-left corner, zw the second,
        // with the origin in bounds.xy. All zero means unrotated, and the shader keeps the original axis-aligned
        // rectangle path, so axis-aligned bitmaps stay pixel-identical.
        float uvBasis[4];
        float color1[4];
        float color2[4];
        float meshUv0[2];
        float meshUv1[2];
        float meshUv2[2];
        float gradientBounds[4];
        float gradientAxis;
        float gradientTiling;
        float gradientScale;
        float gradientOffset;
        std::uint32_t gradientEnabled;
        std::uint32_t clipDescriptorIndices[CRIMSON_MAX_CLIP_DEPTH];
        std::uint32_t clipDescriptorCount;
        // 界面图集切片序号（kind 6 位图实例）：本实例位图所在的切片；kUiSliceNone 表示走 t2 二维表面路径。
        // 尾部填充让结构体大小保持 16 的整数倍（240 字节），与着色器 StructureBuffer 的步长一致。
        // UI atlas slice index (kind 6 bitmap instances): the slice this instance's bitmap lives in;
        // kUiSliceNone takes the t2 2D surface path. Tail padding keeps the struct size a multiple of 16
        // (240 bytes), matching the shader structured-buffer stride.
        std::uint32_t sliceIndex = kUiSliceNone;
        std::uint32_t instancePadding[3];
    };
    struct ClipDescriptor {
        float bounds[4];
        std::uint32_t kind;
        std::uint32_t pathOffset;
        std::uint32_t pathCount;
        std::uint32_t reserved;
    };
    struct LayerOperation {
        std::uint32_t kind = 0;
        std::uint32_t instanceIndex = 0;
        std::uint32_t endOperationIndex = 0xffffffffu;
        std::uint32_t endInstanceIndex = 0;
        BlendMode blend = BlendMode::Normal;
        CrimsonLayerEffect layer{};
        std::vector<CrimsonLayerFilter> filters;
        // 调用点声明的回退：后端无法执行滤镜时跳过整层，而不是不带滤镜绘制。
        // The caller's declared fallback: skip the whole layer when the backend cannot run its filters instead
        // of drawing it unfiltered.
        bool skipWhenUnsupported = false;
        // 滤镜链超过声明上限时保留图层本身，但按无滤镜绘制，并由记录器报一次原因。
        // A chain past the declared cap keeps the layer but draws it unfiltered, with the reason logged once by
        // the recorder.
        bool filtersRejected = false;
        // 滤镜声明本身不合法（struct_size 越界或 edge 超出 CrimsonBlurEdge）：记录器报独立的原因。
        // The filter declaration itself was malformed (struct_size out of range or edge outside
        // CrimsonBlurEdge): the recorder reports a distinct reason.
        bool filtersMalformed = false;
        // ---- 命名离屏表面字段（kind 21/22/23）----
        // Named offscreen surface fields (kinds 21/22/23). These stay zero for layer operations.
        // 表面名称："@aux"、"@aux2" 或只读的 "@background"；空串表示未指定。
        // Surface name: "@aux", "@aux2" or the read-only "@background"; empty means unspecified.
        std::string surfaceName;
        // OFFSCREEN_BEGIN 时按 color 清屏（CRIMSON_PAINT_CLEAR）。
        // Clear the surface to clearColor on OFFSCREEN_BEGIN (CRIMSON_PAINT_CLEAR).
        bool clearSurface = false;
        CrimsonColorRGBA clearColor{};
        // SURFACE_REGION 的采样源矩形（像素坐标）；全零表示整张表面。
        // SURFACE_REGION sampling source rect in pixels; all zero takes the whole surface.
        Rect surfaceSource{};
        // SURFACE_REGION 的目标矩形（设备坐标，记录时已按当前变换落点）。
        // SURFACE_REGION destination rect in device space, transformed at record time.
        Rect surfaceBounds{};
        // SURFACE_REGION 绕目标中心的逆旋转角，弧度。
        // SURFACE_REGION counter-rotation about the destination centre, in radians.
        float surfaceRotation = 0.0f;
        // SURFACE_REGION 的乘算色与不透明度。
        // SURFACE_REGION multiply tint and opacity.
        CrimsonColorRGBA surfaceTint{};
        float surfaceOpacity = 1.0f;
    };

    void Begin(NativeFont* font);
    bool Append(const CrimsonDrawCommand* commands, std::uint32_t count);
    bool AppendSubmission(const CrimsonDrawCommand* commands, std::uint32_t count);
    // 当前绘制参数的混合模式：此后发射的每个实例都把它写进 params[3]，直到再次改变。
    // Blend mode of the current drawing parameters: every instance emitted afterwards carries it in params[3]
    // until it changes again.
    void SetBlendMode(BlendMode mode) noexcept { blend_ = mode; }
    BlendMode CurrentBlendMode() const noexcept { return blend_; }
    // 当前抗锯齿模式：为真时此后发射的每个实例把标记写进 gradientEnabled 的最高位，着色器据此关闭解析抗锯齿。
    // Current antialias mode: when true, every instance emitted afterwards carries the flag in the top bit of
    // gradientEnabled, and the shader disables analytical antialiasing for hard edges.
    void SetAliased(bool aliased) noexcept { aliased_ = aliased; }
    bool CurrentAliased() const noexcept { return aliased_; }
    // 当前变换：公共状态命令 CRIMSON_DRAW_STATE_TRANSFORM 的落点。压栈时用「子变换 * 当前变换」复合，
    // 与绘制目标的 SetTransform 顺序一致：子变换先作用于几何，外层变换后作用。
    // The active transform, where the public CRIMSON_DRAW_STATE_TRANSFORM state lands. A push composes it as
    // "child * current", the same order Surface::SetTransform uses: the child acts on geometry first and the outer
    // transform acts afterwards.
    const Matrix& CurrentTransform() const noexcept { return transform_; }
    void SetTransform(const Matrix& transform) noexcept { transform_ = transform; }
    // 当前不透明度：公共状态命令 CRIMSON_DRAW_STATE_OPACITY 的落点，压栈相乘、弹出还原，乘进实例 alpha。
    // The active opacity, where CRIMSON_DRAW_STATE_OPACITY lands: pushes multiply, pops restore, and it multiplies
    // into each instance's alpha.
    float CurrentOpacity() const noexcept { return opacity_; }
    void SetOpacity(float opacity) noexcept { opacity_ = std::clamp(opacity, 0.0f, 1.0f); }
    // 双色线性渐变矩形：vertical 为真时沿垂直方向插值，供渐隐线与底部渐隐带使用。
    // Two-stop linear gradient rectangle; vertical selects the gradient axis, used by fade lines and the bottom fade band.
    bool Gradient(float left, float top, float right, float bottom,
                  CrimsonColorRGBA start, CrimsonColorRGBA end, bool vertical);
    // 绑定多字体回退栈，供已排版文字逐字形选择字面。
    // Bind the fallback font stack so laid-out text can pick a face per glyph.
    void SetFonts(const FontStack* fonts) noexcept { fonts_ = fonts; }
    bool FontsBound() const noexcept { return fonts_ != nullptr; }
    // 绘制排版结果：逐字形写入图集并生成实例。
    // decoration 为位掩码：1 阴影、2 描边、4 仅阴影；scale 为设备像素缩放，字形按字号乘以该值栅格化。
    // 阴影走九点 [1,2,1]/16 模糊核（偏移与采样间距按 scale 缩放），描边走九邻域最大覆盖率膨胀核，
    // strokeAlpha 为描边 alpha（0 表示不描边）。
    // ex 携带 API 扩展装饰（CrimsonDrawTextParams 的 bold/stroke_width/stroke_color）：加粗标记并进每个
    // 发射变体的位 31，stroke_width>0 时在填充之外追加一层按 scale 换算半径、指定颜色的膨胀描边。
    // Draw a laid-out paragraph, rasterizing each glyph into the atlas.
    // decoration is a bitmask: 1 shadow, 2 stroke, 4 shadow only; scale is the device-pixel zoom.
    // The shadow takes the nine-tap [1,2,1]/16 blur kernel (offset and sampling distance scale with scale), the
    // stroke the nine-neighbour max-coverage dilation kernel, and strokeAlpha is the stroke alpha (0 disables it).
    // ex carries the API extra decoration (bold/stroke_width/stroke_color of CrimsonDrawTextParams): the bold
    // flag rides in bit 31 of every emitted variant, and stroke_width > 0 appends a dilation stroke whose radius
    // is stroke_width scaled by scale, in the requested color, in addition to the fill.
    bool AddLayout(const TextLayout& layout, float originX, float originY, float scale, CrimsonColorRGBA color,
                   const Rect& clip, int decoration = 0, const FontStack* layoutFonts = nullptr,
                   float strokeAlpha = 102.0f / 255.0f, const TextStyleEx* ex = nullptr, bool applyClip = true);
    // 直接追加图形实例：kind 0 矩形/圆角、1 椭圆、2 线段；clip 为空表示不裁剪。
    // Append a shape instance straight from the UI drawing target: kind 0 rect/rounded, 1 ellipse, 2 line;
    // a null clip means no clipping.
    bool Shape(const Rect& bounds, CrimsonColorRGBA color, float kind, float stroke, float radius,
               const Rect* clip) {
        if (instances_.size() >= MaxInstances) return acceptedAll_ = false;
        const std::size_t first = instances_.size();
        CrimsonDrawCommand command{};
        command.left = bounds.left;
        command.top = bounds.top;
        command.right = bounds.right;
        command.bottom = bounds.bottom;
        Quad(bounds.left, bounds.top, bounds.right, bounds.bottom, color, kind, stroke, radius, nullptr, &command);
        if (clip) {
            auto& instance = instances_.back();
            instance.clip[0] = clip->left;
            instance.clip[1] = clip->top;
            instance.clip[2] = clip->right;
            instance.clip[3] = clip->bottom;
        }
        ApplyClipState(first);
        return true;
    }
    // 三角形图元（kind 7）：顶点不按包围框语义解释，而是逐点存放 —— p0 占用 bounds 的左上、
    // p1 占用 bounds 的右下、p2 占用 params 的 yz，因此不新增实例字段。
    // 像素着色器用重心坐标做内测，并按 1 像素解析抗锯齿给出覆盖率，输出为预乘颜色。
    // Triangle primitive (kind 7): the vertices carry no bounding-box meaning; p0 lives in bounds.xy, p1 in
    // bounds.zw and p2 in params.yz, so no instance field is added. The pixel shader inside-tests with
    // barycentric coordinates and derives coverage from an analytical one-pixel edge, writing premultiplied color.
    // 零面积三角形直接跳过（它本来也画不出像素），非有限坐标则让整批失败。
    // A zero-area triangle is skipped because it could not cover a pixel anyway; non-finite input fails the batch.
    bool Triangle(const Point& p0, const Point& p1, const Point& p2, CrimsonColorRGBA color, const Rect* clip);
    // 网格三角形发射器：实例批次路线（AddMesh）与直通绘制目标（Surface::FillMesh）共用同一条发射。
    // 纹理分配进主图集，每个三角形录成一个 kind 8 实例 —— 逐角颜色落在 color/color1/color2，
    // 逐角图集 uv 落在 meshUv0/1/2，因此两条路线的外观逐像素一致。
    // Mesh triangle emitter shared by the instance-batch route (AddMesh) and the direct drawing target
    // (Surface::FillMesh): the texture is allocated in the main atlas and each triangle records one kind 8
    // instance, with per-corner colours in color/color1/color2 and per-corner atlas uvs in meshUv0/1/2, so both
    // routes look pixel-identical.
    // 顶点位置必须已经是设备空间，调用方已把不透明度折进逐角 alpha；clip 是显式裁剪矩形，空指针表示不裁剪。
    // Positions must already be in device space with any opacity folded into the corner alphas by the caller;
    // clip is the explicit clip rectangle, null meaning no clip.
    bool Mesh(const CrimsonDrawMeshVertex* vertices, std::uint32_t vertexCount, const std::uint32_t* indices,
              std::uint32_t indexCount, const std::uint8_t* pixels, unsigned pixelWidth, unsigned pixelHeight,
              unsigned stride, const Rect* clip);
    // 按非零环绕规则生成填充三角形。
    // Tessellate a fill using the nonzero winding rule.
    bool FillPath(const Point* points, unsigned count, CrimsonColorRGBA color, const Rect* clip);
    // 将圆角连接和端帽合并进描边轮廓，再生成共享边的三角形。
    // Merge round joins and caps into the stroke outline and tessellate it into adjacent triangles.
    bool StrokePath(const Point* points, unsigned count, CrimsonColorRGBA color, float stroke, bool closed,
                    const Rect* clip);
    // 注册一张常驻界面位图；id 与 revision 不变时不重复上传。
    // Register a resident UI bitmap; it is not re-uploaded while id and revision stay the same.
    // id 由位图自身给出且进程内唯一，因此释放后地址被复用的新位图不会命中旧图集区域。
    // The id comes from the bitmap and is process-wide unique, so a new bitmap at a reused address misses the old region.
    bool AddUiBitmap(std::uint64_t id, const std::uint8_t* pixels, unsigned width, unsigned height,
                     unsigned stride, std::uint64_t revision);
    // 用常驻界面位图填充目标矩形；source 为像素源矩形，tint 在合成前乘算。
    // Fill the target rectangle from a resident UI bitmap; source is the pixel source rectangle and
    // tint multiplies before compositing.
    bool UiQuad(std::uint64_t id, float left, float top, float right, float bottom,
                const Rect& source, CrimsonColorRGBA tint, const Rect& clip);
    // 常驻图像提供者：把 CRIMSON_DRAW_IMAGE 的标识映射到像素、尺寸、行距与版本。
    // 只有首次用到某个标识时才向提供者索取像素，之后每帧只发一条命令，因此不会重复上传。
    // The resident image provider maps a CRIMSON_DRAW_IMAGE identity to pixels, size, stride and revision. The
    // pixels are fetched only the first time an identity is used, so later frames cost one command and no
    // upload.
    using ImageProvider = bool (*)(void* context, std::uint64_t id, const std::uint8_t** pixels,
                                  unsigned* width, unsigned* height, unsigned* stride, std::uint64_t* revision);
    void SetImageProvider(ImageProvider provider, void* context) noexcept {
        imageProvider_ = provider;
        imageContext_ = context;
    }
    // 旋转后的界面位图：四个角按真实位置给出（左上、右上、右下、左下），uv 由角点插值，
    // 贴图块与 UiQuad 完全相同；任意平行四边形都成立，旋转图片与四边形映射因此共用同一条路径。
    // A rotated UI bitmap: the four corners arrive in their real places (top-left, top-right, bottom-right,
    // bottom-left) with the uv interpolated from them and the same atlas block as UiQuad. Any parallelogram works,
    // so rotated images and quad mapping share one path.
    bool UiQuadCorners(std::uint64_t id, const Point& topLeft, const Point& topRight, const Point& bottomRight,
                       const Point& bottomLeft, const Rect& source, CrimsonColorRGBA tint, const Rect& clip);
    const std::vector<std::uint8_t>& UiAtlas() const noexcept { return uiAtlas_; }
    // 当前已分配的切片数（空图集为 0）：像素按切片首尾相接存放在 UiAtlas() 里，后端纹理数组的切片数与
    // 上传范围都按它取值。
    // Number of allocated slices (0 while empty): pixels are stored slice after slice in UiAtlas(), and both
    // the backend texture array's slice count and the upload range read it.
    unsigned UiAtlasSlices() const noexcept { return uiSliceCount_; }
    const std::vector<ClipDescriptor>& ClipDescriptors() const noexcept { return clipDescriptors_; }
    // 形状裁剪描述符通过区间引用裁剪顶点缓冲（着色器 t4）。
    // Shape clip descriptors refer to ranges in the clip vertex buffer (shader t4).
    const std::vector<Point>& ClipPathVertices() const noexcept { return clipPathVertices_; }
    // 界面图集内容版本；上传端只在版本变化时重传。
    // Revision of the UI atlas contents; the upload path only re-sends on change.
    std::uint64_t UiRevision() const noexcept { return uiRevision_; }
    std::uint64_t UiUploadRevision() const noexcept { return uiUploadRevision_; }
    // 容量测量：自上次重排以来尝试登记的字节数、货架行高水位、本批次分配失败次数。
    // Capacity measurement: bytes attempted since the last repack, shelf row high-water mark, and
    // allocation failures on this batch.
    std::uint64_t UiDemandBytes() const noexcept { return uiDemandBytes_; }
    unsigned UiPeakRows() const noexcept { return uiPeakRows_; }
    unsigned UiFullCount() const noexcept { return uiFullCount_; }
    const std::vector<Instance>& Instances() const noexcept { return instances_; }
    const std::vector<LayerOperation>& LayerOperations() const noexcept { return layerOperations_; }
    // 本批录进的图层是否有声明 include_game_frame、或有采样 "@background" 的表面区域：录制时缓存，
    // Present 后端每帧读取一次，作为下一帧游戏帧副本的需求声明（DeclareGameFrameDemand），因此拷贝
    // 决策本身不扫描层表。两种需求共用同一份副本。
    // Whether any layer recorded into this batch declared include_game_frame or any surface region samples
    // "@background": cached at record time and read once per frame by the Present backend as the next
    // frame's copy-demand declaration (DeclareGameFrameDemand), so the copy decision itself never walks
    // the layer table. Both demands share the one copy.
    bool GameFrameRequested() const noexcept { return gameFrameRequested_; }
    const std::vector<std::uint8_t>& Atlas() const noexcept { return atlas_; }
    unsigned GlyphRows() const noexcept { return glyphRows_; }
    unsigned GlyphShelfStart() const noexcept { return glyphY_; }
    unsigned GlyphAtlasEnd() const noexcept { return glyphY_ + glyphRowHeight_; }
    std::uint64_t GlyphRevision() const noexcept { return glyphRevision_; }
    // 同一代际中已封闭的字形货架不可变，当前货架仍可横向加入新字形。
    // Closed glyph shelves are immutable within a generation, while the current shelf can gain more glyphs.
    std::uint64_t GlyphGeneration() const noexcept { return glyphGeneration_; }
    unsigned ImageFirstRow() const noexcept { return imageY_; }
    bool AcceptedAll() const noexcept { return acceptedAll_; }
    void SetFont(NativeFont* font);

private:
    struct Region { unsigned x, y, width, height; };
    void SetUiTexture(Instance& instance, const Region& region, const Rect& source);
    struct CachedGlyph { Region region; int left, top; bool hardFallback = false; };
    // 字形缓存变体：原生覆盖率、九点阴影模糊核、九邻域描边膨胀核。装饰变体与原文字形分键缓存，
    // 互不覆盖；hardFallback 标记装饰核不可用时回退成的原生字形（调用方按硬偏移阴影/四向描边绘制）。
    // Glyph cache variants: native coverage, nine-tap shadow blur kernel, nine-neighbour stroke dilation kernel.
    // Decoration variants are cached under their own keys so they never overwrite the native glyph; hardFallback
    // marks a native glyph stored in place of a failed decoration kernel (the caller draws a hard-offset shadow or
    // four-way stroke copy instead).
    static constexpr unsigned kGlyphPlain = 0;
    static constexpr unsigned kGlyphShadowBlur = 1;
    static constexpr unsigned kGlyphStrokeDilate = 2;
    // variant 位布局：位 0..7 为核编号（上述三个常量），位 8..15 为描边膨胀半径（设备像素，只有描边核
    // 读取，编码 0 表示旧口径固定 1px），位 31 为合成加粗栅格化标记。缓存键本身携带 variant，因此不同
    // 半径与加粗的字形条目互不污染，GlyphFor/DecorateGlyphMask 按此布局解码。
    // variant bit layout: bits 0..7 hold the kernel id (the three constants above), bits 8..15 the stroke
    // dilation radius in device pixels (read only by the stroke kernel; an encoded 0 means the legacy fixed
    // 1px), and bit 31 the synthetic-bold rasterization flag. The cache key carries variant itself, so glyph
    // entries of different radii and boldness never collide; GlyphFor/DecorateGlyphMask decode by this layout.
    static constexpr unsigned kGlyphKernelMask = 0xFFu;
    static constexpr unsigned kGlyphStrokeRadiusShift = 8;
    static constexpr unsigned kGlyphBoldFlag = 0x80000000u;
    // 描边膨胀半径上限（设备像素），与 API 文档中 stroke_width 的 16px 上限对应。
    // Stroke dilation radius cap in device pixels, matching the 16px cap documented for stroke_width.
    static constexpr unsigned kGlyphMaxStrokeRadius = 16u;
    // 整行阴影缓存上限：条目数与总图集字节数，超出按最久未使用淘汰；单行位图像素上限，
    // 超出时该行回退逐字形阴影发射。
    // Whole-line shadow cache caps: entry count and total atlas bytes, evicting least-recently-used;
    // a line bitmap over the pixel cap falls back to per-glyph shadow emission for that line.
    static constexpr std::size_t kShadowLineMaxEntries = 64;
    static constexpr std::size_t kShadowLineMaxBytes = 4u * 1024u * 1024u;
    static constexpr std::size_t kShadowLineMaxPixels = 1024u * 1024u;
    // 字形缓存键携带面身份、字号、字形序号与变体：回退槽在不同布局里可能指向不同的字体，
    // 只用槽号作键会让两个不同字体的同序号字形互相覆盖。
    // The glyph cache key carries the face identity, size, glyph index and variant: a fallback slot can point at
    // different faces in different layouts, so keying by slot alone lets two faces' same-index glyphs
    // overwrite each other.
    struct GlyphKey {
        std::uint64_t faceId = 0;
        std::uint32_t size64 = 0;
        std::uint32_t index = 0;
        std::uint32_t variant = 0;
        // 阴影变体的留边与滤波都按 scale 换算，键必须携带 scale 的位模式：否则「逻辑字号 100、scale 2」
        // 与「逻辑字号 200、scale 1」得到相同的栅格化尺寸却共用缓存条目，阴影核就用错了。
        // Shadow-variant margins and filtering both scale with scale, so the key must carry scale's bit
        // pattern: "logical size 100 at scale 2" and "logical size 200 at scale 1" rasterize at the same
        // size yet would share one cache entry and get the wrong shadow kernel.
        std::uint32_t scaleBits = 0;
        bool operator==(const GlyphKey&) const = default;
    };
    struct GlyphKeyHash {
        std::size_t operator()(const GlyphKey& key) const noexcept {
            std::size_t hash = std::hash<std::uint64_t>{}(key.faceId);
            const auto mix = [&hash](std::uint32_t value) {
                hash ^= std::hash<std::uint32_t>{}(value) + 0x9e3779b9u + (hash << 6) + (hash >> 2);
            };
            mix(key.size64);
            mix(key.index);
            mix(key.variant);
            mix(key.scaleBits);
            return hash;
        }
    };
    // 行内容哈希包含字体、字形和行内亚像素位置，屏幕原点仅在绘制时使用。
    // The line hash includes faces, glyphs and local subpixel positions. Only drawing uses the screen origin.
    struct ShadowLineKey {
        std::uint64_t contentHash = 0;
        std::uint32_t size64 = 0;
        std::uint32_t scaleBits = 0;
        std::uint32_t variant = 0;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        bool operator==(const ShadowLineKey&) const = default;
    };
    struct ShadowLineKeyHash {
        std::size_t operator()(const ShadowLineKey& key) const noexcept {
            std::size_t hash = std::hash<std::uint64_t>{}(key.contentHash);
            const auto mix = [&hash](std::uint32_t value) {
                hash ^= std::hash<std::uint32_t>{}(value) + 0x9e3779b9u + (hash << 6) + (hash >> 2);
            };
            mix(key.size64);
            mix(key.scaleBits);
            mix(key.variant);
            mix(key.width);
            mix(key.height);
            return hash;
        }
    };
    struct CachedShadowLine { Region region; std::uint64_t used = 0; std::size_t bytes = 0; };
    struct CachedImage { Region region; unsigned slice = 0; std::uint64_t revision = 0; };
    // 当前片装不下时推进到下一片：需要时按需创建新切片（像素向量按片追加、零填充，内容版本推进供后端
    // 重建纹理数组），并把货架装包游标重置到新片原点；触顶（UiAtlasMaxSlices）返回假，调用方走挂起重排的旧口径。
    // Advance to the next slice when the current one is full: creates the new slice on demand (pixel vector
    // appended per slice, zero-filled, content revision advanced so backends rebuild the texture array) and
    // resets the shelf packer cursor to the new slice's origin; returns false at the cap (UiAtlasMaxSlices),
    // where the caller takes the pended-repack path.
    bool AdvanceUiSlice();
    bool AddShape(const CrimsonDrawCommand& command);
    bool AddText(const CrimsonDrawCommand& command, bool deviceText);
    bool AddImage(const CrimsonDrawCommand& command);
    // 常驻图像命令：首次按标识注册，随后用同一块图集发射一个界面四边形。
    // A resident image command: register by identity on first use, then emit one UI quad from that atlas block.
    bool AddResidentImage(const CrimsonDrawCommand& command);
    bool AddMesh(const CrimsonDrawCommand& command);
    // 渐变命令转向 Gradient 发射器；不加新实例类型，着色器 kind 5 保持不变。
    // Gradient commands forward to the Gradient emitter; no new instance kind, and shader kind 5 stays unchanged.
    bool AddGradient(const CrimsonDrawCommand& command);
    bool TessellatePath(const Point* points, unsigned count, CrimsonColorRGBA color,
                        float stroke, bool closed, const Rect* clip);
    // 路径命令转向 FillPath 与 StrokePath；两个 ABI 类型仍然只展开成既有实例。
    // Path commands forward to FillPath and StrokePath; both ABI kinds still expand into existing instances only.
    bool AddPath(const CrimsonDrawCommand& command);
    bool Allocate(unsigned width, unsigned height, Region& region);
    void Quad(float left, float top, float right, float bottom, CrimsonColorRGBA color,
              float kind, float stroke, float radius, const Region* region = nullptr,
              const CrimsonDrawCommand* clip = nullptr);
    void PutGlyph(const Region& region, const GlyphMask& mask);
    // 取字形缓存条目：variant 选择原生覆盖率或装饰核变体（位布局见上方常量：核编号、描边半径、加粗标记），
    // 首次使用时按加粗标记栅格化、按核与半径滤波并单独缓存。
    // 装饰核或加边后图集分配失败时回退为原生字形并置 hardFallback（调用方按硬偏移阴影/四向描边绘制），
    // 避免整段文字丢失；空字形（空格等）返回 true 但 out 为 nullptr，调用方跳过。
    // 单个字形栅格化/分配失败同样返回 true 且 out 为 nullptr（跳过该字形），不返回 false——
    // 返回 false 会经调用方传播成整帧拒绝（acceptedAll_=false），造成闪烁与文字缺失。
    // Fetch a cached glyph entry: variant selects native coverage or a decoration-kernel variant, rasterized,
    // filtered and cached separately on first use. If the decoration kernel or the padded atlas allocation fails,
    // the native glyph is cached instead with hardFallback set (the caller draws a hard-offset shadow or four-way
    // stroke copy), so no text is lost; an empty glyph (space etc.) returns true with out == nullptr to skip.
    // A single glyph's rasterize/allocation failure also returns true with out == nullptr (skip that glyph)
    // rather than false — a false return propagates through the caller into whole-frame rejection
    // (acceptedAll_=false), causing flicker and missing text.
    bool GlyphFor(NativeFont* face, std::uint32_t index, float size, float scale, unsigned variant,
                  const CachedGlyph*& out, bool& hardFallback);
    // 按装饰变体加工字形覆盖率：阴影走九点 [1,2,1]/16 模糊核（font.dxil.txt:1570-1632），
    // 描边走最大覆盖率膨胀核（font.dxil.txt:747-825，半径取自 variant 位 8..15，编码 0 按旧口径 1px），
    // 四周补透明边供核采样与双线性取样（描边留边为半径+1）。
    // Apply a decoration variant to a glyph coverage mask: the shadow takes the nine-tap [1,2,1]/16 blur kernel
    // (font.dxil.txt:1570-1632), the stroke the max-coverage dilation kernel (font.dxil.txt:747-825, radius from
    // variant bits 8..15, an encoded 0 taking the legacy 1px), with transparent margins padded for kernel taps
    // and bilinear sampling (radius+1 for the stroke).
    bool DecorateGlyphMask(GlyphMask& mask, float scale, unsigned variant);
    // [GameCSS] cdcommon_font.css:10 .font-text-main text-shadow：按行内亚像素位置合成覆盖率，整行只模糊和绘制一次。
    // [GameCSS] cdcommon_font.css:10 .font-text-main text-shadow: compose at local subpixel positions, then blur and draw each line once.
    // 行遮罩超限或滤波失败时逐字绘制阴影，图集复用时与字形缓存一并清空。
    // Fall back to per-glyph shadows if a mask exceeds limits or filtering fails. Atlas reuse clears both caches.
    bool AddLayoutShadow(const TextLayout& layout, const FontStack* faces, float originX, float originY,
                         float scale, float size, unsigned boldFlag, CrimsonColorRGBA tint,
                         const CrimsonDrawCommand& clipCommand);
    // 状态栈条目：POP 弹出最近压入的裁剪、变换或不透明度，因此三类状态共用一个栈。
    // 变换与不透明度条目带上压栈前的取值，弹出时原样恢复；裁剪条目不保存额外数据，它对应的
    // clipStates_ 条目同时存在。Layer 标记图层作用域压入的条目：LAYER END 必须要求栈顶正是它，
    // 否则 LAYER_BEGIN -> STATE_CLIP -> LAYER_END 会弹出内层裁剪而留下图层裁剪。
    // A state-stack entry: POP pops the innermost clip, transform or opacity, so all three kinds share one stack.
    // Transform and opacity entries carry the value from before the push and restore it verbatim; a clip entry
    // needs nothing else, because its clipStates_ counterpart sits on the clip stack. Layer marks the entry a
    // layer scope pushed: LAYER END must require the stack top to be exactly it, otherwise
    // LAYER_BEGIN -> STATE_CLIP -> LAYER_END would pop the inner clip and leave the layer clip behind.
    struct StateEntry {
        enum class Kind { Clip, Transform, Opacity, Layer } kind = Kind::Clip;
        Matrix transform{};
        float opacity = 1.0f;
    };
    // 把当前变换与不透明度烘进本条命令新发射的实例。
    // Bake the active transform and opacity into the instances this command just emitted.
    void ApplyState(std::size_t first, bool applyTransform = true);

    NativeFont* font_ = nullptr;
    const FontStack* fonts_ = nullptr;
    std::unordered_map<GlyphKey, CachedGlyph, GlyphKeyHash> glyphs_;
    // 整行阴影缓存：与 glyphs_ 同生命周期，图集空间复用（SetFont/Begin 清空 glyphs_）时一并清空，
    // 否则缓存条目会指向已被重新分配的图集区域。
    // Whole-line shadow cache: same lifetime as glyphs_; cleared wherever atlas space is reused
    // (SetFont/Begin clear glyphs_), otherwise entries would point at reallocated atlas regions.
    std::unordered_map<ShadowLineKey, CachedShadowLine, ShadowLineKeyHash> shadowLines_;
    std::uint64_t shadowLineClock_ = 0;
    std::size_t shadowLineBytes_ = 0;
    std::shared_ptr<FontStack> commandFonts_;
    std::shared_ptr<NativeFont> commandCustomFont_;
    std::wstring commandFontFamily_;
    std::vector<Point> commandPathPoints_;
    ImageProvider imageProvider_ = nullptr;
    void* imageContext_ = nullptr;
    std::vector<Instance> instances_;
    std::vector<LayerOperation> layerOperations_;
    std::vector<std::uint32_t> layerOperationStack_;
    // 当前混合模式，随每个实例写进 params[3]。
    // The current blend mode, written into params[3] of every instance.
    BlendMode blend_ = BlendMode::Normal;
    // 当前抗锯齿模式，随每个实例写进 gradientEnabled 的最高位（bit 31）；bit 0 保持渐变开关语义不变。
    // The current antialias mode, written into the top bit (bit 31) of gradientEnabled on every instance;
    // bit 0 keeps its gradient-enabled meaning unchanged.
    bool aliased_ = false;
    // 当前变换与当前不透明度，每帧 Begin() 复位为恒等与 1；状态栈用于 STATE_POP 还原。
    // The active transform and opacity, reset to identity and 1 by Begin() every frame; the state stack is what
    // STATE_POP restores from.
    Matrix transform_{};
    float opacity_ = 1.0f;
    std::vector<StateEntry> stateStack_;
    // 状态栈深度上限与每帧压栈总预算：变换与不透明度命令不产生实例，没有上限时模组可以靠反复提交
    // 这类命令在单帧内无限增长堆内存；超限整批拒绝。
    // State-stack depth cap and per-frame push budget: transform and opacity commands emit no instances, so
    // without a cap a mod could grow the heap without bound within one frame by resubmitting them; exceeding
    // either rejects the whole batch.
    static constexpr std::size_t kMaxStateDepth = 64;
    static constexpr std::uint64_t kMaxFrameStatePushes = 65536;
    std::uint64_t frameStatePushes_ = 0;
    // 每帧路径点总预算：单条路径有点数上限，但没有总量预算时模组可以让每批执行数十亿次点校验；
    // 超限整批拒绝。单次 Append 的累计预算见 cmm_gpu_draw.cpp 的 kMaxSubmissionPathPoints。
    // Per-frame total path-point budget: a single path has a point cap, but without a total budget a mod could
    // make each batch run billions of point validations; exceeding it rejects the whole batch. The per-Append
    // cumulative budget lives in cmm_gpu_draw.cpp as kMaxSubmissionPathPoints.
    static constexpr std::uint64_t kMaxFramePathPoints = 8ull * 1024 * 1024;
    std::uint64_t framePathPoints_ = 0;
    std::vector<std::uint8_t> atlas_;
    unsigned glyphX_ = 0, glyphY_ = 0, glyphRowHeight_ = 0;
    unsigned imageX_ = 0, imageY_ = AtlasHeight, imageRowHeight_ = 0;
    unsigned glyphRows_ = 0;
    std::uint64_t glyphRevision_ = 0;
    // 字形图集代际：SetFont 与 Begin 的缓存清空路径换取全局唯一新值（NextGlyphGeneration），见 GlyphGeneration()。
    // Glyph atlas generation: the SetFont and Begin cache-clear paths take a fresh globally unique value
    // (NextGlyphGeneration), see GlyphGeneration().
    std::uint64_t glyphGeneration_ = 0;
    std::unordered_map<std::uint64_t, CachedImage> images_;
    std::vector<std::uint8_t> uiAtlas_;
    // 切片数上限同时受格式硬上限与总字节预算约束（见 UiAtlasByteBudget）。
    // The slice limit is bounded by both the format hard cap and the total byte budget (see UiAtlasByteBudget).
    unsigned uiAtlasSliceLimit_ = UiAtlasBudgetSlices;
    // 已分配切片数与货架装包当前所写的切片；uiX_/uiY_/uiRowHeight_ 装包状态始终属于 uiCurrentSlice_，
    // 换片时整组重置。切片像素在 uiAtlas_ 中按片首尾相接，每片 UiAtlasWidth*UiAtlasHeight*4 字节。
    // Allocated slice count and the slice the shelf packer is currently writing; the uiX_/uiY_/uiRowHeight_
    // packer state always belongs to uiCurrentSlice_ and resets as a group on a slice change. Slice pixels
    // sit back to back in uiAtlas_, UiAtlasWidth*UiAtlasHeight*4 bytes each.
    unsigned uiSliceCount_ = 0;
    unsigned uiCurrentSlice_ = 0;
    unsigned uiX_ = 0, uiY_ = 0, uiRowHeight_ = 0;
    // 图集触顶（切片已到 UiAtlasMaxSlices 仍放不下）时登记失败会挂起一次重排，只在下一帧 Begin() 执行，
    // 绝不在帧中清空。
    // A failed registration at the cap (slices already at UiAtlasMaxSlices with no fit) pends one repack,
    // executed only at the next Begin(), never mid-frame.
    bool uiRepackPending_ = false;
    std::uint64_t uiDemandBytes_ = 0;
    unsigned uiPeakRows_ = 0;
    unsigned uiFullCount_ = 0;
    bool uiFullLogged_ = false;
    std::uint64_t uiRevision_ = 0;
    std::uint64_t uiUploadRevision_ = 0;
    bool allocatingImage_ = false;
    bool acceptedAll_ = true;
    // 本批是否有图层声明 include_game_frame 或表面区域采样 "@background"；Begin 复位，录制期置位，
    // 见 GameFrameRequested()。
    // Whether any layer in this batch declared include_game_frame or any surface region sampled
    // "@background"; reset by Begin, set while recording. See GameFrameRequested().
    bool gameFrameRequested_ = false;
    // 裁剪状态栈保存矩形交集与共享椭圆及路径描述符；Begin 清空，跨 Append 调用保留。
    // The clip stack keeps rectangular intersections and shared ellipse and path descriptors; Begin clears it and Append preserves it.
    struct ClipState { Rect bounds; std::uint32_t descriptor = 0xffffffffu; std::uint32_t pathCount = 0; };
    std::vector<ClipState> clipStates_;
    std::vector<ClipDescriptor> clipDescriptors_;
    // 裁剪路径顶点按区间追加，Begin 时清空，容量受 MaxClipPathVertices 限制。
    // Clip vertices append in ranges, clear at Begin and are bounded by MaxClipPathVertices.
    std::vector<Point> clipPathVertices_;
    // 将矩形交集与共享形状裁剪描述符索引写入新实例。
    // Stamp the rectangular intersection and shared shape clip descriptor indices into the new instances.
    void ApplyClipState(std::size_t first);
    // ===== 性能优化暂存（容量跨帧保留，热路径零堆分配）=====
    // ===== Performance scratch (capacity retained across frames, zero heap allocations on hot paths) =====
    // Append 回滚快照暂存：原实现每次 Append 完整拷贝三个状态向量（含堆分配），而公共路由常以单条命令
    // 调用 Append，每帧产生数千次分配。改为成员暂存 + assign，容量跨调用保留；Append 重入（深度 > 1）
    // 时回退局部拷贝保证正确性。
    // Append rollback snapshot scratch: the original code fully copied three state vectors on every Append
    // (with heap allocations), while the public route often calls Append with a single command, producing
    // thousands of allocations per frame. Member scratch + assign retains capacity across calls; nested Append
    // (depth > 1) falls back to local copies for correctness.
    std::vector<ClipState> clipSnapshotScratch_;
    std::vector<StateEntry> stateSnapshotScratch_;
    std::vector<std::uint32_t> layerStackSnapshotScratch_;
    unsigned appendDepth_ = 0;
    // AppendSubmission 回卷/恢复快照暂存：模组提交成功但作用域未配平时，裁剪、变换与不透明度栈要恢复成
    // 提交前的样子；图层与离屏作用域未配平则整批回卷。容量跨调用保留，重入时回退局部拷贝，与 Append
    // 的快照暂存同款。
    // AppendSubmission rollback/restore snapshot scratch: when a mod submission succeeds with unbalanced scopes,
    // the clip, transform and opacity stacks are restored to their pre-submission shape; unbalanced layer or
    // offscreen scopes roll the whole submission back. Capacity is retained across calls and nesting falls back
    // to local copies, the same scheme as Append's snapshot scratch.
    std::vector<ClipState> submissionClipScratch_;
    std::vector<StateEntry> submissionStateScratch_;
    std::vector<std::uint32_t> submissionLayerScratch_;
    unsigned submissionDepth_ = 0;
    // 整行阴影未命中路径的合成暂存：原实现每行三次堆分配（accum/coverage/filtered），另加每调用一次的
    // placed 向量与滤波器内部 horizontal/columns/rows 三个向量。全部改为成员暂存，容量跨帧保留。
    // 与 Record 暂存同款理由无需重入保护：批次在渲染锁内串行使用，而 AddLayoutShadow 全程不调用会回入
    // 批次的代码（GlyphFor 只做字形栅格化，滤波是纯函数），自身不会重入。
    // Whole-line shadow miss-path scratch: the original code allocated three vectors per line
    // (accum/coverage/filtered), plus a per-call placed vector and the filter's internal
    // horizontal/columns/rows vectors. All are member scratch now, capacity retained across frames.
    // No reentrancy guard needed (same reasoning as the Record scratch): batches are used serialized under
    // the render lock, and AddLayoutShadow never calls back into the batch (GlyphFor only rasterizes glyphs,
    // the filter is a pure function), so it cannot re-enter itself.
    struct PlacedShadowGlyph {
        const CachedGlyph* cached;
        std::uint64_t faceId;
        std::uint32_t index;
        int x, y;
        float fx, fy;
    };
    std::vector<PlacedShadowGlyph> shadowPlacedScratch_;
    std::vector<float> shadowAccumScratch_;
    std::vector<std::uint8_t> shadowCoverageScratch_;
    std::vector<std::uint8_t> shadowFilteredScratch_;
    cmm::ui::TextShadowFilterScratch shadowFilterScratch_;
    // CPU 细分暂存保留去重路径的容量。
    // Retain capacity for deduplicated path points between tessellations.
    std::vector<Point> tessPoints_;
};

// SURFACE_REGION 占位实例的采样折算：按表面实际尺寸把像素源矩形归一化进 texture[]，color1 取源 UV
// 到整张表面边缘纹素中心的偏移（与 SetUiTexture 把整张表面当区域同款），因此源矩形边缘的双线性采样
// 相位与界面位图一致。源矩形退化（全零或右不大于左）时取整张表面，越界部分夹回表面内；夹完仍退化
// （源矩形完全在表面之外）返回假，调用方跳过这次绘制。两个后端与无头光栅器共用这一份数学。
// The SURFACE_REGION placeholder fixup: normalize the pixel source rect into texture[] by the surface's real
// size, with color1 holding the offsets from the source UVs to the whole surface's edge texel centres (the same
// as SetUiTexture with the whole surface as the region), so bilinear sampling at the source edges keeps the
// same phase as UI bitmaps. A degenerate source rect (all zero or right not above left) takes the whole surface
// and out-of-range parts clamp back inside; if the clamped rect is still degenerate (the source lay entirely
// outside the surface) it returns false and the caller skips the draw. Both backends and the headless
// rasterizer share this one piece of math.
bool FixupSurfaceRegionInstance(GpuDrawBatch::Instance& instance, const Rect& source, unsigned surfaceWidth,
                                unsigned surfaceHeight);

// 游戏帧副本视图：Present 后端在提交时把本帧确实拷下的游戏画面副本交给记录器，声明 include_game_frame
// 的图层据此把副本铺进层目标当底图（背景模糊），采样 "@background" 的表面区域则把副本直接绑成着色器
// 资源当位图采样。句柄按后端分开，另一侧保持空指针；副本与层目标同尺寸，格式一致时才允许铺底——HDR PQ
// 下层目标是 BGRA8，后端采集时已用转换 pass 把 PQ 场景转成 BGRA8 sRGB 副本，两边格式因此一致；格式仍不符
// （例如录制与提交之间色彩模式刚切换）时调用方不传视图，图层与 "@background" 采样按既有降级口径处理。
// D3D12 副本常驻 GENERIC_READ（含 COPY_SOURCE 与 PIXEL_SHADER_RESOURCE），记录器直接当拷贝源与采样源，
// 无需状态同步；D3D11 副本纹理自带 SHADER_RESOURCE 绑定标志，记录器按纹理指针缓存它的 SRV。
// Game-frame copy view: the Present backend hands the recorder the copy it really took this frame. Layers
// declaring include_game_frame seed their layer target from it as a backdrop (backdrop blur), and surface
// regions sampling "@background" bind it directly as a shader resource to sample as a bitmap. Handles are
// per backend and the other side stays null; the copy matches the layer target in size, and seeding is only
// allowed when the formats agree too — under HDR PQ the layer target is BGRA8 and the backend now converts
// the PQ scene into a BGRA8 sRGB copy at capture time, so the formats agree; if they still disagree (e.g.
// the color mode switched between record and submit) the caller passes no view and the layer plus any
// "@background" sampling take the existing degrade path. The D3D12 copy rests in GENERIC_READ (which
// includes COPY_SOURCE and PIXEL_SHADER_RESOURCE), so the recorder uses it directly as a copy source and
// sampling source with no state sync; the D3D11 copy texture always carries the SHADER_RESOURCE bind flag,
// so the recorder caches an SRV for it keyed by the texture pointer.
struct GameFrameView {
    ID3D11Texture2D* d3d11 = nullptr;   // D3D11 副本纹理（CopyResource 源）/ D3D11 copy texture (copy source)
    ID3D12Resource* d3d12 = nullptr;    // D3D12 副本资源（GENERIC_READ）/ D3D12 copy resource (GENERIC_READ)
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    unsigned width = 0;
    unsigned height = 0;
    bool Ready() const noexcept { return d3d11 != nullptr || d3d12 != nullptr; }
};

// D3D11 共享相同的三角形、图集与着色器。调用方拥有独立的上下文状态。
// D3D11 uses the same triangles, atlas and shaders. The caller owns isolated context state.
class GpuDraw11 {
public:
    bool Initialize(ID3D11Device* device);
    bool Record(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                unsigned width, unsigned height, const GpuDrawBatch& batch, float sdrWhiteNits = 0.f,
                const GameFrameView& gameFrame = GameFrameView{}, const RECT* damage = nullptr);
    bool Ready() const noexcept { return vs_ != nullptr; }

private:
    struct LayerTarget {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
        unsigned width = 0;
        unsigned height = 0;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    };
    struct DrawView {
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
        unsigned first = 0xffffffffu;
        unsigned count = 0;
    };
    struct DrawUpload {
        Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
        unsigned capacity = 0;
    };
    bool EnsureLayerTarget(unsigned depth, unsigned width, unsigned height, DXGI_FORMAT format);
    // 命名离屏表面：按名称持有、跨帧复用，尺寸与格式变化时重建。表面是全目标尺寸的可渲染目标，
    // 同时绑定采样视图，供 SURFACE_REGION 以 kind 6 实例采样。
    // Named offscreen surfaces: held by name and reused across frames, rebuilt when the size or format
    // changes. A surface is a full-target-size render target that also carries a shader resource view,
    // which SURFACE_REGION samples through a kind 6 instance.
    bool EnsureSurfaceTarget(const std::string& name, unsigned width, unsigned height, DXGI_FORMAT format);
    // "@background" 采样用的游戏帧副本 SRV：按副本纹理指针缓存，指针变化时重建；缓存持有纹理引用，
    // 旧副本释放后它的地址不会被新纹理复用顶替。纹理不存在时返回假。
    // The game-frame copy SRV for "@background" sampling: cached by the copy texture pointer and rebuilt
    // when the pointer changes; the cache holds a texture reference so a released copy's address cannot be
    // reused by a new texture behind the cache's back. Returns false when the texture is null.
    bool EnsureGameFrameSrv(ID3D11Texture2D* texture);
    // 滤镜暂存表面：每层两张，供可分离模糊来回倒手；与层表面同尺寸同格式并跨帧复用。
    // Filter scratch surfaces: two per layer so the separable blur can ping-pong; same size and format as the
    // layer surface and reused across frames.
    bool EnsureFilterTarget(unsigned depth, unsigned slot, unsigned width, unsigned height, DXGI_FORMAT format);
    // 一遍整屏滤镜：模糊、投影或带颜色矩阵的复制，目标与源永远是两张不同表面。
    // One fullscreen filter pass: blur, shadow, or a copy through the colour matrix, with destination and
    // source always two different surfaces.
    bool FilterPass(ID3D11DeviceContext* context, ID3D11RenderTargetView* destination,
                    ID3D11ShaderResourceView* source, const FilterConstants& constants,
                    const D3D11_RECT& region, FilterMode mode, bool blend);
    // 按层的滤镜链依次执行：可分离模糊、投影、颜色矩阵，投影直接画进父目标以便落在内容之下。
    // Runs the layer's filter chain in order: separable blur, drop shadow, colour matrix; the shadow draws
    // straight into the parent target so it lands beneath the composite.
    bool ApplyLayerFilters(ID3D11DeviceContext* context, unsigned depth,
                           const GpuDrawBatch::LayerOperation& layer, unsigned width, unsigned height,
                           DXGI_FORMAT format, ID3D11RenderTargetView* destination);
    bool EnsureAtlas();
    // 常驻界面图集纹理数组；仅在内容版本变化时整体重传。切片数取自批次的 UiAtlasSlices()（空批次也保证
    // 至少 1 片，使采样槽始终绑定有效视图），加片后重建纹理数组与视图。
    // Resident UI atlas texture array, re-sent as a whole only when its contents change. The slice count comes
    // from the batch's UiAtlasSlices() (at least 1 slice is guaranteed even for an empty batch, so the sample
    // slot always binds a valid view); adding slices rebuilds the texture array and view.
    bool EnsureUiAtlas(unsigned slices);
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> instances_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> constants_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> instancesSrv_;
    unsigned instanceCapacity_ = 0;
    Microsoft::WRL::ComPtr<ID3D11Buffer> clipDescriptors_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> clipDescriptorsSrv_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> clipPathVertices_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> clipPathVerticesSrv_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> atlas_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> atlasSrv_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> uiAtlas_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> uiAtlasSrv_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
    // 每种混合模式一个状态对象：固定功能混合不能逐实例切换，因此按实例分组切换状态。
    // One state object per blend mode: fixed-function blending cannot change per instance, so the state is
    // switched per group of instances.
    Microsoft::WRL::ComPtr<ID3D11BlendState> blends_[kBlendModeCount];
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> raster_;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> scissoredRaster_;
    // 内部重写用的覆盖混合状态：滤镜通行写目标区域时不与本帧已有内容混合。
    // The overwrite blend state for internal rewrites: a filter pass writes its region without blending into
    // what is already there.
    Microsoft::WRL::ComPtr<ID3D11BlendState> overwrite_;
    std::vector<LayerTarget> layerTargets_;
    // 命名离屏表面按名称持有：跨帧复用，因此是渲染器级成员而不是每帧槽成员。
    // Named offscreen surfaces are held by name: reused across frames, so they are renderer-level
    // members rather than per-frame-slot members.
    std::unordered_map<std::string, LayerTarget> surfaceTargets_;
    // 游戏帧副本的采样视图缓存：键是副本纹理指针，供 "@background" 表面区域绑定采样。
    // The cached sample view of the game-frame copy, keyed by the copy texture pointer; bound when a
    // "@background" surface region samples.
    Microsoft::WRL::ComPtr<ID3D11Texture2D> gameFrameSrvTexture_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> gameFrameSrv_;
    // 每层两张滤镜暂存表面。
    // Two filter scratch surfaces per layer.
    std::vector<LayerTarget> filterTargets_[2];
    Microsoft::WRL::ComPtr<ID3D11VertexShader> filterVs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> filterPs_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> filterConstants_;
    // 镜像采样只服务于自己的内容，游戏画面纹理继续用夹取采样。
    // Mirror sampling serves own content only; a game-frame texture keeps clamp sampling.
    Microsoft::WRL::ComPtr<ID3D11SamplerState> mirrorSampler_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> wrapSampler_;
    std::vector<DrawView> drawViews_;
    std::vector<DrawUpload> drawUploads_;
    std::uint64_t uploadedGlyphRevision_ = 0;
    unsigned uploadedGlyphShelfStart_ = 0;
    std::uint64_t uploadedGlyphGeneration_ = 0;
    D3D11_FEATURE_DATA_THREADING threadingCaps_{};
    bool threadingCapsKnown_ = false;
    std::uint64_t uploadedUiRevision_ = 0;
    // Record 热路径暂存：原实现每次 Record 全量拷贝实例向量并额外分配两个辅助向量；改为成员暂存，
    // 容量跨帧保留。Record 在渲染锁内串行调用，不存在并发竞争。
    // Record hot-path scratch: the original code copied the whole instance vector on every Record plus two
    // auxiliary vectors; member scratch retains capacity across frames. Record runs serialized under the
    // render lock, so there is no concurrent access.
    std::vector<GpuDrawBatch::Instance> geometryScratch_;
    std::vector<unsigned> compositeScratch_;
    std::vector<bool> regionSkippedScratch_;
};

// 每个受 fence 保护的帧槽独立持有上传缓冲、图集与描述符。
// Each fence-protected frame slot owns its upload buffer, atlas and descriptor.
class GpuDraw12 {
public:
    bool Initialize(ID3D12Device* device, DXGI_FORMAT format, unsigned slots);
    bool Record(ID3D12GraphicsCommandList* list, unsigned slot, D3D12_CPU_DESCRIPTOR_HANDLE target,
                unsigned width, unsigned height, const GpuDrawBatch& batch, float sdrWhiteNits = 0.f,
                const GameFrameView& gameFrame = GameFrameView{});
    bool Ready() const noexcept { return blendPipelines_[0] != nullptr; }

private:
    struct Frame {
        struct LayerTarget {
            Microsoft::WRL::ComPtr<ID3D12Resource> texture;
            unsigned width = 0;
            unsigned height = 0;
            D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
        };
        // 滤镜暂存：每层两张，按帧槽与嵌套深度隔离，与 D3D11 一样跨帧复用。
        // Filter scratch: two per layer, isolated by frame slot and nesting depth and reused across frames
        // exactly as on D3D11.
        std::vector<LayerTarget> filterTargets[2];
        Microsoft::WRL::ComPtr<ID3D12Resource> instances;
        unsigned instanceCapacity = 0;
        Microsoft::WRL::ComPtr<ID3D12Resource> upload;
        Microsoft::WRL::ComPtr<ID3D12Resource> atlas;
        Microsoft::WRL::ComPtr<ID3D12Resource> clipPathVertices;
        Microsoft::WRL::ComPtr<ID3D12Resource> clipDescriptors;
        unsigned clipPathCapacity = 0;
        bool initialized = false;
        // 界面图集的上传缓冲按帧槽持有：排队中的复制会读取它直到该槽的围栏完成，
        // 设备级共用缓冲会让快速的下一帧覆盖尚未被消耗的像素。
        // The UI atlas upload buffer is held per frame slot: a queued copy reads it until that slot's fence
        // completes, and a device-level shared buffer lets a fast next frame overwrite pixels that a pending
        // frame has not consumed yet.
        Microsoft::WRL::ComPtr<ID3D12Resource> uiUpload;
        // 上传缓冲当前按多少切片分配：加片后切片数变大，缓冲按新切片数重建，旧缓冲装不下整张图集。
        // The slice count the upload buffer is currently allocated for: adding slices raises the count and the
        // buffer is rebuilt at the new size, since the old one cannot hold the whole atlas.
        unsigned uiUploadSlices = 0;
        // 本槽描述符当前所指向的共用界面图集纹理代数：扩页重建纹理后各槽在自己围栏等待后的 Record 里
        // 改写自己的描述符并推进代数，在飞帧因此不会读到写了一半的共用描述符。
        // The generation of the shared UI atlas texture this slot's descriptor currently points at: after a
        // page growth rebuilds the texture, each slot rewrites only its own descriptor inside its post-fence
        // Record and advances the generation, so in-flight frames never read a half-written shared descriptor.
        unsigned uiAtlasGeneration = 0;
        std::uint64_t uploadedGlyphRevision = 0;
        unsigned uploadedGlyphShelfStart = 0;
        // 本槽已上传字形图集的代际：与批次 GlyphGeneration() 不同表明旧行可能被重写，必须从第 0 行重传。
        // The glyph atlas generation this slot has uploaded: a mismatch with the batch's GlyphGeneration()
        // means old rows may have been rewritten, forcing a re-upload from row 0.
        std::uint64_t uploadedGlyphGeneration = 0;
        std::vector<LayerTarget> layerTargets;
        // 本槽游戏帧 SRV 描述符当前所对的副本资源：副本重建时重写自己的那份描述符。持有 COM 引用，
        // 旧副本即使被后端释放，地址也不会被新副本复用，裸指针比较因此不会误判（ABA）。
        // The copy resource this slot's game-frame SRV descriptor currently points at: the descriptor is
        // rewritten when the copy is rebuilt. A COM reference is held, so a released copy's address cannot be
        // reused by a new copy and the pointer comparison cannot misfire (ABA).
        Microsoft::WRL::ComPtr<ID3D12Resource> gameFrameSrvResource;
    };
    bool EnsureFrame(Frame& frame, unsigned slot, bool useAtlas, unsigned instanceCount);
    bool EnsureLayerTarget(Frame& frame, unsigned slot, unsigned depth, unsigned width, unsigned height);
    // 命名离屏表面的数量上限：可写的 "@aux" 与 "@aux2"。只读的 "@background" 不占用表面槽位——
    // 它不是可创建的渲染目标，采样直接绑游戏帧副本的每槽 SRV（见 GameFrameSrvIndex）。
    // Cap on named offscreen surfaces: the writable "@aux" and "@aux2". The read-only "@background"
    // occupies no surface slot — it is not a creatable render target and sampling binds the per-slot
    // game-frame SRV instead (see GameFrameSrvIndex).
    static constexpr unsigned kMaxSurfaces = 2;
    // 命名离屏表面由所有帧槽共享（跨帧持久正是它的语义），资源状态在设备级跟踪、描述符按帧槽写入，
    // 与共用界面图集的隔离方式一致。
    // Named offscreen surfaces are shared by all frame slots (cross-frame persistence is their semantics),
    // so the resource state is tracked at device level and the descriptors are written per frame slot,
    // the same isolation the shared UI atlas uses.
    struct SurfaceTarget {
        Microsoft::WRL::ComPtr<ID3D12Resource> texture;
        unsigned width = 0;
        unsigned height = 0;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
        // 已写入描述符的帧槽位掩码：纹理重建时清零，每个槽首次使用时补写自己的那份描述符。
        // Bitmask of frame slots whose descriptors are written: cleared when the texture is rebuilt,
        // and each slot writes its own descriptors on first use.
        std::uint32_t descriptorSlots = 0;
        // 退役的旧表面纹理与尚未切换的帧槽掩码：尺寸变化重建时旧纹理可能仍被其他槽的在飞帧采样或
        // 其描述符引用，不能立即释放；每个槽在自己围栏等待后的 Record 里重写描述符时清除对应位，
        // 掩码清零才释放（与退役界面图集同款机制）。
        // Retired old surface textures and the mask of slots that have not switched yet: a rebuild may leave the
        // old texture sampled by other slots' in-flight frames or referenced by their descriptors, so it cannot
        // be released immediately; each slot clears its bit when rewriting its descriptor inside its post-fence
        // Record, and the retired textures are released only once the mask clears (the same scheme as the
        // retired UI atlas).
        std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> retiredTextures;
        std::uint32_t retireMask = 0;
    };
    bool EnsureSurfaceTarget(const std::string& name, unsigned slot, unsigned width, unsigned height);
    // 表面名称到描述符下标的映射；未知名称返回 kMaxSurfaces。
    // Maps a surface name to its descriptor index; an unknown name returns kMaxSurfaces.
    static unsigned SurfaceIndex(const std::string& name) noexcept;
    // 描述符下标：表面采样与渲染目标槽位排在全部层表面与滤镜暂存之后，既有下标因此不变。
    // Descriptor indices: the surface sample and render-target slots sit after all layer surfaces and
    // filter scratch, so existing indices are unchanged.
    unsigned SurfaceSrvIndex(unsigned slot, unsigned surface) const noexcept;
    unsigned SurfaceRtvIndex(unsigned slot, unsigned surface) const noexcept;
    // 描述符下标：每帧槽一份游戏帧副本 SRV，排在全部命名表面描述符之后，供 "@background" 采样绑定；
    // 副本没有渲染目标槽位（它只读），RTV 堆因此不变。
    // Descriptor index: one game-frame copy SRV per frame slot, sitting after all named-surface
    // descriptors, bound when "@background" samples; the copy is read-only and takes no render-target
    // slot, so the RTV heap is unchanged.
    unsigned GameFrameSrvIndex(unsigned slot) const noexcept;
    // 描述符下标：每帧槽一份界面图集纹理数组 SRV，排在全部游戏帧副本描述符之后（既有下标不变）。数组纹理
    // 由所有槽共享，但描述符按槽隔离——加片重建纹理数组时，各槽只在自己围栏等待后的 Record 里改写自己的那份，
    // 绑定到根参数 5（着色器 t5）。
    // Descriptor index: one UI atlas texture-array SRV per frame slot, sitting after all game-frame copy
    // descriptors (existing indices unchanged). The array texture is shared by all slots, but the descriptors
    // are isolated per slot — when adding slices rebuilds the texture array, each slot rewrites only its own
    // descriptor inside its post-fence Record; it binds to root parameter 5 (shader t5).
    unsigned UiAtlasSrvIndex(unsigned slot) const noexcept;
    bool EnsureFilterTarget(Frame& frame, unsigned slot, unsigned depth, unsigned which, unsigned width,
                            unsigned height);
    // 描述符下标：每层两张滤镜暂存表面的采样与渲染目标槽位排在全部层表面之后，既有下标因此不变。
    // Descriptor indices: the two scratch surfaces of every layer sit after all layer surfaces, so existing
    // indices are unchanged.
    unsigned FilterSrvIndex(unsigned slot, unsigned depth, unsigned which) const noexcept;
    unsigned FilterRtvIndex(unsigned slot, unsigned depth, unsigned which) const noexcept;
    D3D12_CPU_DESCRIPTOR_HANDLE LayerRtv(unsigned slot, unsigned depth) const noexcept;
    D3D12_CPU_DESCRIPTOR_HANDLE FilterRtv(unsigned slot, unsigned depth, unsigned which) const noexcept;
    unsigned LayerSrvIndex(unsigned slot, unsigned depth) const noexcept;
    D3D12_GPU_DESCRIPTOR_HANDLE SrvTable(unsigned index) const noexcept;
    void FilterPass(ID3D12GraphicsCommandList* list, D3D12_CPU_DESCRIPTOR_HANDLE rtv, unsigned srvIndex,
                    const FilterConstants& constants, const RECT& region, bool blend);
    bool ApplyLayerFilters(ID3D12GraphicsCommandList* list, Frame& frame, unsigned slot, unsigned depth,
                           const GpuDrawBatch::LayerOperation& layer, unsigned width, unsigned height,
                           D3D12_CPU_DESCRIPTOR_HANDLE destination);
    // 常驻界面图集纹理数组由所有帧槽共享，上传受内容版本约束。纹理本身共用，但 SRV 描述符按帧槽隔离（见
    // UiAtlasSrvIndex）：加片重建纹理数组时各槽渐进切换，旧纹理进入退役列表，等所有槽都各自记录过一帧
    // （各自 Record 前的围栏等待已覆盖重建前的提交）后才释放。
    // The resident UI atlas texture array is shared by all frame slots and uploads are gated by its content
    // revision. The texture itself is shared, but its SRV descriptors are isolated per frame slot (see
    // UiAtlasSrvIndex): when adding slices rebuilds the texture array, slots switch over one by one, the old
    // texture goes to a retire list, and it is released only after every slot has recorded one frame since the
    // rebuild (each slot's pre-Record fence wait then covers the pre-rebuild submissions).
    bool EnsureUiAtlas(ID3D12GraphicsCommandList* list, unsigned slot, Frame& frame, const GpuDrawBatch& batch);
    Microsoft::WRL::ComPtr<ID3D12Device> device_;
    DXGI_FORMAT targetFormat_ = DXGI_FORMAT_UNKNOWN;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    // 每种混合模式一条管线：管线状态不可变，模式变化只能换管线，因此七条常驻。
    // One pipeline per blend mode: pipeline states are immutable and a mode change can only swap pipelines,
    // so seven of them stay resident.
    Microsoft::WRL::ComPtr<ID3D12PipelineState> blendPipelines_[kBlendModeCount];
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> descriptors_;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> layerRtvs_;
    // 滤镜通行的根签名与两条管线：第 0 条关闭混合供内部重写，第 1 条按预乘 alpha 叠加投影。
    // The filter pass root signature and two pipelines: entry 0 disables blending for internal rewrites and
    // entry 1 blends the shadow with premultiplied alpha.
    Microsoft::WRL::ComPtr<ID3D12RootSignature> filterRoot_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> filterPipelines_[2];
    unsigned descriptorSize_ = 0;
    Microsoft::WRL::ComPtr<ID3D12Resource> uiAtlas_;
    // 界面图集纹理数组本身仍由所有帧槽共享，因此它的资源状态在设备级跟踪；上传缓冲则按帧槽持有。
    // The UI atlas texture array itself is still shared by all frame slots, so its resource state is tracked at
    // device level; the upload buffer is held per frame slot.
    D3D12_RESOURCE_STATES uiAtlasState_ = D3D12_RESOURCE_STATE_COPY_DEST;
    // 共用界面图集纹理数组的代数：每次加片重建递增，帧槽用它判断自己的描述符是否还指着旧纹理。
    // Generation of the shared UI atlas texture array: incremented on every slice-growth rebuild; frame slots
    // use it to tell whether their descriptor still points at the old texture.
    unsigned uiAtlasGeneration_ = 0;
    std::uint64_t uploadedUiRevision_ = 0;
    // 退役的旧界面图集纹理数组：重建时旧纹理可能仍被其他槽的在飞帧采样，不能立即释放；uiAtlasRetireMask_
    // 记录还没有在重建后记录过一帧的槽，掩码清零时所有重建前的 GPU 工作必然完成，退役纹理才释放。
    // Retired old UI atlas texture arrays: a rebuild may leave the old texture sampled by other slots'
    // in-flight frames, so it cannot be released immediately; uiAtlasRetireMask_ tracks the slots that have not
    // yet recorded one frame since the rebuild, and the retired textures are released only once the mask
    // clears, which proves all pre-rebuild GPU work has completed.
    std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> retiredUiAtlases_;
    std::uint32_t uiAtlasRetireMask_ = 0;
    // 命名离屏表面按名称持有，所有帧槽共享。
    // Named offscreen surfaces held by name, shared by all frame slots.
    std::unordered_map<std::string, SurfaceTarget> surfaceTargets_;
    std::vector<Frame> frames_;
    // Record 热路径暂存（含义见 GpuDraw11 同名成员）：实例几何、图层合成索引与采样跳过标记。
    // Record hot-path scratch (same meaning as the GpuDraw11 members of the same name): instance geometry,
    // layer composite indices and sampling-skip flags.
    std::vector<GpuDrawBatch::Instance> geometryScratch_;
    std::vector<unsigned> compositeScratch_;
    std::vector<bool> regionSkippedScratch_;
};

}
