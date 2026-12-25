#include "cmm_gpu_draw.h"
#include "cmm_path_tessellation.h"

#include "core/cmm_log.h"
#include "bridge/cmm_i18n.h"
#include "overlay/cmm_font_stack.h"
#include "overlay/cmm_system_fonts.h"
#include "overlay/ui/cmm_ui_text_shadow.h"
#include "overlay/ui/cmm_ui_text_stroke.h"

#include <d3dcompiler.h>

#include <cstdio>
#include <bit>
#include <cstddef>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <cmath>
#include <cstring>
#include <functional>
#include <iterator>
#include <string>
#include <utility>

namespace cmm::rendering {
namespace {

using Microsoft::WRL::ComPtr;
constexpr unsigned kAtlasPitch = GpuDrawBatch::AtlasWidth * 4;
// 常驻界面图集的行距；界面图集尺寸独立于字形图集。
// Row pitch of the resident UI atlas, whose size is independent of the glyph atlas.
constexpr unsigned kUiAtlasPitch = GpuDrawBatch::UiAtlasWidth * 4;
// 界面图集每一切片的字节数：2048x2048 BGRA8 = 16MB；切片像素在批次向量中按片首尾相接。
// Byte size of one UI atlas slice: 2048x2048 BGRA8 = 16MB; slice pixels sit back to back in the batch vector.
constexpr size_t kUiSliceBytes = size_t(GpuDrawBatch::UiAtlasWidth) * GpuDrawBatch::UiAtlasHeight * 4;
// 描边宽度上限（设备像素）：校验只要求有限且非负时，FLT_MAX 级的描边会让 radius = stroke * 0.5f 参与
// 偏移/斜接/圆弧计算后产生 Inf/NaN 顶点。4096 覆盖任何合理视口，超出一律拒绝。
// Stroke width cap in device pixels: while validation only required finite and non-negative, a FLT_MAX-scale
// stroke would let radius = stroke * 0.5f produce Inf/NaN vertices through the offset/miter/arc math. 4096
// covers any sane viewport; anything beyond is refused.
constexpr float kMaxStrokeWidth = 4096.0f;
// 单次 Append 累计路径点预算：单条路径有点数上限，但 32768 条命令 × 65536 点仍能让每批执行约 21 亿次
// 点校验；超出整批拒绝。每帧总量预算见头文件的 kMaxFramePathPoints。
// Per-Append cumulative path-point budget: a single path has a point cap, yet 32768 commands x 65536 points
// would still make one batch run roughly 2.1 billion point validations; exceeding it rejects the whole batch.
// The per-frame total budget is kMaxFramePathPoints in the header.
constexpr std::uint64_t kMaxSubmissionPathPoints = 2ull * 1024 * 1024;

std::uint64_t NextAtlasRevision() {
    static std::atomic<std::uint64_t> revision{0};
    return 1 + revision.fetch_add(1, std::memory_order_relaxed);
}

// 字形图集代际：与 NextGlyphRevision 同款的全局单调计数器。必须全局唯一而不是批次内递增——overlay 批次与
// 紧凑 HUD 批次共享同一个 GpuDraw11/GpuDraw12绘制器，两个批次的代际若各自从 0 递增会偶然相等，后端就会
// 误判「行内容未变」而跳过本该整段重传的上传，画出另一个批次的字形。全局唯一值让「代际相等」严格等价于
// 「同一血统、仅尾部追加」，后端据此安全地只上传新增行。
// Glyph atlas generation: a global monotonic counter like NextGlyphRevision. It must be globally unique rather
// than a per-batch increment — the overlay batch and the compact HUD batch share one GpuDraw11/GpuDraw12
// drawer, and two per-batch counters starting at 0 can collide, making the backend mistake "rows unchanged"
// and skip a required full re-upload, drawing the other batch's glyphs. Globally unique values make "equal
// generation" strictly equivalent to "same lineage, tail-appends only", which is what justifies uploading only
// the new rows.
std::uint64_t NextGlyphGeneration() {
    static std::atomic<std::uint64_t> generation{0};
    return 1 + generation.fetch_add(1, std::memory_order_relaxed);
}

// 图层退化的原因。每个原因每会话只报一次：一层跑不了滤镜不该逐帧刷屏，但也不能一声不响。
// Why a layer degraded. Each reason is reported once per session: a layer that cannot run its filters must not
// flood the log every frame, and must not stay silent either.
enum class LayerDegrade : unsigned { GameFrame = 0, LayerTarget = 1, FilterChain = 2, FilterDecl = 3,
                                    SurfaceTarget = 4, SurfaceSample = 5, Count = 6 };

void LogLayerDegrade(LayerDegrade reason) {
    static std::atomic<bool> reported[static_cast<unsigned>(LayerDegrade::Count)]{};
    const auto index = static_cast<unsigned>(reason);
    if (index >= static_cast<unsigned>(LayerDegrade::Count) ||
        reported[index].exchange(true, std::memory_order_relaxed)) return;
    switch (reason) {
        case LayerDegrade::GameFrame:
            cmm::LogError("Crimson Mod Menu: a layer asked for the game frame, but this path has no readable frame "
                          "copy to sample; the layer was drawn without it.");
            break;
        case LayerDegrade::LayerTarget:
            cmm::LogError("Crimson Mod Menu: no offscreen target was available for a layer; the layer was drawn "
                          "without its filters and without its own opacity composite.");
            break;
        case LayerDegrade::FilterChain:
            cmm::LogError("Crimson Mod Menu: the layer filter chain could not run; the layer was drawn "
                          "unfiltered.");
            break;
        case LayerDegrade::FilterDecl:
            cmm::LogError("Crimson Mod Menu: a layer declared a malformed filter (struct_size out of "
                          "range or an edge mode outside CrimsonBlurEdge); the layer was drawn "
                          "unfiltered.");
            break;
        case LayerDegrade::SurfaceTarget:
            cmm::LogError("Crimson Mod Menu: no render target could be created for a named offscreen "
                          "surface; the scope's content was drawn into the parent target.");
            break;
        case LayerDegrade::SurfaceSample:
            cmm::LogError("Crimson Mod Menu: a surface region was skipped because its named surface does "
                          "not exist or is the surface currently being rendered into.");
            break;
        default: break;
    }
}

// 命名离屏表面的可写名称集合。公开提交路由（cmm_api_v1.cpp）复述同一口径，与 LayerFiltersMalformed
// 镜像 Append 的方式相同，因此两条路线对同一份命令作出同一个决定。
// The writable named-surface set. The public submission route (cmm_api_v1.cpp) restates the same rule,
// the same way LayerFiltersMalformed mirrors Append, so both routes decide identically on one command set.
bool WritableSurfaceName(const char* name) {
    return name && (std::strcmp(name, kSurfaceAux) == 0 || std::strcmp(name, kSurfaceAux2) == 0);
}

// 可采样的表面名称集合：可写表面外加只读的 "@background"（采样游戏帧副本）。"@background" 的后端能力
// 由公开提交路由的 HostOffersGameFrame 把关（与 include_game_frame 同口径），批次这里只认名称；
// 取不到副本时渲染期按既有降级口径跳过本次采样，不拒整批。
// The sampleable surface name set: the writable surfaces plus the read-only "@background" (samples the
// game-frame copy). The backend capability behind "@background" is gated by HostOffersGameFrame on the
// public submission route (the same rule as include_game_frame); this batch check only knows the name,
// and a missing copy skips that one sample at render time under the existing degrade rule instead of
// refusing the batch.
bool SampleableSurfaceName(const char* name) {
    return WritableSurfaceName(name) || (name && std::strcmp(name, kSurfaceBackground) == 0);
}

bool Valid(const CrimsonDrawCommand& command) {
    if (command.paint && CRIMSON_PAINT_HAS(command.paint, blend_mode) &&
        (command.paint->blend_mode < CRIMSON_BLEND_NORMAL || command.paint->blend_mode > CRIMSON_BLEND_MAX))
        return false;
    if (command.paint && CRIMSON_PAINT_HAS(command.paint, gradient_enabled) && command.paint->gradient_enabled) {
        const bool gradientShape = command.kind == CRIMSON_DRAW_LINE || command.kind == CRIMSON_DRAW_RECT ||
            command.kind == CRIMSON_DRAW_ROUNDED_RECT || command.kind == CRIMSON_DRAW_FILL_RECT ||
            command.kind == CRIMSON_DRAW_FILL_ROUNDED_RECT || command.kind == CRIMSON_DRAW_ELLIPSE ||
            command.kind == CRIMSON_DRAW_FILL_ELLIPSE || command.kind == CRIMSON_DRAW_PATH_FILL ||
            command.kind == CRIMSON_DRAW_PATH_STROKE;
        if (!gradientShape || !CRIMSON_PAINT_HAS(command.paint, gradient_repeat_offset) ||
            command.paint->gradient_mode < CRIMSON_GRADIENT_AXIS ||
            command.paint->gradient_mode > CRIMSON_GRADIENT_CONIC ||
            command.paint->gradient_tiling < CRIMSON_GRADIENT_CLAMP ||
            command.paint->gradient_tiling > CRIMSON_GRADIENT_MIRROR ||
            !std::isfinite(command.paint->gradient_angle) ||
            !std::isfinite(command.paint->gradient_repeat_scale) || command.paint->gradient_repeat_scale < 0 ||
            !std::isfinite(command.paint->gradient_repeat_offset)) return false;
    }
    // 路径类型的几何在尾字段里，包围框只描述范围并允许退化，因此与直线一样不受宽高递增约束。
    // Path kinds carry their geometry in the trailing fields and their box may collapse, so like a line they are
    // exempt from the increasing-width-and-height rule.
    const bool strokePath = command.kind == CRIMSON_DRAW_PATH_STROKE;
    const bool fillPath = command.kind == CRIMSON_DRAW_PATH_FILL;
    // 裁剪状态只借用包围框描述裁剪区域，也可以退化为空框表示把内容全部裁掉。
    // The clip state only borrows the box as its region and may collapse to an empty box, which hides everything.
    const bool clipState = command.kind == CRIMSON_DRAW_STATE_CLIP ||
                           command.kind == CRIMSON_DRAW_STATE_CLIP_ELLIPSE;
    const bool clipPath = command.kind == CRIMSON_DRAW_STATE_CLIP_PATH;
    const bool popState = command.kind == CRIMSON_DRAW_STATE_POP;
    const bool layerState = command.kind == CRIMSON_DRAW_LAYER_BEGIN || command.kind == CRIMSON_DRAW_LAYER_END;
    // 离屏作用域与表面采样：作用域类型不产生实例，采样类型发射一个 kind 6 占位实例。
    // Offscreen scopes and surface sampling: the scope kinds emit no instance, the sampling kind emits one
    // kind 6 placeholder instance.
    const bool offscreenBegin = command.kind == CRIMSON_DRAW_OFFSCREEN_BEGIN;
    const bool offscreenEnd = command.kind == CRIMSON_DRAW_OFFSCREEN_END;
    const bool surfaceRegion = command.kind == CRIMSON_DRAW_SURFACE_REGION;
    // 常驻图像不带像素，只带宿主登记的身份；源矩形可以退化（表示整图），包围框仍须非空。
    // A resident image carries no pixels, only a host-registered identity; its source box may collapse (meaning the
    // whole image) while the destination box still has to be non-empty.
    const bool residentImage = command.kind == CRIMSON_DRAW_IMAGE;
    // 变换与不透明度是状态命令：不产生实例，却改变其后每条命令的几何与 alpha，因此必须被批次接受，
    // 否则模组在提交里压一次变换就整批归零。
    // Transform and opacity are state commands: they emit no instance but change the geometry and alpha of every
    // following command, so the batch must accept them — otherwise one pushed transform zeroes the whole batch.
    const bool transformState = command.kind == CRIMSON_DRAW_STATE_TRANSFORM;
    const bool opacityState = command.kind == CRIMSON_DRAW_STATE_OPACITY;
    if (!((command.kind >= CRIMSON_DRAW_TEXT_UTF8 && command.kind <= CRIMSON_DRAW_PATH_STROKE) ||
          command.kind == CRIMSON_DRAW_MESH || residentImage || transformState || opacityState ||
          clipState || clipPath || popState || layerState || offscreenBegin || offscreenEnd || surfaceRegion) ||
        !std::isfinite(command.left) || !std::isfinite(command.top) ||
        !std::isfinite(command.right) || !std::isfinite(command.bottom) ||
        !std::isfinite(command.stroke_width) || command.stroke_width < 0 ||
        command.stroke_width > kMaxStrokeWidth ||
        !std::isfinite(command.radius) || command.radius < 0) return false;
    if (command.kind == CRIMSON_DRAW_STATE_CLIP_ELLIPSE &&
        (command.right <= command.left || command.bottom <= command.top)) return false;
    if (clipPath) {
        if (!command.path_points || command.path_point_count < 3 ||
            command.path_point_count > CRIMSON_DRAW_MAX_CLIP_PATH_POINTS ||
            command.right <= command.left || command.bottom <= command.top) return false;
        float left = command.path_points[0].x, right = left;
        float top = command.path_points[0].y, bottom = top;
        float twiceArea = 0.0f;
        for (std::uint32_t i = 0; i < command.path_point_count; ++i)
            if (!std::isfinite(command.path_points[i].x) || !std::isfinite(command.path_points[i].y)) return false;
            else {
                const auto& next = command.path_points[(i + 1) % command.path_point_count];
                twiceArea += command.path_points[i].x * next.y - command.path_points[i].y * next.x;
                left = (std::min)(left, command.path_points[i].x);
                right = (std::max)(right, command.path_points[i].x);
                top = (std::min)(top, command.path_points[i].y);
                bottom = (std::max)(bottom, command.path_points[i].y);
            }
        if (command.left > left || command.top > top || command.right < right || command.bottom < bottom)
            return false;
        if (!std::isfinite(twiceArea) || std::fabs(twiceArea) <= 1.0e-6f) return false;
        return true;
    }
    if (transformState) {
        // 六个参数都必须有限；奇异矩阵不拒绝，它只是让几何塌缩，与绘制目标的口径一致。
        // All six parameters must be finite; a singular matrix is not refused, it merely collapses geometry, matching
        // the drawing target.
        for (int k = 0; k < 6; ++k)
            if (!std::isfinite(command.state[k])) return false;
        return true;
    }
    if (opacityState) return std::isfinite(command.state[0]);
    if (clipState || popState || command.kind == CRIMSON_DRAW_LAYER_END || offscreenEnd) return true;
    if (command.kind == CRIMSON_DRAW_LAYER_BEGIN) return command.paint && command.paint->layer;
    if (offscreenBegin)
        return command.paint && CRIMSON_PAINT_HAS(command.paint, surface) &&
               WritableSurfaceName(command.paint->surface);
    if (surfaceRegion) {
        // 采样接受可写表面与只读的 "@background"：名称在这里放行，后端能力由公开提交路由把关；
        // 目标框仍须非退化，落到下方的包围框检查。
        // Sampling accepts the writable surfaces and the read-only "@background": the name passes here and
        // the backend capability is gated on the public submission route. The destination box still has to
        // be non-degenerate and falls through to the box check below.
        if (!command.paint || !CRIMSON_PAINT_HAS(command.paint, surface) ||
            !SampleableSurfaceName(command.paint->surface)) return false;
        if (CRIMSON_PAINT_HAS(command.paint, surface_rotation) &&
            !std::isfinite(command.paint->surface_rotation)) return false;
        if (CRIMSON_PAINT_HAS(command.paint, surface_source)) {
            for (int k = 0; k < 4; ++k)
                if (!std::isfinite(command.paint->surface_source[k])) return false;
        }
    }
    if (command.kind == CRIMSON_DRAW_MESH) {
        if (!command.mesh_vertices || !command.mesh_indices || command.mesh_vertex_count < 3 ||
            !command.mesh_index_count || command.mesh_index_count % 3 ||
            command.mesh_vertex_count > CRIMSON_DRAW_MAX_PATH_POINTS ||
            command.mesh_index_count > CRIMSON_DRAW_MAX_PATH_POINTS * 3u || !command.pixels ||
            !command.pixel_width || !command.pixel_height || uint64_t(command.pixel_width) * 4 > command.stride ||
            uint64_t(command.stride) * command.pixel_height > command.byte_count) return false;
        for (unsigned i = 0; i < command.mesh_vertex_count; ++i) {
            const auto& v = command.mesh_vertices[i];
            if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.u) || !std::isfinite(v.v) ||
                v.u < 0 || v.u > 1 || v.v < 0 || v.v > 1) return false;
        }
        for (unsigned i = 0; i < command.mesh_index_count; ++i)
            if (command.mesh_indices[i] >= command.mesh_vertex_count) return false;
        return true;
    }
    if (fillPath || strokePath) {
        // 空指针、零点数与超过上限的点数一律拒绝，避免按不可信长度读取。
        // Reject a null list, a zero count and any count above the cap so nothing reads an untrusted length.
        if (!command.path_points || !command.path_point_count ||
            command.path_point_count > (strokePath ? CRIMSON_DRAW_MAX_STROKE_POINTS : CRIMSON_DRAW_MAX_PATH_POINTS))
            return false;
        if (command.path_point_count < (strokePath ? 2u : 3u)) return false;
        for (std::uint32_t i = 0; i < command.path_point_count; ++i) {
            if (!std::isfinite(command.path_points[i].x) || !std::isfinite(command.path_points[i].y))
                return false;
        }
        return true;
    }
    if (residentImage) {
        // 身份为零无法解析，不透明度与源矩形必须是有限值；不透明度按约定收敛到 0..1，不因此拒绝整批。
        // A zero identity cannot resolve, and the opacity and source box must be finite; the opacity is clamped to
        // 0..1 as documented rather than rejecting the batch over it.
        if (!command.image_id || !std::isfinite(command.image_opacity) ||
            !std::isfinite(command.source_left) || !std::isfinite(command.source_top) ||
            !std::isfinite(command.source_right) || !std::isfinite(command.source_bottom)) return false;
    }
    if (command.kind == CRIMSON_DRAW_BGRA) {
        // 源矩形必须有限：AddImage 会把它钳制到像素范围，否则越界源矩形会采样到图集相邻内容，
        // NaN 则会产生非法 UV。
        // The source box must be finite: AddImage clamps it into the pixel range, otherwise an out-of-range
        // source would sample neighbouring atlas content and NaN would produce illegal UVs.
        if (!std::isfinite(command.source_left) || !std::isfinite(command.source_top) ||
            !std::isfinite(command.source_right) || !std::isfinite(command.source_bottom)) return false;
    }
    if (command.kind != CRIMSON_DRAW_LINE && !(command.left < command.right && command.top < command.bottom))
        return false;
    if (command.kind == CRIMSON_DRAW_FILL_RECT_GRADIENT && command.paint &&
        CRIMSON_PAINT_HAS(command.paint, gradient_repeat_offset)) {
        const auto* paint = command.paint;
        if (paint->gradient_mode < CRIMSON_GRADIENT_AXIS || paint->gradient_mode > CRIMSON_GRADIENT_CONIC ||
            paint->gradient_tiling < CRIMSON_GRADIENT_CLAMP || paint->gradient_tiling > CRIMSON_GRADIENT_MIRROR ||
            !std::isfinite(paint->gradient_angle) || !std::isfinite(paint->gradient_repeat_scale) ||
            paint->gradient_repeat_scale < 0.0f || !std::isfinite(paint->gradient_repeat_offset)) return false;
    }
    return true;
}

constexpr float kCrossEpsilon = 1.0e-6f;

struct PathTriangle {
    Point a, b, c;
    float ca, cb, cc;
};

struct CachedStroke {
    std::vector<Point> points;
    std::vector<PathTriangle> triangles;
    float stroke = 0.f;
    bool closed = false;
    bool aliased = false;
};

// 几何与画笔和设备无关；每个绘制线程复用少量路线，不缓存裁剪或最终实例。
// Geometry is independent of paint and device. Each drawing thread retains a few paths without clip or instances.
struct StrokeCache {
    std::array<CachedStroke, 4> paths;
    unsigned replace = 0;
};
// 形状以像素距离计算覆盖率。图像和字形共用预乘 BGRA 图集。
// Shapes use pixel-distance coverage. Images and glyphs share a premultiplied BGRA atlas.
constexpr char kShader[] = R"hlsl(
struct Instance {
    float4 bounds;
    float4 color;
    float4 params;
    float4 uvRect;
    float4 clip;
    // 旋转位图的 UV 基底：xy 第一条边向量，zw 第二条边向量，原点为 bounds.xy；全零表示轴对齐。
    // UV basis of a rotated bitmap: xy is the first edge vector and zw the second, with the origin in bounds.xy;
    // all zero means axis-aligned.
    float4 uvBasis;
    float4 color1;
    float4 color2;
    float2 meshUv0;
    float2 meshUv1;
    float2 meshUv2;
    float4 gradientBounds;
    float gradientAxis;
    float gradientTiling;
    float gradientScale;
    float gradientOffset;
    uint gradientEnabled;
    uint clipDescriptorIndices[8];
    uint clipDescriptorCount;
    // 界面图集切片序号：0xFFFFFFFF 表示不采样图集数组、走 t2 二维表面路径；与 C++ 侧 Instance 尾部布局一致。
    // UI atlas slice index: 0xFFFFFFFF samples no array slice and takes the t2 2D surface path; matches the
    // tail layout of the C++ Instance struct.
    uint sliceIndex;
    uint instancePadding[3];
};
struct ClipDescriptor {
    float4 bounds;
    uint kind;
    uint pathOffset;
    uint pathCount;
    uint reserved;
};
StructuredBuffer<Instance> instances : register(t0);
Texture2D<float4> atlas : register(t1);
// t2 是每绘制范围绑定的二维纹理：命名离屏表面、图层合成目标与游戏帧副本（kind 6 哨兵实例采样它）。
// t2 is the per-draw-range 2D texture: named offscreen surfaces, layer composite targets and the game-frame
// copy (sampled by kind 6 sentinel instances).
Texture2D<float4> surfaceTex : register(t2);
StructuredBuffer<ClipDescriptor> clipDescriptors : register(t3);
StructuredBuffer<float2> clipPathVertices : register(t4);
// t5 是常驻界面位图图集纹理数组：每片独立的 2048x2048，kind 6 位图实例按 sliceIndex 采样，整段 Record 恒定绑定。
// t5 is the resident UI bitmap atlas texture array: independent 2048x2048 slices, sampled by kind 6 bitmap
// instances through sliceIndex, bound constantly for the whole Record.
Texture2DArray<float4> uiAtlas : register(t5);
SamplerState sampler0 : register(s0);
cbuffer Frame : register(b0) { float2 size; float white; float pad; };
struct Vertex {
    float4 position : SV_POSITION;
    nointerpolation uint shapeId : INDEX;
    float coverage : TEXCOORD0;
};
Vertex VS(uint vertex : SV_VertexID, uint id : SV_InstanceID) {
    Instance item = instances[id];
    float2 uv = float2((vertex == 1 || vertex == 2 || vertex == 4) ? 1 : 0,
                       vertex >= 2 && vertex != 3 ? 1 : 0);
    float2 position = lerp(item.bounds.xy, item.bounds.zw, uv);
    float kind = item.params.x;
    if (kind == 2) {
        float2 start = item.bounds.xy, finish = item.bounds.zw;
        float2 delta = finish - start;
        float length0 = length(delta);
        float2 axis = length0 > 0.0001 ? delta / length0 : float2(1, 0);
        float2 perpendicular = float2(-axis.y, axis.x);
        float pad = item.params.y * 0.5 + 1;
        position = start + axis * lerp(-pad, length0 + pad, uv.x) + perpendicular * lerp(-pad, pad, uv.y);
    } else if (kind == 7 || kind == 8 || kind == 11) {
        // 三角形：三个顶点直接来自实例（p0=bounding.xy、p1=bounding.zw、p2=params.yz）；
        // 六次顶点调用里的第二个三角形退化成一个点，保证同一像素只被混合一次。
        // Triangle: the three vertices come straight from the instance (p0=bounds.xy, p1=bounds.zw,
        // p2=params.yz); the second triangle of the six vertex calls collapses to one point so no pixel is
        // blended twice. kind 11（CPU 细分三角形）与 kind 7 顶点布局相同。
        // kind 11 (CPU-tessellated triangle) shares the kind 7 vertex layout.
        position = vertex >= 3 ? item.bounds.xy
            : (vertex == 2 ? item.params.yz : (vertex == 1 ? item.bounds.zw : item.bounds.xy));
    } else if (kind < 2) {
        float pad = 1.0 + item.params.y * 0.5;
        position += lerp(-pad, pad, uv);
    } else if ((kind == 3 || kind == 6) && (dot(item.uvBasis.xy, item.uvBasis.xy) + dot(item.uvBasis.zw, item.uvBasis.zw)) > 0) {
        // 旋转位图：每个角取原点加两条边向量的组合，各自带自己的 uv，旋转与错切都精确。
        // A rotated bitmap: each corner is the origin plus a combination of the two edge vectors, so every corner
        // carries its own uv and rotation and shear are exact.
        position = item.bounds.xy + uv.x * item.uvBasis.xy + uv.y * item.uvBasis.zw;
    }
    Vertex output;
    output.position = float4(position / size * float2(2, -2) + float2(-1, 1), 0, 1);
    output.shapeId = id;
    output.coverage = kind == 11 ? item.uvRect[vertex % 3] : 1.f;
    return output;
}
float3 LinearSrgb(float3 value) {
    return lerp(pow((value + 0.055) / 1.055, 2.4), value / 12.92, step(value, 0.04045));
}
float GradientAmount(float2 p, float4 bounds, float mode, float angle, float axis) {
    float2 span = max(bounds.zw - bounds.xy, float2(0.0001, 0.0001));
    float2 uv = (p - bounds.xy) / span;
    if (mode == 0) return axis > 0.5 ? saturate(uv.y) : saturate(uv.x);
    float2 direction = float2(cos(angle), sin(angle));
    if (mode == 1) return 0.5 + dot(uv - 0.5, direction) / (abs(direction.x) + abs(direction.y));
    if (mode == 2) return length(uv - 0.5) * 2;
    return frac((atan2(uv.y - 0.5, uv.x - 0.5) - angle) / 6.283185307);
}
float TileGradient(float t, float tiling, float scale, float offset) {
    if (tiling == 0) return saturate(t + offset);
    t = t * (scale > 0 ? scale : 1) + offset;
    return tiling == 2 ? 1 - abs(frac(t * 0.5) * 2 - 1) : frac(t);
})hlsl"
// Split the shader before the pixel entry point to avoid MSVC C2026.
R"hlsl(
float4 PS(Vertex input) : SV_TARGET {
    Instance item = instances[input.shapeId];
    float kind = item.params.x;
    float2 p = input.position.xy;
    // gradientEnabled 的最高位携带抗锯齿标记：置位时所有解析抗锯齿改为硬边。
    // The top bit of gradientEnabled carries the antialias flag: when set, all analytical AA becomes hard-edged.
    const bool aliased = (item.gradientEnabled & 0x80000000) != 0;
    if (item.clip.z < item.clip.x || item.clip.w < item.clip.y) discard;
    if (item.clip.z > item.clip.x && (any(p < item.clip.xy) || any(p >= item.clip.zw))) discard;
    float shapeClipCoverage = 1.0;
    for (uint clipIndex = 0; clipIndex < item.clipDescriptorCount; ++clipIndex) {
        ClipDescriptor descriptor = clipDescriptors[item.clipDescriptorIndices[clipIndex]];
        if (descriptor.kind == 1) {
            float2 radius = (descriptor.bounds.zw - descriptor.bounds.xy) * 0.5;
            float2 normalized = (p - (descriptor.bounds.xy + radius)) / max(radius, float2(0.0001, 0.0001));
            float distanceToEdge = (length(normalized) - 1.0) * min(radius.x, radius.y);
            if (aliased) {
                if (distanceToEdge > 0.0) discard;
            } else {
                if (distanceToEdge > 0.5) discard;
                shapeClipCoverage *= saturate(0.5 - distanceToEdge);
            }
            continue;
        }
        const uint start = descriptor.pathOffset;
        const uint vertexCount = descriptor.pathCount;
        bool inside = false;
        float distanceSquared = 3.402823466e+38;
        for (uint vertexIndex = 0, previous = vertexCount - 1; vertexIndex < vertexCount; previous = vertexIndex++) {
            float2 a = clipPathVertices[start + previous];
            float2 b = clipPathVertices[start + vertexIndex];
            float2 segment = b - a;
            float segmentLength = max(dot(segment, segment), 0.000001);
            float t = saturate(dot(p - a, segment) / segmentLength);
            float2 delta = p - (a + t * segment);
            distanceSquared = min(distanceSquared, dot(delta, delta));
            if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x-a.x) * (p.y-a.y) / (b.y-a.y) + a.x)
                inside = !inside;
        }
        float signedDistance = (inside ? -1.0 : 1.0) * sqrt(distanceSquared);
        if (aliased) {
            if (signedDistance > 0.0) discard;
        } else {
            if (signedDistance > 0.5) discard;
            shapeClipCoverage *= saturate(0.5 - signedDistance);
        }
    }
    float4 color = item.color;
    if (kind == 7 || kind == 8) {
        // 三角形：重心坐标内测 —— 三条边的有向距离取最小者即内部深度（负值在外部），
        // 1 像素解析抗锯齿把深度换算成覆盖率，输出保持预乘，裁剪与白点映射与其他类型一致。
        // Triangle: a barycentric inside test. The smallest signed edge distance is the interior depth, negative
        // outside; an analytical one-pixel edge turns it into coverage. Output stays premultiplied, and clip and
        // SDR white mapping behave exactly as for the other kinds.
        float2 a = item.bounds.xy;
        float2 b = item.bounds.zw;
        float2 c = item.params.yz;
        float2 ab = b - a, bc = c - b, ca = a - c;
        float twiceArea = ab.x * bc.y - ab.y * bc.x;
        float coverage = 0;
        // 零面积三角形不覆盖任何像素：分母同时用于判断退化，避免除零。
        // A zero-area triangle covers nothing; the same determinant detects degeneracy and avoids division by zero.
        if (abs(twiceArea) > 0.0001) {
            float orientation = twiceArea > 0 ? 1.0 : -1.0;
            float d0 = (ab.x * (p.y - a.y) - ab.y * (p.x - a.x)) * orientation / max(length(ab), 0.0001);
            float d1 = (bc.x * (p.y - b.y) - bc.y * (p.x - b.x)) * orientation / max(length(bc), 0.0001);
            float d2 = (ca.x * (p.y - c.y) - ca.y * (p.x - c.x)) * orientation / max(length(ca), 0.0001);
            const float edgeDepth = min(d0, min(d1, d2));
            coverage = aliased ? (edgeDepth >= 0.0 ? 1.0 : 0.0) : saturate(0.5 + edgeDepth);
        }
        if (kind == 8 && coverage > 0) {
            float w1 = ((p.x-a.x)*(c.y-a.y) - (p.y-a.y)*(c.x-a.x)) / twiceArea;
            float w2 = ((b.x-a.x)*(p.y-a.y) - (b.y-a.y)*(p.x-a.x)) / twiceArea;
            float w0 = 1.0 - w1 - w2;
            float4 vertexColor = item.color*w0 + item.color1*w1 + item.color2*w2;
            float2 uv = item.meshUv0*w0 + item.meshUv1*w1 + item.meshUv2*w2;
            float4 texel = atlas.Sample(sampler0, uv);
            color.a = texel.a * vertexColor.a * coverage;
            color.rgb = texel.rgb / max(texel.a, 0.00001) * vertexColor.rgb;
        } else if (kind == 7 && (item.gradientEnabled & 1) != 0) {
            float t = GradientAmount(p, item.gradientBounds, item.uvBasis.x, item.uvBasis.y, item.gradientAxis);
            t = TileGradient(t, item.gradientTiling, item.gradientScale, item.gradientOffset);
            color = lerp(item.color, item.color2, t);
            color.a *= coverage;
        } else {
            color.a *= coverage;
        }
        if (white > 0) color.rgb = LinearSrgb(color.rgb) * (white / 80.0);
        color.a *= shapeClipCoverage;
        return float4(color.rgb * color.a, color.a);
    }
    if (kind == 11) {
        if ((item.gradientEnabled & 1) != 0) {
            float t = GradientAmount(p, item.gradientBounds, item.uvBasis.x, item.uvBasis.y, item.gradientAxis);
            t = TileGradient(t, item.gradientTiling, item.gradientScale, item.gradientOffset);
            color = lerp(item.color, item.color2, t);
        }
        if (input.coverage <= 0) discard;
        color.a *= input.coverage * shapeClipCoverage;
        if (white > 0) color.rgb = LinearSrgb(color.rgb) * (white / 80.0);
        return float4(color.rgb * color.a, color.a);
    }
    if (kind == 3 || kind == 6) {
        float2 basisU = item.uvBasis.xy;
        float2 basisV = item.uvBasis.zw;
        float2 t;
        if (dot(basisU, basisU) + dot(basisV, basisV) > 0) {
            // 旋转位图：解出角点坐标 (u,v)，越出 [0,1] 的像素不画，与轴对齐位图的硬边一致。
            // A rotated bitmap solves its corner coordinates (u,v); anything outside [0,1] is dropped, matching the
            // hard edge of an axis-aligned bitmap.
            float2 d = p - item.bounds.xy;
            float determinant = basisU.x * basisV.y - basisU.y * basisV.x;
            if (abs(determinant) < 0.000001) discard;
            t = float2((d.x * basisV.y - d.y * basisV.x) / determinant,
                       (basisU.x * d.y - basisU.y * d.x) / determinant);
            if (any(t < 0) || any(t > 1)) discard;
        } else {
            t = (p - item.bounds.xy) / (item.bounds.zw - item.bounds.xy);
        }
        float2 uv = lerp(item.uvRect.xy, item.uvRect.zw, t);
        float4 limits = item.uvRect + item.color1;
        const float2 clamped = clamp(uv, limits.xy, limits.zw);
        float4 texel;
        if (kind == 3) {
            const float2 halfTexel = min(0.5 / 2048.0, (item.uvRect.zw - item.uvRect.xy) * 0.5);
            texel = atlas.Sample(sampler0, clamp(uv, item.uvRect.xy + halfTexel, item.uvRect.zw - halfTexel));
        } else if (item.sliceIndex == 0xFFFFFFFF) {
            // 哨兵实例：命名离屏表面、图层合成与游戏帧副本，采样本范围绑定的二维纹理。
            // Sentinel instances — named offscreen surfaces, layer composites and the game-frame copy — sample
            // the per-range 2D texture.
            texel = surfaceTex.Sample(sampler0, clamped);
        } else {
            // 常驻界面位图：按实例携带的切片序号采样图集数组，每片独立的 0..1 UV 空间，加片无需重缩放已有实例。
            // Resident UI bitmaps sample the atlas array at the instance's slice index; each slice owns an
            // independent 0..1 UV space, so adding slices never rescales already-emitted instances.
            texel = uiAtlas.Sample(sampler0, float3(clamped, float(item.sliceIndex)));
        }
        color = float4(texel.rgb / max(texel.a, 0.00001) * item.color.rgb, texel.a * item.color.a);
        if (white > 0) color.rgb = LinearSrgb(color.rgb) * (white / 80.0);
        color.a *= shapeClipCoverage;
        return float4(color.rgb * color.a, color.a);
    }
    if (kind == 5) {
        float2 span = item.bounds.zw - item.bounds.xy;
        float t = item.params.z > 0.5
            ? saturate((p.y - item.bounds.y) / max(span.y, 0.0001))
            : saturate((p.x - item.bounds.x) / max(span.x, 0.0001));
        const float mode = item.uvBasis.x;
        const float2 uv = (p - item.bounds.xy) / max(span, float2(0.0001, 0.0001));
        const float angle = item.uvBasis.y;
        const float2 direction = float2(cos(angle), sin(angle));
        if (mode == 1) t = 0.5 + dot(uv - 0.5, direction) / (abs(direction.x) + abs(direction.y));
        else if (mode == 2) t = length(uv - 0.5) * 2;
        else if (mode == 3) t = frac((atan2(uv.y - 0.5, uv.x - 0.5) - angle) / 6.283185307);
        if (abs(item.uvBasis.z) > 0) {
            const float scale = abs(item.uvBasis.z);
            t = t * scale + item.uvBasis.w;
            t = item.uvBasis.z < 0 ? 1 - abs(frac(t * 0.5) * 2 - 1) : frac(t);
        } else {
            t = saturate(t + item.uvBasis.w);
        }
        color = lerp(item.color, item.uvRect, t);
    } else if (kind >= 3) {
        float2 t = (p - item.bounds.xy) / (item.bounds.zw - item.bounds.xy);
        float2 uv = lerp(item.uvRect.xy, item.uvRect.zw, t);
        float4 texel = atlas.Sample(sampler0, uv);
        if (kind == 4) color.a *= texel.a;
        else color *= float4(texel.rgb / max(texel.a, 0.00001), texel.a);
    } else {
        float distance0;
        float stroke = item.params.y;
        if (kind == 2) {
            float2 segment = item.bounds.zw - item.bounds.xy;
            float2 d = p - item.bounds.xy;
            distance0 = length(d - segment * saturate(dot(d, segment) / max(dot(segment, segment), 0.00001)));
        } else {
            float2 halfSize = (item.bounds.zw - item.bounds.xy) * 0.5;
            float2 d = abs(p - (item.bounds.xy + halfSize));
            if (kind == 1) {
                float k = length(d / halfSize);
                distance0 = (k - 1.0) * min(halfSize.x, halfSize.y);
            } else {
                float radius = item.params.z;
                float2 q = d - halfSize + radius;
                distance0 = length(max(q, 0)) + min(max(q.x, q.y), 0) - radius;
            }
        }
        const float signedDist = stroke > 0 ? abs(distance0) - stroke * 0.5 : distance0;
        float coverage = aliased ? (signedDist < 0.0 ? 1.0 : 0.0) : saturate(0.5 - signedDist);
        if ((item.gradientEnabled & 1) != 0) {
            float t = GradientAmount(p, item.gradientBounds, item.uvBasis.x, item.uvBasis.y, item.gradientAxis);
            t = TileGradient(t, item.gradientTiling, item.gradientScale, item.gradientOffset);
            color = lerp(item.color, item.color2, t);
        }
        color.a *= coverage;
    }
    if (white > 0) color.rgb = LinearSrgb(color.rgb) * (white / 80.0);
    color.a *= shapeClipCoverage;
    return float4(color.rgb * color.a, color.a);
}
)hlsl";

// 滤镜着色器：整屏三角形在层表面与滤镜暂存表面之间搬运像素。四种模式共用一段代码：
// 模式 0 是沿给定方向的高斯累加（可分离两遍模糊的每一遍），模式 1 用模糊后的 alpha 画出投影，
// 模式 2 复制并套 5x4 颜色矩阵，模式 3 叠加确定性噪点。自己的内容用镜像采样，因此层边界外不会拉出硬边。
// The filter shader: a fullscreen triangle moves pixels between a layer surface and filter scratch. One body
// serves four modes: mode 0 accumulates a Gaussian along one direction (each pass of the separable blur),
// mode 1 paints a drop shadow from the blurred alpha, mode 2 copies through the 5x4 colour matrix, and
// mode 3 adds deterministic noise. Own content samples with mirror addressing, so a layer boundary never
// smears a hard edge.
constexpr char kFilterShader[] = R"hlsl(
Texture2D<float4> source : register(t0);
SamplerState clampSampler : register(s0);
SamplerState mirrorSampler : register(s1);
SamplerState wrapSampler : register(s2);
cbuffer Filter : register(b0) {
    float4 dst;         // xy 目标区域左上角像素，zw 目标区域宽高
    float4 src;         // xy 源区域左上角像素，zw 源区域宽高
    float4 params;      // x 模式，y 采样步数，z sigma，w 颜色矩阵混合比（模式 2）或噪点强度（模式 3）
    float4 dir;         // xy 采样方向，z 噪点种子（模式 3），w 保留
    float4 tint;        // 投影颜色，直通 alpha
    float4 size;        // xy 源纹理尺寸，zw 目标纹理尺寸
    float4 offset;      // xy 投影偏移像素，z 边缘取样模式（CrimsonBlurEdge），w 保留
    float4 colorMatrix[5];   // 5x4 颜色矩阵（5 行 4 列），行主序，最后一行是加性偏移
                             // 5x4 colour matrix (5 rows, 4 columns), row major, last row additive
};
struct VertexOut {
    float4 position : SV_POSITION;
};
VertexOut VSFilter(uint vertex : SV_VertexID) {
    // 整屏三角形：三次顶点调用覆盖整个目标，不需要顶点缓冲。
    // Fullscreen triangle: three vertex calls cover the whole target with no vertex buffer.
    float2 corner = float2((vertex << 1) & 2, vertex & 2);
    VertexOut output;
    output.position = float4(corner * float2(2, -2) + float2(-1, 1), 0, 1);
    return output;
}
// 边缘取样按 offset.z 选择寻址模式，取 CrimsonBlurEdge：0 夹取、1 镜像、2 重复。
// Anything else was rejected at record time, so the mirror branch is the safe default.
// Edge sampling picks the address mode from offset.z, taking CrimsonBlurEdge: 0 clamp, 1 mirror, 2 wrap.
float4 SampleEdge(float2 uv, int edge) {
    if (edge == 0) return source.Sample(clampSampler, uv);
    if (edge == 2) return source.Sample(wrapSampler, uv);
    return source.Sample(mirrorSampler, uv);
}
float4 PSFilter(VertexOut input) : SV_TARGET {
    // 目标像素换算回目标区域的 0..1，再映射到源区域的像素与纹理坐标。
    // The target pixel maps back to 0..1 inside the destination region and then to the source region's pixels
    // and texture coordinates.
    float2 local = (input.position.xy - dst.xy) / max(dst.zw, float2(1, 1));
    float2 uv = (src.xy + local * src.zw) / max(size.xy, float2(1, 1));
    int mode = (int)params.x;
    if (mode == 1) {
        // 投影：只取模糊后的 alpha，颜色由 tint 决定，输出预乘。采样位置按 offset 平移（像素换算成纹理坐标），
        // 否则阴影会直接压在内容下面，偏移参数形同虚设。
        // Drop shadow: only the blurred alpha is read, the colour comes from tint and the result is premultiplied.
        // The sample position shifts by offset (pixels converted to texture coordinates); without this the shadow
        // lands directly under the content and the offset parameter does nothing.
        float2 shifted = uv - offset.xy / max(size.xy, float2(1, 1));
        float coverage = SampleEdge(shifted, (int)offset.z).a;
        return float4(tint.rgb * tint.a * coverage, tint.a * coverage);
    }
    if (mode == 2) {
        // 颜色分级：直通颜色乘 4x5 矩阵后重新预乘。params.w 是 matrix_amount，
        // 在直通色与分级色之间混合，0 表示完全不改色。
        // Colour grading: the straight colour goes through the 4x5 matrix and is premultiplied again.
        // params.w is matrix_amount, blending between the straight and graded colour; 0 leaves it unchanged.
        float4 texel = SampleEdge(uv, (int)offset.z);
        float4 straight = float4(texel.rgb / max(texel.a, 0.00001), texel.a);
        float4 graded = float4(dot(straight, colorMatrix[0]), dot(straight, colorMatrix[1]),
                               dot(straight, colorMatrix[2]), dot(straight, colorMatrix[3])) + colorMatrix[4];
        graded = lerp(straight, graded, saturate(params.w));
        graded.rgb = saturate(graded.rgb);
        graded.a = saturate(graded.a);
        return float4(graded.rgb * graded.a, graded.a);
    }
    if (mode == 3) {
        // 噪点：按像素位置与种子做确定性哈希，生成单色胶片颗粒。dir.z 是种子，
        // params.w 是强度（0 到 1）。同一种子同一位置永远得到同一个值，
        // 因此两条后端与逐帧重绘的结果完全一致。
        // Noise: deterministic per-pixel hash of position and seed produces monochrome film grain.
        // dir.z is the seed, params.w is the strength (0 to 1). The same seed at the same pixel always
        // yields the same value, so both backends and every redraw produce identical results.
        float4 texel = SampleEdge(uv, (int)offset.z);
        float2 pixel = input.position.xy;
        float seed = dir.z;
        float n = frac(sin(dot(pixel, float2(12.9898, 78.233)) + seed * 0.001) * 43758.5453);
        float grain = (n - 0.5) * 2.0 * saturate(params.w);
        float3 rgb = texel.rgb / max(texel.a, 0.00001);
        rgb = saturate(rgb + grain);
        return float4(rgb * texel.a, texel.a);
    }
    // 可分离高斯：权重按 sigma 在着色器内计算，步数由质量旋钮决定，边缘取样模式由 offset.z 选择。
    // Separable Gaussian: weights follow sigma inside the shader, the tap count comes from the quality knob and
    // the edge address mode is chosen by offset.z.
    float sigma = max(params.z, 0.0001);
    float taps = params.y;
    float2 step = dir.xy / max(size.xy, float2(1, 1));
    float weightSum = 0;
    float4 sum = 0;
    for (int i = -16; i <= 16; ++i) {
        if (abs(i) > taps) continue;
        float weight = exp(-(i * i) / (2 * sigma * sigma));
        sum += SampleEdge(uv + step * i, (int)offset.z) * weight;
        weightSum += weight;
    }
    return sum / max(weightSum, 0.0001);
}
)hlsl";

// 滤镜与实例着色器分开编译，互不影响字节码缓存。
// Filter and instance shaders compile separately so neither disturbs the other bytecode cache.
bool FilterShaders(ComPtr<ID3DBlob>& vertex, ComPtr<ID3DBlob>& pixel) {
    static std::once_flag once;
    static ComPtr<ID3DBlob> cachedVertex, cachedPixel;
    std::call_once(once, [] {
        ComPtr<ID3DBlob> vertexError, pixelError;
        HRESULT vertexHr = D3DCompile(kFilterShader, sizeof(kFilterShader)-1, nullptr, nullptr, nullptr,
                                      "VSFilter", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &cachedVertex,
                                      &vertexError);
        HRESULT pixelHr = D3DCompile(kFilterShader, sizeof(kFilterShader)-1, nullptr, nullptr, nullptr,
                                     "PSFilter", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &cachedPixel,
                                     &pixelError);
        // 编译失败时把编译器原文写进宿主日志：着色器错误是静默的，否则只会看到一个 false。
        // On a compile failure the compiler's own message goes to the host log: shader errors are silent
        // otherwise and all a caller sees is a false.
        if (FAILED(vertexHr) && vertexError)
            cmm::LogError("Crimson Mod Menu: filter vertex shader failed to compile: %s",
                          static_cast<const char*>(vertexError->GetBufferPointer()));
        if (FAILED(pixelHr) && pixelError)
            cmm::LogError("Crimson Mod Menu: filter pixel shader failed to compile: %s",
                          static_cast<const char*>(pixelError->GetBufferPointer()));
        if (FAILED(vertexHr) || FAILED(pixelHr)) {
            cachedVertex.Reset();
            cachedPixel.Reset();
        }
    });
    vertex = cachedVertex;
    pixel = cachedPixel;
    return vertex && pixel;
}

// 同一组字节码供两个后端与所有设备复用。
// Reuse one set of shader bytecode across both backends and all devices.
bool DrawShaders(ComPtr<ID3DBlob>& vertex, ComPtr<ID3DBlob>& pixel) {
    static std::once_flag once;
    static ComPtr<ID3DBlob> cachedVertex, cachedPixel;
    std::call_once(once, [] {
        if (FAILED(D3DCompile(kShader, sizeof(kShader)-1, nullptr, nullptr, nullptr,
                             "VS", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &cachedVertex, nullptr)) ||
            FAILED(D3DCompile(kShader, sizeof(kShader)-1, nullptr, nullptr, nullptr,
                             "PS", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &cachedPixel, nullptr))) {
            cachedVertex.Reset();
            cachedPixel.Reset();
        }
    });
    vertex = cachedVertex;
    pixel = cachedPixel;
    return vertex && pixel;
}

bool Buffer(ID3D12Device* device, UINT64 size, ID3D12Resource** result) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = desc.DepthOrArraySize = desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(result)));
}

void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource,
                D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    list->ResourceBarrier(1, &barrier);
}

}

void GpuDrawBatch::SetFont(NativeFont* font) {
    if (font == font_) return;
    font_ = font;
    glyphRevision_ = NextAtlasRevision();
    // 缓存清空后游标回绕、旧行会被重写：换取全新全局唯一代际，后端据此整段重传而不是只传尾行。
    // The cache clear rewinds the cursor and old rows get rewritten: take a fresh globally unique generation so
    // backends re-upload the whole atlas instead of only the tail rows.
    glyphGeneration_ = NextGlyphGeneration();
    glyphs_.clear();
    // 整行阴影缓存的图集区域随字形缓存一并失效，必须同时清空。
    // Whole-line shadow cache entries point into atlas space reused by the glyph cache; clear together.
    shadowLines_.clear();
    shadowLineBytes_ = 0;
    glyphX_ = glyphY_ = glyphRowHeight_ = 0;
}

void GpuDrawBatch::Begin(NativeFont* font) {
    SetFont(font);
    commandFonts_.reset();
    if (!glyphGeneration_) glyphGeneration_ = NextGlyphGeneration();
    // 固定的 50% 阈值存在死区：图像从图集底部向上分配（imageY_ 递减），图像占用超过一半后字形会先撞到
    // imageY_ 而 Allocate 失败，50% 阈值却永远触发不到，字形分配就此永久失败。这里补充间隙检查：
    // 字形区底边（glyphTop）与图像区顶边（imageY_，此处仍是上一帧的值，本帧重置在下方）之间的空隙
    // 小于 AtlasHeight/4 就提前清理。没有任何图像时 imageY_ == AtlasHeight，间隙条件退化为
    // glyphTop > 3/4 AtlasHeight，不会早于原有的 50% 条件触发。
    // The fixed 50% threshold has a dead zone: images allocate from the atlas bottom up (imageY_ decreases),
    // so once images occupy more than half, glyphs hit imageY_ first, Allocate fails, and the 50% threshold is
    // never reached — glyph allocation fails permanently. Also clean when the gap between the glyph region's
    // bottom edge (glyphTop) and the image region's top edge (imageY_, still last frame's value here; this
    // frame's reset happens below) shrinks below AtlasHeight/4. With no images imageY_ == AtlasHeight and the
    // gap condition degenerates to glyphTop > 3/4 AtlasHeight, never firing earlier than the original 50% one.
    const unsigned glyphTop = glyphY_ + glyphRowHeight_;
    if (glyphTop > AtlasHeight / 2 ||
        glyphTop + (AtlasHeight - imageY_) + AtlasHeight / 4 > AtlasHeight) {
        glyphRevision_ = NextAtlasRevision();
        // 同 SetFont：缓存清空伴随游标回绕，换取全新全局唯一代际供后端判断整段重传。
        // Same as SetFont: the cache clear rewinds the cursor, so take a fresh globally unique generation for
        // the backends' full re-upload decision.
        glyphGeneration_ = NextGlyphGeneration();
        glyphs_.clear();
        // 整行阴影缓存与字形缓存共用图集空间，清字形缓存时必须一并清空。
        // The whole-line shadow cache shares atlas space with the glyph cache; clear both together.
        shadowLines_.clear();
        shadowLineBytes_ = 0;
        glyphX_ = glyphY_ = glyphRowHeight_ = 0;
    }
    // 挂起的界面图集重排只在帧边界执行：上一帧的实例已经提交，此处清空登记表不会让任何已发射实例的
    // uv 失效。中帧重排会让本帧早先发射的四边形采样被清零或重分配的图集空间。
    // A pending UI-atlas repack runs only at the frame boundary: the previous frame's instances are
    // already submitted, so dropping the registry here cannot invalidate any emitted quad's uv. A
    // mid-frame repack would make quads emitted earlier this frame sample zeroed or reassigned space.
    if (uiRepackPending_) {
        images_.clear();
        // 装包游标整组重置到第 0 片原点；已分配切片数保留高水位不回缩——回缩会让“装满—重排—再撑满”的场景
        // 每帧来回重分配向量与后端纹理数组。重排只会在切片触顶时挂起，常规场景不会执行到这里。
        // The packer cursor resets as a group to slice 0's origin; the allocated slice count keeps its
        // high-water mark instead of shrinking — shrinking would make a fill-repack-refill scenario reallocate
        // the vector and the backend texture arrays every frame. A repack pends only at the slice cap, so
        // routine scenarios never reach here.
        uiX_ = uiY_ = uiRowHeight_ = 0;
        uiCurrentSlice_ = 0;
        if (!uiAtlas_.empty()) std::fill(uiAtlas_.begin(), uiAtlas_.end(), 0);
        ++uiRevision_;
        uiUploadRevision_ = NextAtlasRevision();
        uiRepackPending_ = false;
        // 新的一代从零测量；失败计数保留整个批次生命周期。
        // A new epoch measures from zero; the failure counter keeps the batch lifetime.
        uiDemandBytes_ = 0;
        uiPeakRows_ = 0;
    }
    instances_.clear();
    layerOperations_.clear();
    layerOperationStack_.clear();
    // 混合模式每帧回到默认值，避免上一帧的模式泄漏到本帧。
    // The blend mode returns to its default every frame so a previous frame's mode never leaks into this one.
    blend_ = BlendMode::Normal;
    imageX_ = imageRowHeight_ = 0;
    imageY_ = AtlasHeight;
    glyphRows_ = 0;
    acceptedAll_ = true;
    gameFrameRequested_ = false;
    // 每帧从空裁剪栈开始；页面在帧内向内压入并在结束前弹出。
    // Every frame starts with an empty clip stack; a page pushes within the frame and pops before it ends.
    clipStates_.clear();
    clipDescriptors_.clear();
    clipPathVertices_.clear();
    // 变换与不透明度同样每帧复位，否则上一帧模组忘记的弹栈会泄漏进本帧。
    // Transform and opacity reset every frame too, so a push a mod forgot to pop last frame cannot leak into this one.
    transform_ = Matrix{};
    opacity_ = 1.0f;
    stateStack_.clear();
    // 每帧的状态压栈与路径点预算计数随帧清零。
    // The per-frame state-push and path-point budget counters reset with the frame.
    frameStatePushes_ = 0;
    framePathPoints_ = 0;
}

bool GpuDrawBatch::Allocate(unsigned width, unsigned height, Region& region) {
    if (!width || !height || width > AtlasWidth - 2 || height > AtlasHeight - 2) return false;
    const unsigned tileW = width + 2, tileH = height + 2;
    if (allocatingImage_) {
        if (imageX_ + tileW > AtlasWidth || tileH > imageRowHeight_) {
            if (tileH > imageY_ || imageY_ - tileH < glyphY_ + glyphRowHeight_) return false;
            imageY_ -= tileH;
            imageRowHeight_ = tileH;
            imageX_ = 0;
        }
        region = {imageX_ + 1, imageY_ + 1, width, height};
        imageX_ += tileW;
    } else {
        if (glyphX_ + tileW > AtlasWidth) {
            glyphY_ += glyphRowHeight_;
            glyphX_ = glyphRowHeight_ = 0;
        }
        if (glyphY_ + tileH > imageY_) return false;
        region = {glyphX_ + 1, glyphY_ + 1, width, height};
        glyphX_ += tileW;
        glyphRowHeight_ = (std::max)(glyphRowHeight_, tileH);
    }
    if (atlas_.empty()) atlas_.resize(size_t(kAtlasPitch) * AtlasHeight);
    for (unsigned y = region.y - 1; y <= region.y + height; ++y)
        std::memset(atlas_.data() + size_t(y) * kAtlasPitch + (region.x - 1) * 4, 0, tileW * 4);
    return true;
}

void GpuDrawBatch::Quad(float left, float top, float right, float bottom, CrimsonColorRGBA color,
                       float kind, float stroke, float radius, const Region* region, const CrimsonDrawCommand* clip) {
    Instance instance{{left, top, right, bottom},
        {color.r / 255.f, color.g / 255.f, color.b / 255.f, color.a / 255.f},
        {kind, stroke, radius, 0.f}, {}, {}};
    if (region) {
        instance.texture[0] = float(region->x) / AtlasWidth;
        instance.texture[1] = float(region->y) / AtlasHeight;
        instance.texture[2] = float(region->x + region->width) / AtlasWidth;
        instance.texture[3] = float(region->y + region->height) / AtlasHeight;
        if (clip) {
            glyphRows_ = (std::max)(glyphRows_, region->y + region->height + 1);
            instance.clip[0] = clip->left;
            instance.clip[1] = clip->top;
            instance.clip[2] = clip->right;
            instance.clip[3] = clip->bottom;
        }
    }
    // 混合模式随实例携带，落在参数块唯一空闲的第四个 float 上，实例布局不变。
    // The blend mode rides with the instance in the parameter block's only unused fourth float, so the layout
    // does not change.
    instance.params[3] = float(static_cast<std::uint32_t>(blend_));
    // 抗锯齿标记放在 gradientEnabled 的最高位，bit 0 的渐变语义不受影响。
    // The antialias flag rides in the top bit of gradientEnabled; bit 0's gradient meaning is unaffected.
    instance.gradientEnabled = aliased_ ? 0x80000000u : 0u;
    instances_.push_back(instance);
}

bool GpuDrawBatch::AddShape(const CrimsonDrawCommand& command) {
    const bool line = command.kind == CRIMSON_DRAW_LINE;
    const bool ellipse = command.kind == CRIMSON_DRAW_ELLIPSE || command.kind == CRIMSON_DRAW_FILL_ELLIPSE;
    const bool stroke = line || command.kind == CRIMSON_DRAW_RECT ||
        command.kind == CRIMSON_DRAW_ROUNDED_RECT || command.kind == CRIMSON_DRAW_ELLIPSE;
    const bool rounded = command.kind == CRIMSON_DRAW_ROUNDED_RECT || command.kind == CRIMSON_DRAW_FILL_ROUNDED_RECT;
    const float radius = rounded ? (std::min)(command.radius, .5f * (std::min)(
        command.right - command.left, command.bottom - command.top)) : 0.f;
    Quad(command.left, command.top, command.right, command.bottom, command.color,
         line ? 2.f : ellipse ? 1.f : 0.f,
         stroke ? (command.stroke_width > 0 ? command.stroke_width : 1.f) : 0.f, radius);
    return true;
}

bool GpuDrawBatch::AddImage(const CrimsonDrawCommand& command) {
    const unsigned width = command.pixel_width, height = command.pixel_height;
    if (!command.pixels || uint64_t(width) * 4 > command.stride ||
        uint64_t(command.stride) * height > command.byte_count) return false;
    Region region{};
    allocatingImage_ = true;
    const bool allocated = Allocate(width, height, region);
    allocatingImage_ = false;
    if (!allocated) return false;
    for (unsigned y = 0; y < height; ++y)
        std::memcpy(atlas_.data() + size_t(region.y + y) * kAtlasPitch + region.x * 4,
                    command.pixels + size_t(y) * command.stride, size_t(width) * 4);
    const auto tint = command.tint.a ? command.tint : CrimsonColorRGBA{255, 255, 255, 255};
    Quad(command.left, command.top, command.right, command.bottom, tint, 3, 0, 0, &region);
    if (command.source_right > command.source_left && command.source_bottom > command.source_top) {
        auto& uv = instances_.back().texture;
        // 源坐标先钳制到像素范围再换算 UV：越界源矩形不能采样到图集相邻区域的内容。
        // Clamp the source coordinates into the pixel range before converting to UVs, so an out-of-range source
        // cannot sample neighbouring atlas regions.
        const float srcLeft = std::clamp(command.source_left, 0.0f, float(width));
        const float srcTop = std::clamp(command.source_top, 0.0f, float(height));
        const float srcRight = std::clamp(command.source_right, 0.0f, float(width));
        const float srcBottom = std::clamp(command.source_bottom, 0.0f, float(height));
        uv[0] = (region.x + srcLeft) / AtlasWidth;
        uv[1] = (region.y + srcTop) / AtlasHeight;
        uv[2] = (region.x + srcRight) / AtlasWidth;
        uv[3] = (region.y + srcBottom) / AtlasHeight;
    }
    return true;
}

bool GpuDrawBatch::AddResidentImage(const CrimsonDrawCommand& command) {
    if (!command.image_id) return false;
    // 身份即不可变像素：命令不携带 revision，命中登记表就直接使用，不会为 revision 变化重新取像素。
    // 像素变化必须重建位图（单调计数器会分配新标识）。直通 AddUiBitmap 路径按 revision 去重，但树内没有
    // 任何代码在创建后修改 revision_，两条路径今天一致；如果以后加入原地更新像素并递增 revision_，命令
    // 需要尾部追加 revision 字段（ABI 追加），这里必须比较它，否则公共路径会画出旧像素而私有路径画新像素。
    // Identity means immutable pixels: the command carries no revision, so a registry hit is used as-is and
    // never re-fetches for a revision change. Changed pixels require recreating the bitmap, which mints a
    // fresh id from the monotonic counter. The direct AddUiBitmap path dedupes on revision, but nothing in
    // the tree bumps revision_ after creation, so both paths agree today; if in-place pixel updates that
    // bump revision_ are ever added, the command needs a revision field (ABI tail append) and this site must
    // compare it, or the public path will draw stale pixels while the private path draws fresh ones.
    const auto found = images_.find(command.image_id);
    if (found == images_.end()) {
        // 首次使用：向提供者要像素并登记一次；提供者缺失或标识未知都让整批失败，而不是画个空框。
        // First use: fetch the pixels and register once; a missing provider or an unknown identity fails the
        // whole batch instead of drawing an empty box.
        if (!imageProvider_) return false;
        const std::uint8_t* pixels = nullptr;
        unsigned width = 0, height = 0, stride = 0;
        std::uint64_t revision = 0;
        if (!imageProvider_(imageContext_, command.image_id, &pixels, &width, &height, &stride, &revision))
            return false;
        // 登记失败（图集满）只跳过这一条命令：重排已挂起到帧边界，整批继续，既不拒掉整批也不中帧清空图集。
        // A registration failure (atlas full) skips just this command: the repack is deferred to the frame
        // boundary and the batch continues, neither refusing the batch nor clearing the atlas mid-frame.
        if (!AddUiBitmap(command.image_id, pixels, width, height, stride, revision)) return true;
    }
    // 源矩形为空表示整张图像；图集块尺寸来自登记结果，因此不需要再问一次。
    // An empty source box means the whole image, and the atlas block's size comes from the registration, so
    // nothing is asked twice.
    const auto registered = images_.find(command.image_id);
    if (registered == images_.end()) return false;
    Rect source{command.source_left, command.source_top, command.source_right, command.source_bottom};
    if (!(source.right > source.left) || !(source.bottom > source.top))
        source = {0.0f, 0.0f, float(registered->second.region.width), float(registered->second.region.height)};
    // 不透明度乘进 tint 的 alpha，tint.a 为零表示不着色 —— 与直通目标那条路径的口径逐字一致，
    // 因此同一条命令走批次与走 Surface 得到同一个实例颜色。
    // Opacity multiplies into the tint's alpha and a zero tint.a means no tint — the same rule as the direct-target
    // path, so one command produces the same instance colour through the batch and through the Surface.
    const auto channel = [](std::uint8_t value) { return value / 255.0f; };
    const bool tinted = command.tint.a != 0;
    const float opacity = std::clamp(command.image_opacity, 0.0f, 1.0f);
    const float alpha = (tinted ? channel(command.tint.a) : 1.0f) * opacity;
    const auto pack = [](float value) {
        return static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
    };
    const CrimsonColorRGBA tint{pack(tinted ? channel(command.tint.r) : 1.0f),
                                pack(tinted ? channel(command.tint.g) : 1.0f),
                                pack(tinted ? channel(command.tint.b) : 1.0f), pack(alpha)};
    const Rect clip{};
    return UiQuad(command.image_id, command.left, command.top, command.right, command.bottom, source, tint, clip);
}

bool GpuDrawBatch::Mesh(const CrimsonDrawMeshVertex* vertices, std::uint32_t vertexCount,
                        const std::uint32_t* indices, std::uint32_t indexCount, const std::uint8_t* pixels,
                        unsigned pixelWidth, unsigned pixelHeight, unsigned stride, const Rect* clip) {
    Region region{};
    allocatingImage_ = true;
    const bool allocated = Allocate(pixelWidth, pixelHeight, region);
    allocatingImage_ = false;
    if (!allocated) return false;
    for (unsigned y = 0; y < pixelHeight; ++y)
        std::memcpy(atlas_.data() + size_t(region.y + y) * kAtlasPitch + region.x * 4,
                    pixels + size_t(y) * stride, size_t(pixelWidth) * 4);
    for (unsigned i = 0; i < indexCount; i += 3) {
        const auto& a = vertices[indices[i]];
        const auto& b = vertices[indices[i + 1]];
        const auto& c = vertices[indices[i + 2]];
        const Point p0{a.x, a.y}, p1{b.x, b.y}, p2{c.x, c.y};
        const size_t first = instances_.size();
        if (!Triangle(p0, p1, p2, a.color, clip)) return false;
        if (instances_.size() == first) continue;
        auto& instance = instances_.back();
        instance.params[0] = 8.f;
        instance.color1[0] = b.color.r / 255.f; instance.color1[1] = b.color.g / 255.f;
        instance.color1[2] = b.color.b / 255.f; instance.color1[3] = b.color.a / 255.f;
        instance.color2[0] = c.color.r / 255.f; instance.color2[1] = c.color.g / 255.f;
        instance.color2[2] = c.color.b / 255.f; instance.color2[3] = c.color.a / 255.f;
        const auto uv = [&](float u, float v, float* out) {
            out[0] = (float(region.x) + 0.5f + u * float(region.width - 1)) / float(AtlasWidth);
            out[1] = (float(region.y) + 0.5f + v * float(region.height - 1)) / float(AtlasHeight);
        };
        uv(a.u, a.v, instance.meshUv0); uv(b.u, b.v, instance.meshUv1); uv(c.u, c.v, instance.meshUv2);
    }
    return true;
}

bool GpuDrawBatch::AddMesh(const CrimsonDrawCommand& command) {
    // 实例批次路线不传显式裁剪矩形：批次自身的裁剪、变换与不透明度状态由 Append 在发射后统一烘进
    // 实例（ApplyState/ApplyClipState），与改动前逐三角形 Triangle(nullptr) 的记录完全一致。
    // The instance-batch route passes no explicit clip rectangle: the batch's own clip, transform and opacity
    // state is baked into the instances by Append after emission (ApplyState/ApplyClipState), recording exactly
    // what the per-triangle Triangle(nullptr) calls recorded before.
    return Mesh(command.mesh_vertices, command.mesh_vertex_count, command.mesh_indices, command.mesh_index_count,
                command.pixels, command.pixel_width, command.pixel_height, command.stride, nullptr);
}

// 渐变命令复用既有 Gradient 发射器：包围框取命令边界，色标与轴向取追加字段。
// Gradient commands reuse the existing Gradient emitter, taking bounds from the command and the second stop and
// axis from the appended fields.
bool GpuDrawBatch::AddGradient(const CrimsonDrawCommand& command) {
    const auto* paint = command.paint;
    const bool configured = paint && CRIMSON_PAINT_HAS(paint, gradient_repeat_offset);
    if (configured && (paint->gradient_mode < CRIMSON_GRADIENT_AXIS ||
        paint->gradient_mode > CRIMSON_GRADIENT_CONIC ||
        paint->gradient_tiling < CRIMSON_GRADIENT_CLAMP || paint->gradient_tiling > CRIMSON_GRADIENT_MIRROR ||
        !std::isfinite(paint->gradient_angle) || !std::isfinite(paint->gradient_repeat_scale) ||
        !std::isfinite(paint->gradient_repeat_offset) || paint->gradient_repeat_scale < 0.0f)) return false;

    const auto start = instances_.size();
    if (!Gradient(command.left, command.top, command.right, command.bottom,
                  command.color, command.color_secondary, command.gradient_vertical != 0.f)) return false;
    if (!configured || instances_.size() == start) return true;

    auto& parameters = instances_.back().uvBasis;
    parameters[0] = float(paint->gradient_mode);
    parameters[1] = std::remainder(paint->gradient_angle, 6.283185307f);
    if (paint->gradient_tiling != CRIMSON_GRADIENT_CLAMP) {
        const float scale = paint->gradient_repeat_scale > 0 ? paint->gradient_repeat_scale : 1.f;
        parameters[2] = paint->gradient_tiling == CRIMSON_GRADIENT_MIRROR ? -scale : scale;
    }
    parameters[3] = paint->gradient_repeat_offset;
    return true;
}

// 路径命令：校验已在 Valid 完成，这里只把 ABI 点集搬进本地数组后走与宿主相同的展开发射。
// Path commands are validated by Valid already; this only moves the ABI point set into a local array and takes the
// same expansion the host drawing target uses.
bool GpuDrawBatch::AddPath(const CrimsonDrawCommand& command) {
    auto& points = commandPathPoints_;
    const unsigned count = command.path_point_count;
    points.clear();
    points.reserve(count);
    for (unsigned i = 0; i < count; ++i) {
        points.push_back({command.path_points[i].x, command.path_points[i].y});
    }
    // 在设备空间过滤完全落在裁剪框外的三角形，避免屏外路线消耗实例空间。
    // Skip triangles outside the device-space clip so off-screen paths do not consume instance space.
    const Rect* clip = clipStates_.empty() ? nullptr : &clipStates_.back().bounds;
    if (command.kind == CRIMSON_DRAW_PATH_STROKE)
        return StrokePath(points.data(), count, command.color, command.stroke_width, false, clip);
    return FillPath(points.data(), count, command.color, clip);
}

bool GpuDrawBatch::Triangle(const Point& p0, const Point& p1, const Point& p2, CrimsonColorRGBA color,
                           const Rect* clip) {
    if (!std::isfinite(p0.x) || !std::isfinite(p0.y) || !std::isfinite(p1.x) || !std::isfinite(p1.y) ||
        !std::isfinite(p2.x) || !std::isfinite(p2.y)) return acceptedAll_ = false;
    // 零面积三角形覆盖不到像素：跳过而不占实例预算，退化的三角化结果因此免费。
    // A zero-area triangle cannot cover a pixel, so it is skipped without spending an instance; degenerate
    // triangulation output is therefore free.
    if (std::fabs((p1.x - p0.x) * (p2.y - p0.y) - (p1.y - p0.y) * (p2.x - p0.x)) <= kCrossEpsilon) return true;
    if (instances_.size() >= MaxInstances) return acceptedAll_ = false;
    const std::size_t first = instances_.size();
    Instance instance{{p0.x, p0.y, p1.x, p1.y},
        {color.r / 255.f, color.g / 255.f, color.b / 255.f, color.a / 255.f},
        {7.f, p2.x, p2.y, 0.f}, {}, {}};
    if (clip) {
        instance.clip[0] = clip->left;
        instance.clip[1] = clip->top;
        instance.clip[2] = clip->right;
        instance.clip[3] = clip->bottom;
    }
    // 混合模式随实例携带，落在参数块唯一空闲的第四个 float 上，实例布局不变。
    // The blend mode rides with the instance in the parameter block's only unused fourth float, so the layout
    // does not change.
    instance.params[3] = float(static_cast<std::uint32_t>(blend_));
    // 抗锯齿标记放在 gradientEnabled 的最高位，bit 0 的渐变语义不受影响。
    // The antialias flag rides in the top bit of gradientEnabled; bit 0's gradient meaning is unaffected.
    instance.gradientEnabled = aliased_ ? 0x80000000u : 0u;
    instances_.push_back(instance);
    ApplyClipState(first);
    return true;
}

bool GpuDrawBatch::FillPath(const Point* points, unsigned count, CrimsonColorRGBA color, const Rect* clip) {
    return TessellatePath(points, count, color, 0.f, true, clip);
}

bool GpuDrawBatch::StrokePath(const Point* points, unsigned count, CrimsonColorRGBA color, float stroke,
                             bool closed, const Rect* clip) {
    if (!std::isfinite(stroke) || stroke < 0.f) return acceptedAll_ = false;
    return TessellatePath(points, count, color, stroke > 0.f ? stroke : 1.f, closed, clip);
}

bool GpuDrawBatch::TessellatePath(const Point* points, unsigned count, CrimsonColorRGBA color,
                                 float stroke, bool closed, const Rect* clip) {
    if (!points || count < (stroke > 0.f ? 2u : 3u) ||
        count > (stroke > 0.f ? CRIMSON_DRAW_MAX_STROKE_POINTS : MaxPathPoints)) return acceptedAll_ = false;
    // 描边宽度同样有上限（见 kMaxStrokeWidth）：直通 StrokePath 调用不经过 Valid，这里再把一道。
    // The stroke width is capped here too (see kMaxStrokeWidth): direct StrokePath calls bypass Valid, so this
    // site guards them as well.
    if (stroke > kMaxStrokeWidth) return acceptedAll_ = false;
    tessPoints_.clear();
    tessPoints_.reserve(count);
    for (unsigned i = 0; i < count; ++i) {
        // 先应用变换，再按设备像素细分；描边宽度和抗锯齿带沿用设备像素语义。
        // Apply the transform before tessellating so stroke width and coverage stay in device pixels.
        const Point p = transform_.Apply(points[i].x, points[i].y);
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || std::fabs(p.x) > TESS_MAX_VALID_INPUT_VALUE ||
            std::fabs(p.y) > TESS_MAX_VALID_INPUT_VALUE) return acceptedAll_ = false;
        if (tessPoints_.empty() || p.x != tessPoints_.back().x || p.y != tessPoints_.back().y) tessPoints_.push_back(p);
    }
    if (closed && tessPoints_.size() > 1 && tessPoints_.front().x == tessPoints_.back().x &&
        tessPoints_.front().y == tessPoints_.back().y) tessPoints_.pop_back();
    if (stroke == 0.f && tessPoints_.size() < 3) return true;
    const float radius = stroke * 0.5f;
    const bool useCache = stroke > 0.f && tessPoints_.size() >= 64;
    const Point anchor = useCache ? tessPoints_.front() : Point{};
    if (useCache) {
        // 局部几何使屏幕平移复用细分；原点在发射时重新加回。
        // Local geometry survives screen pans, and emission restores the current origin.
        for (Point& p : tessPoints_) {
            p.x -= anchor.x;
            p.y -= anchor.y;
        }
    }
    const std::size_t first = instances_.size();
    const auto emit = [&](Point a, Point b, Point c, float ca, float cb, float cc) {
        const float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
        if (std::fabs(area) <= kCrossEpsilon) return true;
        a.x += anchor.x; a.y += anchor.y;
        b.x += anchor.x; b.y += anchor.y;
        c.x += anchor.x; c.y += anchor.y;
        const float left = (std::min)({a.x, b.x, c.x}), right = (std::max)({a.x, b.x, c.x});
        const float top = (std::min)({a.y, b.y, c.y}), bottom = (std::max)({a.y, b.y, c.y});
        if (clip && (right <= clip->left || bottom <= clip->top || left >= clip->right || top >= clip->bottom)) return true;
        if (instances_.size() >= MaxInstances) return false;
        Instance instance{{a.x, a.y, b.x, b.y},
            {color.r / 255.f, color.g / 255.f, color.b / 255.f, color.a / 255.f},
            {11.f, c.x, c.y, float(static_cast<std::uint32_t>(blend_))}, {ca, cb, cc, 0.f}, {}};
        instance.gradientEnabled = aliased_ ? 0x80000000u : 0u;
        if (clip) {
            instance.clip[0] = clip->left;
            instance.clip[1] = clip->top;
            instance.clip[2] = clip->right;
            instance.clip[3] = clip->bottom;
        }
        instances_.push_back(instance);
        return true;
    };
    const float fringe = aliased_ ? 0.f : (stroke > 0.f ? (std::min)(0.5f, radius * 0.75f) : 0.5f);
    const float peak = !aliased_ && stroke > 0.f ? (std::min)(1.f, 0.5f + fringe) : 1.f;
    const auto tessellate = [&](const auto& output) {
        if (stroke == 0.f) {
            bool handled = false;
            if (!path_tessellation::ConvexFill(tessPoints_, fringe, output, handled)) return false;
            if (handled) return true;
        }
        auto tess = path_tessellation::NewTess();
        if (!tess) return false;
        if (stroke > 0.f) {
            path_tessellation::SimplifyStroke(tessPoints_, (std::min)(0.125f, radius * 0.25f));
            // 细分辅助函数现在返回 bool：任何一处加轮廓失败都让整次细分失败，由外层回滚。
            // The tessellation helpers now return bool: any contour-add failure fails the whole tessellation and
            // the outer layer rolls back.
            if (!path_tessellation::Stroke(tess.get(), std::span<const Point>(tessPoints_), radius, closed)) return false;
        } else {
            if (!path_tessellation::Add(tess.get(), tessPoints_.data(), static_cast<int>(tessPoints_.size()))) return false;
        }
        return path_tessellation::Finish<Point>(tess.get(), fringe, peak, output);
    };
    const auto replay = [&](const CachedStroke& path) {
        for (const auto& tri : path.triangles) {
            if (!emit(tri.a, tri.b, tri.c, tri.ca, tri.cb, tri.cc)) return false;
        }
        return true;
    };
    const bool success = [&] {
        if (!useCache) return tessellate(emit);
        thread_local StrokeCache cache;
        const auto sameLocalPoint = [this](const Point& a, const Point& b) {
            const float tolerance = aliased_ ? 0.f : 1.f / 256.f;
            return std::fabs(a.x - b.x) <= tolerance && std::fabs(a.y - b.y) <= tolerance;
        };
        for (const auto& path : cache.paths) {
            if (path.stroke == stroke && path.closed == closed && path.aliased == aliased_ &&
                std::equal(tessPoints_.begin(), tessPoints_.end(), path.points.begin(), path.points.end(), sameLocalPoint))
                return replay(path);
        }
        constexpr std::size_t maxCachedTriangles = 32'768;
        auto& path = cache.paths[cache.replace++ % cache.paths.size()];
        path.points = tessPoints_;
        path.triangles.clear();
        path.stroke = 0.f;
        const auto output = [&](const Point& a, const Point& b, const Point& c, float ca, float cb, float cc) {
            if (path.triangles.size() < maxCachedTriangles) path.triangles.push_back({a, b, c, ca, cb, cc});
            return emit(a, b, c, ca, cb, cc);
        };
        if (!tessellate(output)) return false;
        if (path.triangles.size() < maxCachedTriangles) {
            path.stroke = stroke;
            path.closed = closed;
            path.aliased = aliased_;
        }
        return true;
    }();
    if (!success) {
        instances_.resize(first);
        return acceptedAll_ = false;
    }
    ApplyClipState(first);
    return true;
}
void GpuDrawBatch::PutGlyph(const Region& region, const GlyphMask& mask) {
    glyphRevision_ = NextAtlasRevision();
    for (unsigned y = 0; y < mask.height; ++y) {
        auto* row = atlas_.data() + size_t(region.y + y) * kAtlasPitch + region.x * 4;
        for (unsigned x = 0; x < mask.width; ++x) {
            const auto alpha = mask.coverage[size_t(y) * mask.width + x];
            std::memset(row + x * 4, alpha, 4);
        }
    }
}

bool GpuDrawBatch::DecorateGlyphMask(GlyphMask& mask, float scale, unsigned variant) {
    // 阴影核的采样间距是 1 个逻辑像素（CSS text-shadow 第三个长度），按设备像素缩放即 scale；
    // 留边取 ceil(scale)+1，多出的 1px 承接双线性采样。描边膨胀半径取自 variant 位 8..15（设备像素）——
    // 输入已按目标分辨率栅格化，UI 缩放不再放大描边半径；编码 0 是旧口径固定 1px，留边相应为半径+1，
    // 与旧 Direct2D 路径的 2px 一致。
    // The shadow kernel's sampling distance is one logical pixel (the third text-shadow length), which is scale
    // device pixels; the margin is ceil(scale)+1, the extra pixel accommodating bilinear sampling. The stroke
    // dilation radius comes from variant bits 8..15 in device pixels — the input is already rasterized at target
    // resolution, so UI scaling does not enlarge it again; an encoded 0 is the legacy fixed 1px, and the margin
    // is radius+1, matching the old Direct2D path's 2px.
    const unsigned kernel = variant & kGlyphKernelMask;
    const unsigned radius = kernel == kGlyphStrokeDilate
        ? std::max(1u, (variant >> kGlyphStrokeRadiusShift) & kGlyphKernelMask)
        : 0u;
    const unsigned pad = kernel == kGlyphShadowBlur
        ? static_cast<unsigned>(std::ceil(scale)) + 1u
        : radius + 1u;
    const unsigned width = mask.width + 2 * pad;
    const unsigned height = mask.height + 2 * pad;
    std::vector<std::uint8_t> padded(static_cast<size_t>(width) * height, 0);
    for (unsigned y = 0; y < mask.height; ++y)
        std::memcpy(padded.data() + static_cast<size_t>(y + pad) * width + pad,
                    mask.coverage.data() + static_cast<size_t>(y) * mask.width, mask.width);
    std::vector<std::uint8_t> filtered;
    // [GameDXIL] font.dxil.txt:1570-1632 九点 [1,2,1]x[1,2,1]/16 阴影核；font.dxil.txt:747-825 九邻域最大覆盖率描边核。
    // [GameDXIL] font.dxil.txt:1570-1632 nine-tap [1,2,1]x[1,2,1]/16 shadow kernel; font.dxil.txt:747-825
    // nine-neighbour max-coverage stroke kernel.
    const bool ok = (variant & kGlyphKernelMask) == kGlyphShadowBlur
        ? cmm::ui::FilterGameTextShadowCoverage(padded, width, height, scale, scale, filtered)
        : cmm::ui::DilateGameTextStrokeCoverage(padded, width, height, filtered, radius);
    if (!ok) return false;
    mask.width = width;
    mask.height = height;
    mask.left -= static_cast<int>(pad);
    mask.top -= static_cast<int>(pad);
    mask.coverage = std::move(filtered);
    return true;
}

bool GpuDrawBatch::GlyphFor(NativeFont* face, std::uint32_t index, float size, float scale,
                            unsigned variant, const CachedGlyph*& out, bool& hardFallback) {
    out = nullptr;
    hardFallback = false;
    const std::uint32_t size64 = static_cast<std::uint32_t>(std::lround(size * 64.f));
    // 键携带 scale 的位模式：阴影留边与滤波按 scale 换算，相同栅格化尺寸、不同 scale 不能共用缓存条目。
    // The key carries scale's bit pattern: shadow margins and filtering scale with it, so the same rasterized
    // size at different scales must not share a cache entry.
    const GlyphKey key{face->CacheId(), size64, index, variant, std::bit_cast<std::uint32_t>(scale)};
    if (const auto found = glyphs_.find(key); found != glyphs_.end()) {
        out = &found->second;
        hardFallback = found->second.hardFallback;
        return true;
    }
    // 加粗标记取自 variant 位 31：它只影响栅格化本身（合成加粗不改变 advance），与装饰核正交，
    // 因此阴影/描边变体也携带同一标记，装饰出的轮廓与正文一致。
    // The bold flag comes from variant bit 31: it only affects rasterization itself (synthetic bold leaves
    // advances unchanged), so it is orthogonal to the decoration kernels and every shadow/stroke variant carries
    // the same flag, keeping the decorated outline consistent with the body.
    const bool bold = (variant & kGlyphBoldFlag) != 0;
    GlyphMask mask;
    // 单个字形栅格化/分配失败只跳过该字形（返回 true 且 out 为 nullptr，调用方按空字形跳过），
    // 不再 return false 中止整段文本：失败会经 Append 传播成 acceptedAll_=false 丢弃整帧，
    // 是闪烁与文字缺失（包括靠后绘制的 ON/OFF 开关标签）的主因。图集分配失败允许下一帧
    // Begin() 清理后重试，因此不做失败负缓存。
    // A single glyph's rasterize/allocate failure skips just that glyph (return true with out == nullptr; the
    // caller skips it like an empty glyph) instead of returning false and aborting the whole string: the
    // failure propagated through Append to acceptedAll_=false and discarded the entire frame — a major cause
    // of flicker and missing text (including ON/OFF toggle labels drawn late in the frame). An atlas
    // allocation failure may succeed after Begin() cleans up next frame, so failures are not negative-cached.
    if (!face->Rasterize(index, size, mask, bold)) return true;
    if (!mask.width || !mask.height) return true;
    bool decorated = false;
    bool fellBack = false;
    if ((variant & kGlyphKernelMask) != kGlyphPlain) {
        GlyphMask filtered = mask;
        if (DecorateGlyphMask(filtered, scale, variant)) {
            mask = std::move(filtered);
            decorated = true;
        } else {
            // 装饰核失败：mask 仍是原生覆盖率，回退后由调用方按硬偏移阴影/四向描边绘制。
            // Kernel failed: mask is still the native coverage; the caller draws a hard-offset shadow or
            // four-way stroke copy instead.
            fellBack = true;
        }
    }
    Region region{};
    if (!Allocate(mask.width, mask.height, region)) {
        // 加边变体放不进图集时回退原生字形；原生字形都放不下则跳过该字形（见上方注释），
        // 与空字形同一口径返回 true 且 out 为 nullptr。
        // Fall back to the native glyph when the padded variant does not fit the atlas; skip the glyph (see the
        // comment above) when even the native glyph does not fit — same true/out==nullptr convention as an
        // empty glyph.
        if (!decorated) return true;
        mask = GlyphMask{};
        if (!face->Rasterize(index, size, mask, bold)) return true;
        if (!mask.width || !mask.height) return true;
        if (!Allocate(mask.width, mask.height, region)) return true;
        fellBack = true;
    }
    hardFallback = fellBack;
    PutGlyph(region, mask);
    out = &glyphs_.emplace(key, CachedGlyph{region, mask.left, mask.top, hardFallback}).first->second;
    return true;
}

bool GpuDrawBatch::AddLayoutShadow(const TextLayout& layout, const FontStack* faces, float originX, float originY,
                                   float scale, float size, unsigned boldFlag, CrimsonColorRGBA tint,
                                   const CrimsonDrawCommand& clipCommand) {
    // 阴影按整行合成：一行内所有字形的原生覆盖率先按 source-over 累加进同一张位图（与迁移前
    // D2D 整段 DrawTextLayout 画进同一张 WIC 位图的口径一致），再对整行只跑一次九点模糊核、
    // 只发射一个四边形。这样相邻字形模糊阴影的重叠区在覆盖率域相加（线性模糊对和保持线性）
    // 后统一合成一次，alpha 为 min(1, a1+a2)；d620203 的逐字形四边形按 source-over 逐个叠加，
    // 重叠区 alpha 变成 a1+a2-a1*a2，相对旧口径偏差 a1*a2*(背景-阴影色)，在字缝处形成肉眼可见的
    // 亮带（亮背景上相邻 CJK 字形实测约 +36/255），阴影看起来被拆成一个个字的光晕。
    // The shadow is composed per line: every glyph's native coverage of the line is accumulated
    // source-over into one bitmap (same convention as the pre-migration D2D whole-string
    // DrawTextLayout into one WIC bitmap), then the nine-tap blur runs once for the whole line and
    // a single quad is emitted. Overlaps of adjacent glyphs' blurred shadows are therefore summed
    // in the coverage domain (the linear blur preserves the sum) and composited once, giving
    // alpha min(1, a1+a2); the per-glyph source-over stacking of d620203 yields a1+a2-a1*a2 in
    // overlaps, deviating from the old result by a1*a2*(background-shadow) per pixel — a visible
    // bright seam between characters (about +36/255 for adjacent CJK glyphs on a bright background)
    // that makes the shadow look split into per-character haloes.
    // [GameCSS] cdcommon_font.css:10 .font-text-main 的 text-shadow 为 2px 2px 1px #181818。
    // [GameCSS] cdcommon_font.css:10 .font-text-main specifies text-shadow: 2px 2px 1px #181818.
    // 在行内坐标合成遮罩，保留行原点与偏移的小数部分，绘制时由图集线性采样处理。
    // Compose the mask in line coordinates. Linear atlas sampling preserves the fractional line origin and offset.
    const float offset = 2.0f * scale;
    const unsigned pad = static_cast<unsigned>(std::ceil(scale)) + 1u;
    const std::uint32_t size64 = static_cast<std::uint32_t>(std::lround(size * 64.f));
    std::uint32_t scaleBits = 0;
    static_assert(sizeof(scaleBits) == sizeof(scale));
    std::memcpy(&scaleBits, &scale, sizeof(scaleBits));
    // 放置结果写入成员暂存，容量跨帧保留（结构与暂存含义见头文件）
    // Placed results go to member scratch, capacity retained across frames (struct and scratch semantics in the header)
    auto& placed = shadowPlacedScratch_;
    // 该行回退 d620203 的逐字形阴影发射（行位图装不进图集、超过像素上限或滤波失败时）。
    // Per-glyph fallback for one line (line bitmap does not fit the atlas, exceeds the pixel cap,
    // or filtering fails) — the d620203 behavior, so no text is lost.
    const auto emitGlyphFallback = [&](const LayoutLine& line, float lineX, float baseline) -> bool {
        for (const auto& glyph : line.glyphs) {
            // 字形级水平裁剪前置到 GlyphFor 之前：按笔位置加保守边距拒绝水平方向不可见的字形，
            // 避免其进入缓存查询与图集分配；垂直方向由调用方的行级裁剪覆盖。
            // Glyph-level horizontal cull moved ahead of GlyphFor: reject glyphs outside the clip
            // horizontally by pen position plus a conservative margin, so they never enter the cache
            // lookup or atlas allocation; vertical coverage comes from the caller's line-level cull.
            const float penX = lineX + glyph.x * scale;
            const float glyphMargin = size * 2.0f + 4.0f;
            if (penX + glyph.advance * scale + glyphMargin < clipCommand.left ||
                penX - glyphMargin > clipCommand.right) continue;
            NativeFont* face = faces->Font(glyph.font);
            if (!face) continue;
            const CachedGlyph* cached = nullptr;
            bool hardFallback = false;
            if (!GlyphFor(face, glyph.index, size, scale, kGlyphShadowBlur | boldFlag, cached, hardFallback)) return false;
            if (!cached) continue;
            const auto& region = cached->region;
            const float glyphX = lineX + glyph.x * scale + float(cached->left);
            const float glyphY = baseline + glyph.y - float(cached->top);
            if (glyphX >= clipCommand.right || glyphY >= clipCommand.bottom ||
                glyphX + float(region.width) <= clipCommand.left || glyphY + float(region.height) <= clipCommand.top) continue;
            if (instances_.size() >= MaxInstances) return false;
            Quad(glyphX, glyphY, glyphX + float(region.width), glyphY + float(region.height),
                 tint, 4, 0, 0, &region, &clipCommand);
        }
        return true;
    };
    for (const auto& line : layout.Lines()) {
        // 行级裁剪前置：整行包围盒与裁剪框不相交时跳过整行，不可见行不再触发字形查询、
        // 行位图合成、九点模糊与图集分配（长文本滚动时这是逐帧卡顿与图集耗尽的根因）。
        // Line-level cull moved ahead of glyph processing: lines whose bounds miss the clip rect are skipped,
        // so invisible lines cause no glyph lookups, line-bitmap composition, nine-tap blur or atlas
        // allocation (with long scrolled text this was the root cause of per-frame stalls and atlas
        // exhaustion).
        const float cullMargin = size + static_cast<float>(pad) + 4.0f;
        const float lineTop = originY + line.top * scale + offset;
        const float lineBottom = originY + (line.top + line.height) * scale + offset;
        const float lineLeft = originX + line.x * scale + offset;
        if (lineBottom + cullMargin < clipCommand.top || lineTop - cullMargin > clipCommand.bottom ||
            lineLeft + line.width * scale + cullMargin < clipCommand.left || lineLeft - cullMargin > clipCommand.right) continue;
        placed.clear();
        const float lineX = originX + line.x * scale + offset;
        const float baseline = originY + (line.top + line.baseline) * scale + offset;
        int minX = 0, minY = 0, maxX = 0, maxY = 0;
        bool any = false;
        for (const auto& glyph : line.glyphs) {
            NativeFont* face = faces->Font(glyph.font);
            if (!face) continue;
            const CachedGlyph* cached = nullptr;
            bool hardFallback = false;
            if (!GlyphFor(face, glyph.index, size, scale, kGlyphPlain | boldFlag, cached, hardFallback)) return false;
            if (!cached) continue;
            const float x = glyph.x * scale;
            const float y = glyph.y;
            const int gx = static_cast<int>(std::floor(x)) + cached->left;
            const int gy = static_cast<int>(std::floor(y)) - cached->top;
            const float fx = x - std::floor(x), fy = y - std::floor(y);
            const int right = gx + static_cast<int>(cached->region.width) + (fx > 0);
            const int bottom = gy + static_cast<int>(cached->region.height) + (fy > 0);
            if (!any) { minX = gx; minY = gy; maxX = right; maxY = bottom; any = true; }
            else {
                minX = (std::min)(minX, gx);
                minY = (std::min)(minY, gy);
                maxX = (std::max)(maxX, right);
                maxY = (std::max)(maxY, bottom);
            }
            placed.push_back({cached, face->CacheId(), glyph.index, gx, gy, fx, fy});
        }
        if (!any) continue;
        const int left = minX - static_cast<int>(pad);
        const int top = minY - static_cast<int>(pad);
        const unsigned width = static_cast<unsigned>(maxX + static_cast<int>(pad) - left);
        const unsigned height = static_cast<unsigned>(maxY + static_cast<int>(pad) - top);
        if (width > AtlasWidth - 2 || height > AtlasHeight - 2 ||
            static_cast<std::size_t>(width) * height > kShadowLineMaxPixels) {
            if (!emitGlyphFallback(line, lineX, baseline)) return false;
            continue;
        }
        // 仅缓存行内字形位置，滚动或移动整行时复用同一张遮罩。
        // Hash only line-local glyph positions so scrolling or translating the line reuses the same mask.
        std::uint64_t contentHash = 14695981039346656037ull;
        const auto mixWord = [&contentHash](std::uint64_t value) {
            for (unsigned i = 0; i < 8; ++i) {
                contentHash ^= (value >> (i * 8)) & 0xFFu;
                contentHash *= 1099511628211ull;
            }
        };
        for (const auto& p : placed) {
            mixWord(p.faceId);
            mixWord(p.index);
            mixWord(static_cast<std::uint64_t>(static_cast<std::int64_t>(p.x - left)));
            mixWord(static_cast<std::uint64_t>(static_cast<std::int64_t>(p.y - top)));
            mixWord(std::bit_cast<std::uint32_t>(p.fx));
            mixWord(std::bit_cast<std::uint32_t>(p.fy));
            mixWord(p.cached->region.width);
            mixWord(p.cached->region.height);
        }
        const ShadowLineKey key{contentHash, size64, scaleBits, boldFlag, width, height};
        const std::uint64_t clock = ++shadowLineClock_;
        Region region{};
        const auto found = shadowLines_.find(key);
        if (found != shadowLines_.end()) {
            found->second.used = clock;
            region = found->second.region;
        } else {
            // 合成行覆盖率：从原生字形的图集副本读回覆盖率，按 source-over 累加（字形的
            // 抗锯齿边缘重叠时与旧 D2D 位图逐字绘制的混合一致；不重叠时即简单相加）。
            // Compose the line coverage: read the native glyph coverage back from its atlas copy and
            // accumulate source-over (identical to the old D2D bitmap's per-glyph drawing where AA
            // fringes overlap; a plain sum where they do not).
            // 合成暂存：assign 仅在容量不足时分配，容量跨帧保留
            // Composition scratch: assign only allocates when capacity is insufficient; capacity retained across frames
            auto& accum = shadowAccumScratch_;
            accum.assign(static_cast<std::size_t>(width) * height, 0.0f);
            for (const auto& p : placed) {
                const Region& glyphRegion = p.cached->region;
                const int dx = p.x - left, dy = p.y - top;
                // [GameCSS] cdcommon_font.css:10 .font-text-main text-shadow：先插值字形覆盖率，再合成并模糊整行。
                // [GameCSS] cdcommon_font.css:10 .font-text-main text-shadow: interpolate coverage before compositing and blurring the line.
                const auto* glyph = atlas_.data() + static_cast<std::size_t>(glyphRegion.y) * kAtlasPitch + glyphRegion.x * 4;
                const auto sample = [&](unsigned x, unsigned y) {
                    if (x >= glyphRegion.width || y >= glyphRegion.height) return 0.f;
                    return glyph[y * kAtlasPitch + x * 4 + 3] / 255.f;
                };
                for (unsigned y = 0; y < glyphRegion.height + (p.fy > 0); ++y) {
                    float* dstRow = accum.data() + static_cast<std::size_t>(dy + y) * width + dx;
                    float previous = 0.f;
                    for (unsigned x = 0; x < glyphRegion.width + (p.fx > 0); ++x) {
                        const float current = sample(x, y);
                        const float column = p.fy > 0 ? current + (sample(x, y - 1) - current) * p.fy : current;
                        const float src = column + (previous - column) * p.fx;
                        previous = column;
                        float& dst = dstRow[x];
                        dst = src + dst * (1.0f - src);
                    }
                }
            }
            auto& coverage = shadowCoverageScratch_;
            coverage.resize(accum.size());
            for (std::size_t i = 0; i < accum.size(); ++i)
                coverage[i] = static_cast<std::uint8_t>(std::clamp(std::lround(accum[i] * 255.0f), 0L, 255L));
            // 整行只模糊一次：相邻字形阴影的重叠在此相加并统一钳制到 255，与旧整段位图逐像素一致。
            // Blur exactly once for the whole line: overlaps of adjacent glyph shadows sum here and are
            // clamped to 255 together, pixel-for-pixel like the old whole-string bitmap.
            auto& filtered = shadowFilteredScratch_;
            if (!cmm::ui::FilterGameTextShadowCoverage(coverage, width, height, scale, scale, filtered, &shadowFilterScratch_)) {
                if (!emitGlyphFallback(line, lineX, baseline)) return false;
                continue;
            }
            if (!Allocate(width, height, region)) {
                if (!emitGlyphFallback(line, lineX, baseline)) return false;
                continue;
            }
            GlyphMask mask{width, height, 0, 0, std::move(filtered)};
            PutGlyph(region, mask);
            // PutGlyph 只读 mask：把位图缓冲移交还暂存，容量跨帧保留
            // PutGlyph only reads mask: hand the bitmap buffer back to the scratch so capacity is retained
            filtered = std::move(mask.coverage);
            CachedShadowLine entry{region, clock, static_cast<std::size_t>(width) * height * 4};
            while (!shadowLines_.empty() &&
                   (shadowLines_.size() >= kShadowLineMaxEntries || shadowLineBytes_ + entry.bytes > kShadowLineMaxBytes)) {
                const auto oldest = std::min_element(shadowLines_.begin(), shadowLines_.end(),
                    [](const auto& a, const auto& b) { return a.second.used < b.second.used; });
                shadowLineBytes_ -= oldest->second.bytes;
                shadowLines_.erase(oldest);
            }
            shadowLineBytes_ += entry.bytes;
            shadowLines_.emplace(key, entry);
        }
        const float drawX = lineX + float(left), drawY = baseline + float(top);
        if (drawX >= clipCommand.right || drawY >= clipCommand.bottom ||
            drawX + width <= clipCommand.left || drawY + height <= clipCommand.top) continue;
        if (instances_.size() >= MaxInstances) return false;
        Quad(drawX, drawY, drawX + width, drawY + height,
             tint, 4, 0, 0, &region, &clipCommand);
    }
    return true;
}

bool GpuDrawBatch::AddText(const CrimsonDrawCommand& command, bool deviceText) {
    const auto style = ReadDrawTextStyle(command.text_style);
    // 调用方声称的布局与任何已知布局都不一致：拒绝，而不是按旧布局读取其声明边界之外的字段。
    // The caller's declared layout matches no known layout: refuse instead of reading past its declared bound as
    // the legacy layout.
    if (!style.valid) return false;
    std::wstring converted;
    std::wstring_view text;
    if (command.kind == CRIMSON_DRAW_TEXT_UTF8) {
        if (!command.utf8) return false;
        const auto length = strnlen(command.utf8, 65537);
        if (length > 65536) return false;
        if (!length) return true;
        const auto size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, command.utf8,
                                             static_cast<int>(length), nullptr, 0);
        if (!size) return false;
        converted.resize(size);
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, command.utf8,
                                 static_cast<int>(length), converted.data(), size)) return false;
        text = converted;
    } else {
        if (!command.wide) return false;
        const auto length = wcsnlen(command.wide, 16385);
        if (length > 16384) return false;
        text = {command.wide, length};
    }
    if (text.empty()) return true;

    TextStyle layoutStyle{};
    layoutStyle.size = style.fontSize > 0.f ? style.fontSize : 18.f;
    if (!std::isfinite(layoutStyle.size) || layoutStyle.size < 1.f || layoutStyle.size > 512.f) return false;
    if (style.textAlignment == 1) layoutStyle.align = TextAlign::Center;
    if (style.textAlignment == 2) layoutStyle.align = TextAlign::Trailing;
    layoutStyle.paragraph = !command.text_style || style.paragraphAlignment == 1 ? ParagraphAlign::Center
        : style.paragraphAlignment == 2 ? ParagraphAlign::Far : ParagraphAlign::Near;
    layoutStyle.wrap = style.noWrap ? TextWrap::None : TextWrap::Wrap;

    // 字体栈只在系统字体目录已经就绪时才同步构建：目录扫描与字体文件读取必须留在后台任务里，
    // 渲染线程在目录未就绪时走下面的 font_ 回退，而不是阻塞等待后台扫描。
    // The font stack is built synchronously only once the system font catalog is ready: the directory scan and
    // font file reads belong to the background job, and the render thread falls back to font_ below while the
    // catalog is not ready instead of blocking on the background scan.
    if (!fonts_ && !commandFonts_ && SystemFontCatalogReady())
        commandFonts_ = FontStackCache::Instance().Get(I18nManager::Instance().GetActiveLanguage());
    FontStack local;
    const FontStack* fonts = fonts_ ? fonts_ : commandFonts_.get();
    if (style.customFontFamily && *style.customFontFamily) {
        // 族名有长度上限：直接用指针构造 wstring_view 会无界扫描到 NUL，超长或未终止的缓冲会越界读取。
        // The family name has a length cap: constructing a wstring_view straight from the pointer scans
        // unboundedly to NUL, and an over-long or unterminated buffer would read out of bounds.
        const std::size_t familyLength = wcsnlen(style.customFontFamily, 513);
        if (familyLength > 512) return false;
        const std::wstring_view family(style.customFontFamily, familyLength);
        // 打开失败（目录未就绪或字体不存在）时每帧重试：TryOpenInstalledFont 在未就绪时只是一次
        // try_lock 与标志检查，就绪后同名族一旦可打开即可生效。
        // Retry every frame while the open fails (catalog not ready or font missing): TryOpenInstalledFont costs
        // only a try_lock and a flag check while not ready, and the family takes effect as soon as it can open.
        if (commandFontFamily_ != family || !commandCustomFont_) {
            commandFontFamily_ = family;
            // 渲染线程不做阻塞的字体文件读取：目录未就绪时返回空，走栈内回退字体。
            // No blocking font-file reads on the render thread: while the catalog is not ready this returns null
            // and the draw falls back to the stack fonts.
            commandCustomFont_ = TryOpenInstalledFont(family);
        }
        if (commandCustomFont_) {
            local.Add(commandCustomFont_);
            fonts = &local;
        }
    }
    if ((!fonts || !fonts->Size()) && font_) {
        local.Add(std::shared_ptr<NativeFont>(std::shared_ptr<NativeFont>{}, font_));
        fonts = &local;
    }
    if (!fonts || !fonts->Size()) return false;
    TextLayout layout;
    if (!layout.Build(*fonts, text, layoutStyle, command.right - command.left, command.bottom - command.top))
        return false;
    const float scale = deviceText ? transform_.m11 : 1.f;
    const Point origin = deviceText ? transform_.Apply(command.left, command.top)
                                    : Point{command.left, command.top};
    const Point corner = deviceText ? transform_.Apply(command.right, command.bottom)
                                    : Point{command.right, command.bottom};
    const Rect clip{origin.x, origin.y, corner.x, corner.y};
    const auto color = style.color ? *style.color : CrimsonColorRGBA{255, 255, 255, 255};
    const TextStyleEx extras{style.bold != 0, style.hasStroke ? style.strokeWidth : 0.f, style.strokeColor};
    const int shadow = !command.text_style || style.shadowed ? 1 : 0;
    return AddLayout(layout, origin.x, origin.y, scale, color, clip, shadow, fonts, 0.f, &extras, false);
}

// 把当前变换与不透明度烘进本条命令新发射的实例：不透明度只乘 alpha（实例存的是直色，预乘在着色器输出时做），
// 变换改写几何本身。规则与绘制目标 Surface::Emit/EmitRotated 的口径对齐：
//  - 纯平移：直接平移几何，不换实例类型，因此未旋转的菜单记录的实例与今天逐字节相同；
//  - 三角形（kind 7/8）：三个顶点逐个变换；线段（kind 2）：两个端点逐个变换，线宽保持，与 DrawLine 一致；
//  - 路径三角形（kind 11）：细分前已应用变换，只需折算不透明度；
//  - 位图四边形（kind 6）：原点与两条边向量一起变换，贴图跟着角点走，而不是被压成轴对齐包围框；
//  - 旋转下的实心矩形（kind 0，无描边无圆角）：改成两个三角形，与 EmitRotated 完全相同；
//  - 椭圆、圆角、渐变与字形图集位图在旋转下仍取四个角的包围框，与今天一致（记录为已知限制）。
// Bake the active transform and opacity into the instances this command just emitted: opacity only multiplies alpha
// (instances hold straight colour, and premultiplication happens at shader output), and the transform rewrites the
// geometry itself. The rules follow Surface::Emit/EmitRotated so both routes agree:
//  - pure translation: translate the geometry, no instance type changes, so unrotated menus record byte-identical
//    instances to today;
//  - triangles (kind 7/8): transform the three vertices; segments (kind 2): transform both endpoints and keep the
//    width, matching DrawLine;
//  - path triangles (kind 11): transform was applied before tessellation, so only apply opacity here;
//  - bitmap quads (kind 6): transform the origin together with the two edge vectors, so the texture follows the
//    corners instead of collapsing into an axis-aligned box;
//  - a solid rectangle under rotation (kind 0, no stroke, no rounding): becomes two triangles, exactly as EmitRotated;
//  - ellipses, rounded rects, gradients and glyph-atlas bitmaps keep the bbox of the four transformed corners under
//    rotation, as today (recorded as a known limitation).
void GpuDrawBatch::ApplyState(std::size_t first, bool applyTransform) {
    if (opacity_ >= 1.0f && (!applyTransform || transform_.IsIdentity())) return;
    const bool rotated = HasRotation(transform_);
    const bool linearIdentity = transform_.m11 == 1.0f && transform_.m12 == 0.0f &&
                                transform_.m21 == 0.0f && transform_.m22 == 1.0f;
    const std::size_t end = instances_.size();
    const auto boxOf = [this](float left, float top, float right, float bottom) {
        const Point a = transform_.Apply(left, top);
        const Point b = transform_.Apply(right, top);
        const Point c = transform_.Apply(right, bottom);
        const Point d = transform_.Apply(left, bottom);
        return Rect{(std::min)((std::min)(a.x, b.x), (std::min)(c.x, d.x)),
                    (std::min)((std::min)(a.y, b.y), (std::min)(c.y, d.y)),
                    (std::max)((std::max)(a.x, b.x), (std::max)(c.x, d.x)),
                    (std::max)((std::max)(a.y, b.y), (std::max)(c.y, d.y))};
    };
    for (std::size_t index = first; index < end; ++index) {
        auto& instance = instances_[index];
        if (opacity_ < 1.0f) instance.color[3] *= opacity_;
        if (!applyTransform || transform_.IsIdentity()) continue;
        // 形状渐变的取色范围跟随变换走，否则渐变留在变换前的位置。包围盒口径与实例边界一致：纯平移等价于
        // 平移该框，缩放与旋转取四角变换后的包围盒。提到类型分派之前统一处理，三角形、线段与旋转矩形
        // 分支因此同样得到正确的取色范围。
        // A shape gradient's sampling range follows the transform, or the gradient stays where it was before
        // the transform. Same bbox rule as the instance bounds: a pure translation shifts the box, scale and
        // rotation take the bbox of the four transformed corners. Hoisted ahead of the kind dispatch so the
        // triangle, line and rotated-rectangle branches get a correct sampling range too.
        if ((instance.gradientEnabled & 1u) != 0) {
            const Rect gradientBox = boxOf(instance.gradientBounds[0], instance.gradientBounds[1],
                                           instance.gradientBounds[2], instance.gradientBounds[3]);
            instance.gradientBounds[0] = gradientBox.left; instance.gradientBounds[1] = gradientBox.top;
            instance.gradientBounds[2] = gradientBox.right; instance.gradientBounds[3] = gradientBox.bottom;
        }
        const float kind = instance.params[0];
        if (kind == 11.f) continue;
        if (kind == 4.f && instance.clip[2] > instance.clip[0]) {
            const Rect box = boxOf(instance.clip[0], instance.clip[1], instance.clip[2], instance.clip[3]);
            instance.clip[0] = box.left;
            instance.clip[1] = box.top;
            instance.clip[2] = box.right;
            instance.clip[3] = box.bottom;
        }
        if (linearIdentity) {
            // 纯平移：不换类型，只平移。
            // Pure translation: no type change, only a shift.
            const float dx = transform_.dx, dy = transform_.dy;
            instance.bounds[0] += dx; instance.bounds[1] += dy;
            instance.bounds[2] += dx; instance.bounds[3] += dy;
            if (kind == 7.f || kind == 8.f) {
                instance.params[1] += dx;
                instance.params[2] += dy;
            }
            continue;
        }
        if (kind == 7.f || kind == 8.f) {
            const Point p0 = transform_.Apply(instance.bounds[0], instance.bounds[1]);
            const Point p1 = transform_.Apply(instance.bounds[2], instance.bounds[3]);
            const Point p2 = transform_.Apply(instance.params[1], instance.params[2]);
            instance.bounds[0] = p0.x; instance.bounds[1] = p0.y;
            instance.bounds[2] = p1.x; instance.bounds[3] = p1.y;
            instance.params[1] = p2.x; instance.params[2] = p2.y;
            continue;
        }
        if (kind == 2.f) {
            const Point a = transform_.Apply(instance.bounds[0], instance.bounds[1]);
            const Point b = transform_.Apply(instance.bounds[2], instance.bounds[3]);
            instance.bounds[0] = a.x; instance.bounds[1] = a.y;
            instance.bounds[2] = b.x; instance.bounds[3] = b.y;
            continue;
        }
        if (kind == 3.f || kind == 6.f) {
            // 位图四边形：两条边向量随线性部分一起变换，贴图因此精确跟随旋转与缩放。
            // A bitmap quad: both edge vectors transform with the linear part, so the texture follows rotation and
            // scale exactly.
            float ux = instance.uvBasis[0], uy = instance.uvBasis[1];
            float vx = instance.uvBasis[2], vy = instance.uvBasis[3];
            if (ux * ux + uy * uy + vx * vx + vy * vy <= 0.0f) {
                ux = instance.bounds[2] - instance.bounds[0];
                uy = 0.0f;
                vx = 0.0f;
                vy = instance.bounds[3] - instance.bounds[1];
            }
            const Point origin = transform_.Apply(instance.bounds[0], instance.bounds[1]);
            const Point endU = transform_.Apply(instance.bounds[0] + ux, instance.bounds[1] + uy);
            const Point endV = transform_.Apply(instance.bounds[0] + vx, instance.bounds[1] + vy);
            instance.uvBasis[0] = endU.x - origin.x; instance.uvBasis[1] = endU.y - origin.y;
            instance.uvBasis[2] = endV.x - origin.x; instance.uvBasis[3] = endV.y - origin.y;
            // 四角包围框供裁剪与统计；bounds.xy 必须保持原点角，着色器按它摆顶点。
            // The corner bbox is for clipping and bookkeeping; bounds.xy must stay the origin corner, because the
            // shader places vertices from it.
            const float cornerX[4]{origin.x, endU.x, endV.x, endU.x + instance.uvBasis[2]};
            const float cornerY[4]{origin.y, endU.y, endV.y, endU.y + instance.uvBasis[3]};
            instance.bounds[0] = origin.x; instance.bounds[1] = origin.y;
            instance.bounds[2] = (std::max)((std::max)(cornerX[0], cornerX[1]), (std::max)(cornerX[2], cornerX[3]));
            instance.bounds[3] = (std::max)((std::max)(cornerY[0], cornerY[1]), (std::max)(cornerY[2], cornerY[3]));
            continue;
        }
        if (rotated && kind == 0.0f && instance.params[1] <= 0.0f && instance.params[2] <= 0.5f) {
            // 旋转下的实心矩形：改成两个三角形，与 EmitRotated 的「纯矩形走两个三角形」同一条规则。
            // A solid rectangle under rotation becomes two triangles, the same rule EmitRotated uses.
            const float left = instance.bounds[0], top = instance.bounds[1];
            const float right = instance.bounds[2], bottom = instance.bounds[3];
            const Point p0 = transform_.Apply(left, top);
            const Point p1 = transform_.Apply(right, top);
            const Point p2 = transform_.Apply(right, bottom);
            const Point p3 = transform_.Apply(left, bottom);
            const Instance original = instance;
            const auto triangle = [&original](const Point& a, const Point& b, const Point& c) {
                Instance out = original;
                out.bounds[0] = a.x; out.bounds[1] = a.y;
                out.bounds[2] = b.x; out.bounds[3] = b.y;
                out.params[0] = 7.f; out.params[1] = c.x; out.params[2] = c.y;
                out.texture[0] = out.texture[1] = out.texture[2] = out.texture[3] = 0.0f;
                out.uvBasis[0] = out.uvBasis[1] = out.uvBasis[2] = out.uvBasis[3] = 0.0f;
                return out;
            };
            instance = triangle(p0, p1, p2);
            instances_.push_back(triangle(p0, p2, p3));
            continue;
        }
        // 其余类型（椭圆、圆角、渐变、字形图集位图）：四个角变换后取包围框，与今天一致。
        // Everything else (ellipses, rounded rects, gradients, glyph-atlas bitmaps) keeps the bbox of the four
        // transformed corners, as today.
        const Rect box = boxOf(instance.bounds[0], instance.bounds[1], instance.bounds[2], instance.bounds[3]);
        instance.bounds[0] = box.left; instance.bounds[1] = box.top;
        instance.bounds[2] = box.right; instance.bounds[3] = box.bottom;
    }
}

// 将矩形裁剪交集与共享椭圆及路径描述符索引写入新增实例。
// Stamp the rectangular intersection and shared ellipse and path descriptor indices into newly appended instances.
// 空矩形交集会丢弃全部像素，形状遮罩由着色器执行并保留约一像素的边缘覆盖率。
// An empty rectangular intersection discards every pixel; the shader applies shape masks with about one pixel of edge coverage.
void GpuDrawBatch::ApplyClipState(std::size_t first) {
    if (clipStates_.empty()) return;
    Rect clip = clipStates_.front().bounds;
    for (std::size_t i = 1; i < clipStates_.size(); ++i) {
        const auto& box = clipStates_[i].bounds;
        clip = Rect{(std::max)(clip.left, box.left), (std::max)(clip.top, box.top),
                    (std::min)(clip.right, box.right), (std::min)(clip.bottom, box.bottom)};
    }
    std::uint32_t descriptorIndices[CRIMSON_MAX_CLIP_DEPTH]{};
    unsigned descriptorCount = 0;
    for (const auto& state : clipStates_)
        if (state.descriptor != 0xffffffffu && descriptorCount < CRIMSON_MAX_CLIP_DEPTH)
            descriptorIndices[descriptorCount++] = state.descriptor;
    for (std::size_t i = first; i < instances_.size(); ++i) {
        auto& instance = instances_[i];
        if (instance.clip[2] < instance.clip[0] || instance.clip[3] < instance.clip[1]) continue;
        const bool own = instance.clip[2] > instance.clip[0] && instance.clip[3] > instance.clip[1];
        instance.clip[0] = own ? (std::max)(instance.clip[0], clip.left) : clip.left;
        instance.clip[1] = own ? (std::max)(instance.clip[1], clip.top) : clip.top;
        instance.clip[2] = own ? (std::min)(instance.clip[2], clip.right) : clip.right;
        instance.clip[3] = own ? (std::min)(instance.clip[3], clip.bottom) : clip.bottom;
        if (instance.clip[2] <= instance.clip[0] || instance.clip[3] <= instance.clip[1]) {
            instance.clip[0] = 1.f;
            instance.clip[2] = -1.f;
        }
        instance.clipDescriptorCount = descriptorCount;
        for (unsigned j = 0; j < descriptorCount; ++j) instance.clipDescriptorIndices[j] = descriptorIndices[j];
    }
}

bool GpuDrawBatch::AppendSubmission(const CrimsonDrawCommand* commands, std::uint32_t count) {
    const bool priorAcceptance = acceptedAll_;
    const bool priorGameFrameRequest = gameFrameRequested_;
    // 提交前快照全部录制状态。成功但未配平的提交不能把泄漏的作用域留给后续的宿主与其他模组：
    // 图层/离屏作用域栈尺寸变化说明存在未闭合（或越权弹出）的操作，录出的操作序列不是良构嵌套，
    // 整批回卷并拒绝；裁剪/变换/不透明度栈则恢复成提交前的样子（已发射实例的烘焙状态不受影响），
    // 与旧口径「漏弹的变换随恢复一并回卷」一致。
    // Snapshot all recording state before the submission. A successful but unbalanced submission must not leave
    // leaked scopes for later host or mod draws: a changed layer/offscreen scope-stack size means an unclosed (or
    // over-popped) operation, so the recorded operation sequence would not be a well-formed nesting — the whole
    // submission rolls back and is refused; the clip/transform/opacity stacks are instead restored to their
    // pre-submission shape (the baked state of already-emitted instances is unaffected), matching the old rule
    // that an unpopped transform unwinds with the restore.
    struct SnapshotGuard {
        GpuDrawBatch* batch;
        bool nested;
        std::vector<ClipState> localClip;
        std::vector<StateEntry> localState;
        std::vector<std::uint32_t> localLayer;
        std::size_t instances = 0, operations = 0, descriptors = 0, pathVertices = 0;
        Matrix transform;
        float opacity = 1.0f;
        explicit SnapshotGuard(GpuDrawBatch* b) : batch(b), nested(b->submissionDepth_ != 0) {
            if (nested) {
                localClip = b->clipStates_;
                localState = b->stateStack_;
                localLayer = b->layerOperationStack_;
            } else {
                b->submissionClipScratch_.assign(b->clipStates_.begin(), b->clipStates_.end());
                b->submissionStateScratch_.assign(b->stateStack_.begin(), b->stateStack_.end());
                b->submissionLayerScratch_.assign(b->layerOperationStack_.begin(), b->layerOperationStack_.end());
            }
            instances = b->instances_.size();
            operations = b->layerOperations_.size();
            descriptors = b->clipDescriptors_.size();
            pathVertices = b->clipPathVertices_.size();
            transform = b->transform_;
            opacity = b->opacity_;
            ++b->submissionDepth_;
        }
        ~SnapshotGuard() { --batch->submissionDepth_; }
        const std::vector<ClipState>& Clip() const { return nested ? localClip : batch->submissionClipScratch_; }
        const std::vector<StateEntry>& State() const { return nested ? localState : batch->submissionStateScratch_; }
        const std::vector<std::uint32_t>& Layer() const { return nested ? localLayer : batch->submissionLayerScratch_; }
    } snapshot(this);
    const std::size_t layerStackSize = snapshot.Layer().size();
    if (Append(commands, count)) {
        if (layerOperationStack_.size() != layerStackSize) {
            // 图层/离屏作用域未配平：整批回卷到提交前的快照并拒绝，恢复接受标志与游戏帧需求，
            // 不让这次提交影响其他模组与菜单。
            // Unbalanced layer/offscreen scopes: roll the whole submission back to the pre-submission snapshot and
            // refuse it, restoring the acceptance flag and game-frame demand so other mods and the menu are
            // unaffected.
            instances_.resize(snapshot.instances);
            layerOperations_.resize(snapshot.operations);
            clipDescriptors_.resize(snapshot.descriptors);
            clipPathVertices_.resize(snapshot.pathVertices);
            clipStates_ = snapshot.Clip();
            stateStack_ = snapshot.State();
            layerOperationStack_ = snapshot.Layer();
            transform_ = snapshot.transform;
            opacity_ = snapshot.opacity;
            acceptedAll_ = priorAcceptance;
            gameFrameRequested_ = priorGameFrameRequest;
            return false;
        }
        // 作用域栈恢复成提交前的样子：模组漏弹的裁剪/变换/不透明度被解开，越权弹出的宿主状态被恢复；
        // 已发射的实例与已完成的图层操作保留。
        // Restore the scope stacks to their pre-submission shape: clips/transforms/opacity a mod forgot to pop are
        // unwound and host state it over-popped is reinstated; emitted instances and completed layer operations
        // are kept.
        clipStates_ = snapshot.Clip();
        stateStack_ = snapshot.State();
        transform_ = snapshot.transform;
        opacity_ = snapshot.opacity;
        return true;
    }
    // 被拒绝的模组提交已回滚，不让它使其他模组和菜单失去这一帧。
    // A rejected mod submission has rolled back. Keep earlier layers and menu content renderable.
    acceptedAll_ = priorAcceptance;
    gameFrameRequested_ = priorGameFrameRequest;
    return false;
}

bool GpuDrawBatch::Append(const CrimsonDrawCommand* commands, std::uint32_t count) {
    if (!commands || !count || count > CRIMSON_DRAW_MAX_COMMANDS) return acceptedAll_ = false;
    const size_t begin = instances_.size();
    const size_t operationBegin = layerOperations_.size();
    const size_t pathVertexBegin = clipPathVertices_.size();
    // 回滚快照改用成员暂存：原实现每次 Append 完整拷贝 clipStates_/stateStack_/layerOperationStack_ 三个向量
    // （含堆分配），而公共路由大量以单条命令调用 Append，每帧因此产生数千次堆分配。暂存容量跨调用保留，
    // assign 只是一次 memcpy；回滚处的拷贝赋值同样不分配（向量容量只增不减，入口时的容量必然容得下快照）。
    // Append 重入（深度 > 1）时回退局部拷贝保证正确性。
    // Rollback snapshots now use member scratch: the original code fully copied clipStates_/stateStack_/
    // layerOperationStack_ on every Append (with heap allocations), while the public route frequently calls
    // Append with a single command, producing thousands of heap allocations per frame. Scratch capacity is
    // retained across calls, so assign is a plain memcpy; the rollback copy-assignments also do not allocate
    // (vector capacity only grows, so it always holds the entry-size snapshot). Nested Append (depth > 1)
    // falls back to local copies for correctness.
    struct SnapshotGuard {
        GpuDrawBatch* batch;
        bool nested;
        std::vector<ClipState> localClip;
        std::vector<StateEntry> localState;
        std::vector<std::uint32_t> localLayer;
        explicit SnapshotGuard(GpuDrawBatch* b) : batch(b), nested(b->appendDepth_ != 0) {
            if (nested) {
                localClip = b->clipStates_;
                localState = b->stateStack_;
                localLayer = b->layerOperationStack_;
            } else {
                b->clipSnapshotScratch_.assign(b->clipStates_.begin(), b->clipStates_.end());
                b->stateSnapshotScratch_.assign(b->stateStack_.begin(), b->stateStack_.end());
                b->layerStackSnapshotScratch_.assign(b->layerOperationStack_.begin(), b->layerOperationStack_.end());
            }
            ++b->appendDepth_;
        }
        ~SnapshotGuard() { --batch->appendDepth_; }
        const std::vector<ClipState>& Clip() const { return nested ? localClip : batch->clipSnapshotScratch_; }
        const std::vector<StateEntry>& State() const { return nested ? localState : batch->stateSnapshotScratch_; }
        const std::vector<std::uint32_t>& Layer() const { return nested ? localLayer : batch->layerStackSnapshotScratch_; }
    } snapshotGuard(this);
    // 保存完整裁剪状态：失败回滚时必须恢复本次命令弹出的旧状态，单纯 resize 无法复原它们。
    // Keep a full clip snapshot: rollback must restore prior states popped by this command batch, which resize alone cannot do.
    const auto& clipSnapshot = snapshotGuard.Clip();
    // 状态栈、当前变换与当前不透明度同样整批快照：命令批失败时一起回卷，成功时保留给后续命令。
    // The state stack, active transform and active opacity are snapshotted per batch as well: rolled back together
    // on failure, and kept for the commands that follow on success.
    const auto& stateSnapshot = snapshotGuard.State();
    const Matrix transformSnapshot = transform_;
    const float opacitySnapshot = opacity_;
    // 失败即回卷的守卫：Append 任何一处返回假都会恢复上面三个状态，避免一半变换留在本帧。
    // A guard that reverts on failure: any false return from Append restores the three states above, so no half
    // applied transform is left in the frame.
    struct StateRevert {
        GpuDrawBatch* batch;
        const std::vector<StateEntry>* stack;
        Matrix transform;
        float opacity;
        bool commit = false;
        ~StateRevert() {
            if (commit) return;
            batch->stateStack_ = *stack;
            batch->transform_ = transform;
            batch->opacity_ = opacity;
        }
    } revert{this, &stateSnapshot, transformSnapshot, opacitySnapshot};
    const auto descriptorCount = clipDescriptors_.size();
    const auto& layerStackSnapshot = snapshotGuard.Layer();
    // 裁剪框、裁剪路径点与图层范围按当前变换落到设备空间。直通路线的对应命令经由绘制目标的
    // Push*Clip/PushLayer，那里会用目标当前变换变换这些几何；委托进批次的命令必须得到同样的设备空间
    // 几何，否则在非单位基线（例如菜单视口变换）下裁剪框、图层范围与内容错位。宿主镜像提交的框已经
    // 变换过、且提交时批次变换为单位，因此这里对宿主镜像是无操作。
    // Clip boxes, clip path points and layer bounds land in device space through the active transform. On the
    // direct route the matching commands go through the drawing target's Push*Clip/PushLayer, which transform
    // this geometry by the target's current transform; commands delegated into the batch must produce the same
    // device-space geometry, or clip boxes, layer bounds and content disagree under any non-identity baseline
    // (such as the menu viewport transform). Host mirroring submits already-transformed boxes while the batch
    // transform is identity, so this is a no-op for host mirroring.
    const auto deviceBox = [this](float left, float top, float right, float bottom) {
        if (transform_.IsIdentity()) return Rect{left, top, right, bottom};
        const Point a = transform_.Apply(left, top);
        const Point b = transform_.Apply(right, top);
        const Point c2 = transform_.Apply(right, bottom);
        const Point d = transform_.Apply(left, bottom);
        return Rect{(std::min)((std::min)(a.x, b.x), (std::min)(c2.x, d.x)),
                    (std::min)((std::min)(a.y, b.y), (std::min)(c2.y, d.y)),
                    (std::max)((std::max)(a.x, b.x), (std::max)(c2.x, d.x)),
                    (std::max)((std::max)(a.y, b.y), (std::max)(c2.y, d.y))};
    };
    // 整批拒绝的回卷动作在循环内多处出现，收成一个 lambda；行为与原来逐处内联的块完全一致。
    // The whole-batch reject rollback appears in several places inside the loop; collect it into one lambda that
    // behaves exactly like the previously inlined blocks.
    const auto reject = [&]() {
        instances_.resize(begin);
        layerOperations_.resize(operationBegin);
        layerOperationStack_ = layerStackSnapshot;
        clipDescriptors_.resize(descriptorCount);
        clipPathVertices_.resize(pathVertexBegin);
        clipStates_ = clipSnapshot;
        return acceptedAll_ = false;
    };
    // 状态栈压入统一走这里：深度与每帧总预算超限即整批拒绝，堵住「不产生实例的状态命令撑爆堆内存」的口子。
    // All state-stack pushes go through here: exceeding the depth cap or the per-frame push budget rejects the
    // whole batch, closing the hole where state commands that emit no instances balloon the heap.
    const auto pushState = [&](const StateEntry& entry) {
        if (stateStack_.size() >= kMaxStateDepth || frameStatePushes_ >= kMaxFrameStatePushes) return false;
        stateStack_.push_back(entry);
        ++frameStatePushes_;
        return true;
    };
    // 不产生实例的作用域命令（裁剪/变换/不透明度/弹出/图层/离屏），空裁剪下也必须照常执行。
    // Scope commands that emit no instances (clip/transform/opacity/pop/layer/offscreen) must still run under an
    // empty clip.
    const auto isScopeCommand = [](std::uint32_t kind) {
        return kind == CRIMSON_DRAW_STATE_CLIP || kind == CRIMSON_DRAW_STATE_CLIP_ELLIPSE ||
               kind == CRIMSON_DRAW_STATE_CLIP_PATH || kind == CRIMSON_DRAW_STATE_TRANSFORM ||
               kind == CRIMSON_DRAW_STATE_OPACITY || kind == CRIMSON_DRAW_STATE_POP ||
               kind == CRIMSON_DRAW_LAYER_BEGIN || kind == CRIMSON_DRAW_LAYER_END ||
               kind == CRIMSON_DRAW_OFFSCREEN_BEGIN || kind == CRIMSON_DRAW_OFFSCREEN_END;
    };
    std::uint64_t submissionPathPoints = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& c = commands[i];
        // 空裁剪与容量拒绝先于昂贵的几何扫描：空裁剪下本不产生实例的命令直接跳过，不必先扫完全部点；
        // 实例数到顶时也先于 Valid 拒绝，避免在已经必败的批次上做昂贵校验。
        // Empty-clip and capacity rejections come before the expensive geometry scan: a command that would emit
        // no instance under an empty clip is skipped without scanning all its points first, and a batch already
        // at the instance cap is refused before Valid rather than after it.
        if (!isScopeCommand(c.kind) && !clipStates_.empty() && clipStates_.back().bounds.Empty()) continue;
        if (c.kind == CRIMSON_DRAW_STATE_CLIP_PATH || c.kind == CRIMSON_DRAW_PATH_FILL ||
            c.kind == CRIMSON_DRAW_PATH_STROKE) {
            // 路径点在扫描之前计费：单次提交与每帧各有总量上限，超限整批拒绝。
            // Path points are charged before any point is scanned: one submission and one frame each carry a
            // total budget, and exceeding either rejects the whole batch.
            submissionPathPoints += c.path_point_count;
            framePathPoints_ += c.path_point_count;
            if (submissionPathPoints > kMaxSubmissionPathPoints || framePathPoints_ > kMaxFramePathPoints)
                return reject();
        }
        if (instances_.size() >= MaxInstances || !Valid(c)) {
            return reject();
        }
        // 裁剪状态不产生实例，只改变其后的绘制；空栈上的弹出被忽略，与头文件说明一致。
        // The clip state produces no instance and only affects the drawing that follows; a pop on an empty stack is
        // ignored, as the header documents.
        if (c.kind == CRIMSON_DRAW_STATE_CLIP || c.kind == CRIMSON_DRAW_STATE_CLIP_ELLIPSE ||
            c.kind == CRIMSON_DRAW_STATE_CLIP_PATH) {
            if (clipStates_.size() >= static_cast<std::size_t>(CRIMSON_MAX_CLIP_DEPTH)) {
                instances_.resize(begin);
                layerOperations_.resize(operationBegin);
                layerOperationStack_ = layerStackSnapshot;
                clipDescriptors_.resize(descriptorCount);
                clipPathVertices_.resize(pathVertexBegin);
                clipStates_ = clipSnapshot;
                return acceptedAll_ = false;
            }
            const Rect box = deviceBox(c.left, c.top, c.right, c.bottom);
            if (c.kind == CRIMSON_DRAW_STATE_CLIP_PATH) {
                const auto pathDepth = std::count_if(clipStates_.begin(), clipStates_.end(),
                    [](const ClipState& state) { return state.pathCount != 0; });
                if (pathDepth >= static_cast<std::ptrdiff_t>(CRIMSON_MAX_CLIP_PATH_DEPTH) ||
                    clipPathVertices_.size() + c.path_point_count > MaxClipPathVertices) {
                    instances_.resize(begin);
                    layerOperations_.resize(operationBegin);
                    layerOperationStack_ = layerStackSnapshot;
                    clipDescriptors_.resize(descriptorCount);
                    clipPathVertices_.resize(pathVertexBegin);
                    clipStates_ = clipSnapshot;
                    return acceptedAll_ = false;
                }
                if (clipDescriptors_.size() >= CRIMSON_DRAW_MAX_COMMANDS) {
                    instances_.resize(begin);
                    layerOperations_.resize(operationBegin);
                    layerOperationStack_ = layerStackSnapshot;
                    clipDescriptors_.resize(descriptorCount);
                    clipPathVertices_.resize(pathVertexBegin);
                    clipStates_ = clipSnapshot;
                    return acceptedAll_ = false;
                }
                const auto offset = static_cast<std::uint32_t>(clipPathVertices_.size());
                clipPathVertices_.reserve(clipPathVertices_.size() + c.path_point_count);
                for (std::uint32_t point = 0; point < c.path_point_count; ++point) {
                    // 路径点与裁剪框同样按当前变换落到设备空间（见上方 deviceBox 的说明）。
                    // Path points land in device space through the active transform too (see deviceBox above).
                    const Point p = transform_.Apply(c.path_points[point].x, c.path_points[point].y);
                    clipPathVertices_.push_back({p.x, p.y});
                }
                ClipDescriptor descriptor{{box.left, box.top, box.right, box.bottom}, 2u, offset,
                                          c.path_point_count, 0u};
                const auto descriptorIndex = static_cast<std::uint32_t>(clipDescriptors_.size());
                clipDescriptors_.push_back(descriptor);
                clipStates_.push_back(ClipState{box, descriptorIndex, c.path_point_count});
                if (!pushState(StateEntry{})) return reject();
            } else if (c.kind == CRIMSON_DRAW_STATE_CLIP_ELLIPSE) {
                if (clipDescriptors_.size() >= CRIMSON_DRAW_MAX_COMMANDS) {
                    instances_.resize(begin);
                    layerOperations_.resize(operationBegin);
                    layerOperationStack_ = layerStackSnapshot;
                    clipDescriptors_.resize(descriptorCount);
                    clipPathVertices_.resize(pathVertexBegin);
                    clipStates_ = clipSnapshot;
                    return acceptedAll_ = false;
                }
                ClipDescriptor descriptor{{box.left, box.top, box.right, box.bottom}, 1u, 0u, 0u, 0u};
                const auto descriptorIndex = static_cast<std::uint32_t>(clipDescriptors_.size());
                clipDescriptors_.push_back(descriptor);
                clipStates_.push_back(ClipState{box, descriptorIndex, 0u});
                if (!pushState(StateEntry{})) return reject();
            } else {
                clipStates_.push_back(ClipState{box});
                if (!pushState(StateEntry{})) return reject();
            }
            continue;
        }
        // 变换与不透明度：压栈后修改当前值，STATE_POP 按条目种类还原。复合顺序与绘制目标一致：
        // 子变换先作用于几何，因此左乘当前变换；不透明度压栈相乘，嵌套自然叠乘。
        // Transform and opacity: push, then modify the active value; STATE_POP restores by entry kind. The compose
        // order matches the drawing target: the child transform acts on geometry first, so it multiplies on the
        // left of the current one; opacity multiplies on push, so nesting compounds.
        if (c.kind == CRIMSON_DRAW_STATE_TRANSFORM || c.kind == CRIMSON_DRAW_STATE_OPACITY) {
            StateEntry entry;
            if (c.kind == CRIMSON_DRAW_STATE_TRANSFORM) {
                entry.kind = StateEntry::Kind::Transform;
                entry.transform = transform_;
                const Matrix pushed{c.state[0], c.state[1], c.state[2], c.state[3], c.state[4], c.state[5]};
                transform_ = pushed * transform_;
            } else {
                entry.kind = StateEntry::Kind::Opacity;
                entry.opacity = opacity_;
                opacity_ *= std::clamp(c.state[0], 0.0f, 1.0f);
            }
            if (!pushState(entry)) return reject();
            continue;
        }
        if (c.kind == CRIMSON_DRAW_STATE_POP) {
            // 栈顶是图层作用域条目时弹出是错配的嵌套（图层必须由 LAYER END 收尾），整批拒绝而不是
            // 悄悄弹出图层的裁剪/状态条目。
            // Popping while the stack top is a layer scope entry is a mismatched nesting (a layer must be closed
            // by LAYER END); reject the whole batch instead of silently popping the layer's clip/state entry.
            if (!stateStack_.empty() && stateStack_.back().kind == StateEntry::Kind::Layer) return reject();
            if (!stateStack_.empty()) {
                const StateEntry entry = stateStack_.back();
                stateStack_.pop_back();
                if (entry.kind == StateEntry::Kind::Transform) transform_ = entry.transform;
                else if (entry.kind == StateEntry::Kind::Opacity) opacity_ = entry.opacity;
                else if (!clipStates_.empty()) clipStates_.pop_back();
            } else if (!clipStates_.empty()) {
                // 兼容旧记录：状态栈为空时仍按原来的规则弹裁剪。
                // Compatibility with older recordings: an empty state stack still pops a clip, as before.
                clipStates_.pop_back();
            }
            continue;
        }
        if (c.kind == CRIMSON_DRAW_LAYER_BEGIN) {
            // 深度上限作用于统一的作用域栈（图层与离屏作用域共用），纯图层批次的行为与以前完全一致。
            // The depth cap applies to the unified scope stack (layers and offscreen scopes share it), so a
            // pure-layer batch behaves exactly as before.
            if (!c.paint || !c.paint->layer || layerOperationStack_.size() >= CRIMSON_MAX_LAYER_DEPTH) {
                instances_.resize(begin);
                layerOperations_.resize(operationBegin);
                layerOperationStack_ = layerStackSnapshot;
                clipDescriptors_.resize(descriptorCount);
                clipPathVertices_.resize(pathVertexBegin);
                clipStates_ = clipSnapshot;
                return acceptedAll_ = false;
            }
            LayerOperation operation{};
            operation.kind = CRIMSON_DRAW_LAYER_BEGIN;
            operation.instanceIndex = static_cast<std::uint32_t>(instances_.size());
            // 按调用方声明的 struct_size 有界拷贝层描述，绝不越过声明大小读取；bounds 必须被覆盖
            //（布局必需），opacity 等未覆盖字段保持零值。有限性与范围校验与公开路由 ValidLayerBegin
            // 同口径：非法描述拒绝整条命令，而不是让 NaN 流进裁剪与区域计算。
            // Bounded copy of the layer descriptor by the caller's declared struct_size — never read
            // past the declared size; the bounds must be covered (layout requires them) and uncovered
            // fields such as opacity stay zero. Finiteness and range checks match the public route's
            // ValidLayerBegin: an invalid descriptor refuses the command instead of letting NaN flow
            // into clip and region math.
            const CrimsonLayerEffect& declaredLayer = *c.paint->layer;
            const std::uint32_t layerStructSize = declaredLayer.struct_size;
            bool layerInvalid = layerStructSize < offsetof(CrimsonLayerEffect, opacity);
            if (!layerInvalid) {
                std::memcpy(&operation.layer, &declaredLayer,
                            (std::min)(layerStructSize,
                                       static_cast<std::uint32_t>(sizeof(CrimsonLayerEffect))));
                layerInvalid = !std::isfinite(operation.layer.left) ||
                    !std::isfinite(operation.layer.top) || !std::isfinite(operation.layer.right) ||
                    !std::isfinite(operation.layer.bottom) ||
                    operation.layer.right <= operation.layer.left ||
                    operation.layer.bottom <= operation.layer.top ||
                    !std::isfinite(operation.layer.opacity) || operation.layer.opacity < 0.0f ||
                    operation.layer.opacity > 1.0f;
            }
            if (layerInvalid) {
                instances_.resize(begin);
                layerOperations_.resize(operationBegin);
                layerOperationStack_ = layerStackSnapshot;
                clipDescriptors_.resize(descriptorCount);
                clipPathVertices_.resize(pathVertexBegin);
                clipStates_ = clipSnapshot;
                return acceptedAll_ = false;
            }
            // 图层范围按当前变换落到设备空间（与裁剪框同一条规则，见 Append 顶部 deviceBox 的说明）：
            // 直通路线经由绘制目标的 PushLayer 变换图层范围，委托进批次的命令必须得到同样的设备空间范围，
            // 否则非单位基线下图层的离屏区域与内容错位。宿主镜像提交时批次变换为单位，这里是无操作。
            // Layer bounds land in device space through the active transform (same rule as clip boxes, see
            // deviceBox at the top of Append): the direct route transforms layer bounds on the way through the
            // target's PushLayer, so commands delegated into the batch must produce the same device-space bounds,
            // or the layer's offscreen region and its content disagree under a non-identity baseline. Host
            // mirroring submits while the batch transform is identity, so this is a no-op there.
            if (!transform_.IsIdentity()) {
                const Rect device = deviceBox(operation.layer.left, operation.layer.top,
                                              operation.layer.right, operation.layer.bottom);
                operation.layer.left = device.left;
                operation.layer.top = device.top;
                operation.layer.right = device.right;
                operation.layer.bottom = device.bottom;
            }
            if (c.paint && CRIMSON_PAINT_HAS(c.paint, blend_mode))
                operation.blend = static_cast<BlendMode>(c.paint->blend_mode);
            // 调用点的回退声明随 paint 的位 1 一起到达，记录器据此决定无法过滤时是跳过还是照画。
            // The call site's fallback arrives as paint bit 1, which tells the recorder whether to skip or to
            // draw the layer when the filters cannot run.
            operation.skipWhenUnsupported = CRIMSON_PAINT_HAS(c.paint, flags) &&
                (c.paint->flags & CRIMSON_PAINT_LAYER_SKIP_FALLBACK) != 0;
            if (operation.layer.filter_count) {
                const unsigned declared = operation.layer.filter_count;
                // 超过声明上限的链在读取任何滤镜之前拒绝，避免按调用方声称的数量越界读借来的数组。
                // A chain past the declared cap is refused before any filter is read, so a caller-claimed
                // count cannot make us read past the borrowed array.
                if (declared > CRIMSON_MAX_LAYER_FILTERS) {
                    operation.filtersRejected = true;
                    operation.layer.filter_count = 0;
                    operation.layer.filters = nullptr;
                } else {
                    // 按每条滤镜自己的 struct_size 拷贝：调用方可能传来更短的旧版结构，直接 assign 会越界读。
                    // 未覆盖的字段取历史默认值（edge 镜像、matrix_amount 1），旧调用方行为不变；struct_size
                    // 不合法或 edge 越界必须大声拒绝，而不是接受后忽略。
                    // Copy each filter by its own struct_size: a caller may pass an older, shorter struct
                    // and a plain assign would read out of bounds. Fields the size does not cover take the
                    // historical defaults (edge mirror, matrix_amount 1) so old callers keep their
                    // behaviour; an invalid struct_size or an out-of-range edge is refused loudly instead
                    // of being accepted and ignored.
                    bool malformed = operation.layer.filters == nullptr;
                    for (unsigned i = 0; i < declared && !malformed; ++i) {
                        const CrimsonLayerFilter& source = operation.layer.filters[i];
                        const std::uint32_t size = source.struct_size;
                        if (size < offsetof(CrimsonLayerFilter, radius)) {
                            malformed = true;
                            break;
                        }
                        CrimsonLayerFilter copy{};
                        std::memcpy(&copy, &source,
                                    (std::min)(size, static_cast<std::uint32_t>(sizeof(CrimsonLayerFilter))));
                        if (size <= offsetof(CrimsonLayerFilter, edge))
                            copy.edge = CRIMSON_BLUR_EDGE_MIRROR;
                        if (size <= offsetof(CrimsonLayerFilter, matrix_amount))
                            copy.matrix_amount = 1.f;
                        if (copy.edge < CRIMSON_BLUR_EDGE_CLAMP || copy.edge > CRIMSON_BLUR_EDGE_WRAP) {
                            malformed = true;
                            break;
                        }
                        // 滤镜类型必须落在枚举范围内（0 到 CRIMSON_LAYER_NOISE），越界即畸形。
                        // The filter kind must lie within the enum range (0 to CRIMSON_LAYER_NOISE);
                        // anything outside is malformed.
                        if (copy.kind < CRIMSON_LAYER_BLUR || copy.kind > CRIMSON_LAYER_NOISE) {
                            malformed = true;
                            break;
                        }
                        // 非有限值（NaN/Inf）会在模糊权重、投影偏移与颜色矩阵里污染整张离屏目标，
                        // 必须在校验期大声拒绝：与畸形链同一口径——图层按不带滤镜绘制并记录一次，
                        // 公开提交的命令同样流经 Append，两条路线因此作出同一个决定。
                        // Non-finite values (NaN/Inf) would poison blur weights, shadow offsets and
                        // colour matrices across a whole offscreen target, so they are refused loudly at
                        // validation with the same contract as a malformed chain: the layer draws
                        // unfiltered with one logged line, and public submissions flow through Append
                        // too, so both routes decide identically.
                        bool nonFinite = !std::isfinite(copy.radius) || !std::isfinite(copy.quality) ||
                            !std::isfinite(copy.offset[0]) || !std::isfinite(copy.offset[1]) ||
                            !std::isfinite(copy.spread) || !std::isfinite(copy.matrix_amount) ||
                            !std::isfinite(copy.amount);
                        for (unsigned m = 0; m < 20 && !nonFinite; ++m)
                            nonFinite = !std::isfinite(copy.matrix[m]);
                        if (nonFinite) {
                            malformed = true;
                            break;
                        }
                        operation.filters.push_back(copy);
                    }
                    if (malformed) {
                        operation.filters.clear();
                        operation.filtersRejected = true;
                        operation.filtersMalformed = true;
                        operation.layer.filter_count = 0;
                        operation.layer.filters = nullptr;
                    } else {
                        operation.layer.filters = operation.filters.data();
                    }
                }
            } else {
                operation.layer.filters = nullptr;
            }
            layerOperations_.push_back(std::move(operation));
            layerOperationStack_.push_back(static_cast<std::uint32_t>(layerOperations_.size() - 1));
            if (clipStates_.size() >= static_cast<std::size_t>(CRIMSON_MAX_CLIP_DEPTH)) {
                instances_.resize(begin);
                layerOperations_.resize(operationBegin);
                layerOperationStack_ = layerStackSnapshot;
                clipDescriptors_.resize(descriptorCount);
                clipPathVertices_.resize(pathVertexBegin);
                clipStates_ = clipSnapshot;
                return acceptedAll_ = false;
            }
            const auto& effect = layerOperations_.back().layer;
            Rect layerBounds{effect.left, effect.top, effect.right, effect.bottom};
            if (!clipStates_.empty()) {
                layerBounds.left = (std::max)(layerBounds.left, clipStates_.back().bounds.left);
                layerBounds.top = (std::max)(layerBounds.top, clipStates_.back().bounds.top);
                layerBounds.right = (std::min)(layerBounds.right, clipStates_.back().bounds.right);
                layerBounds.bottom = (std::min)(layerBounds.bottom, clipStates_.back().bounds.bottom);
            }
            clipStates_.push_back(ClipState{layerBounds});
            // 图层作用域在状态栈里留一种独立的 Layer 条目：LAYER END 据此验证最内层正是待关闭的图层。
            // A layer scope leaves a distinct Layer entry on the state stack, which LAYER END uses to verify the
            // innermost scope is exactly the layer being closed.
            StateEntry layerEntry;
            layerEntry.kind = StateEntry::Kind::Layer;
            if (!pushState(layerEntry)) return reject();
            // 图层声明游戏帧底图：缓存进批次，Present 后端每帧读取一次作为下一帧的拷贝需求声明。
            // A layer declaring the game-frame backdrop: cached into the batch, read once per frame by the
            // Present backend as the next frame's copy-demand declaration.
            if (effect.include_game_frame) gameFrameRequested_ = true;
            continue;
        }
        if (c.kind == CRIMSON_DRAW_LAYER_END) {
            // 作用域栈统一保存图层与离屏作用域：弹出必须匹配最内层作用域的类型，错配让整批返回 0，
            // 保证录制出的操作序列对渲染期的递归分段始终是良构嵌套。
            // The scope stack holds layers and offscreen scopes together: a pop must match the innermost
            // scope's kind and a mismatch returns 0 for the whole batch, so the recorded operation sequence
            // is always a well-formed nesting for the renderer's recursive segmentation.
            if (layerOperationStack_.empty() ||
                layerOperations_[layerOperationStack_.back()].kind != CRIMSON_DRAW_LAYER_BEGIN ||
                stateStack_.empty() || stateStack_.back().kind != StateEntry::Kind::Layer) {
                // 除作用域栈类型匹配外，统一状态栈的栈顶也必须是本图层压入的 Layer 条目：否则
                // LAYER_BEGIN -> STATE_CLIP -> LAYER_END 会弹出内层裁剪而留下图层裁剪，整批拒绝。
                // Besides the scope-stack kind match, the unified state stack's top must be the Layer entry this
                // layer pushed: otherwise LAYER_BEGIN -> STATE_CLIP -> LAYER_END would pop the inner clip and
                // leave the layer clip behind, so the whole batch is rejected.
                return reject();
            }
            LayerOperation operation{};
            operation.kind = CRIMSON_DRAW_LAYER_END;
            operation.instanceIndex = static_cast<std::uint32_t>(instances_.size());
            const auto beginOperation = layerOperationStack_.back();
            layerOperations_[beginOperation].endOperationIndex = static_cast<std::uint32_t>(layerOperations_.size());
            layerOperations_[beginOperation].endInstanceIndex = operation.instanceIndex;
            layerOperations_.push_back(std::move(operation));
            layerOperationStack_.pop_back();
            if (!clipStates_.empty()) clipStates_.pop_back();
            // 图层压入的裁剪条目与 Layer 状态栈条目成对出现，图层结束时一起弹出。
            // The clip entry a layer pushed and its Layer state-stack entry come in pairs, so a layer end pops both.
            stateStack_.pop_back();
            continue;
        }
        if (c.kind == CRIMSON_DRAW_OFFSCREEN_BEGIN) {
            // Valid 已拦下缺失或不可写的表面名称；这里只剩作用域深度与记录。离屏作用域不压裁剪与状态栈：
            // 它重定向的是渲染目标而不是几何状态，STATE_POP 在作用域内与作用域外同口径。
            // Valid already refused a missing or non-writable surface name; only the scope depth and the
            // recording remain. An offscreen scope pushes no clip or state entry: it redirects the render
            // target, not the geometry state, so STATE_POP behaves the same inside and outside a scope.
            if (layerOperationStack_.size() >= CRIMSON_MAX_LAYER_DEPTH) {
                instances_.resize(begin);
                layerOperations_.resize(operationBegin);
                layerOperationStack_ = layerStackSnapshot;
                clipDescriptors_.resize(descriptorCount);
                clipPathVertices_.resize(pathVertexBegin);
                clipStates_ = clipSnapshot;
                return acceptedAll_ = false;
            }
            LayerOperation operation{};
            operation.kind = CRIMSON_DRAW_OFFSCREEN_BEGIN;
            operation.instanceIndex = static_cast<std::uint32_t>(instances_.size());
            operation.surfaceName = c.paint->surface;
            // 位 0：作用域开始时按 color 清屏；颜色按预乘 BGRA 原样写入表面。
            // Bit 0: clear the surface to color when the scope begins; the color is written into the surface
            // verbatim as premultiplied BGRA.
            operation.clearSurface = CRIMSON_PAINT_HAS(c.paint, flags) &&
                (c.paint->flags & CRIMSON_PAINT_CLEAR) != 0;
            operation.clearColor = c.color;
            layerOperations_.push_back(std::move(operation));
            layerOperationStack_.push_back(static_cast<std::uint32_t>(layerOperations_.size() - 1));
            continue;
        }
        if (c.kind == CRIMSON_DRAW_OFFSCREEN_END) {
            if (layerOperationStack_.empty() ||
                layerOperations_[layerOperationStack_.back()].kind != CRIMSON_DRAW_OFFSCREEN_BEGIN) {
                instances_.resize(begin);
                layerOperations_.resize(operationBegin);
                layerOperationStack_ = layerStackSnapshot;
                clipDescriptors_.resize(descriptorCount);
                clipPathVertices_.resize(pathVertexBegin);
                clipStates_ = clipSnapshot;
                return acceptedAll_ = false;
            }
            LayerOperation operation{};
            operation.kind = CRIMSON_DRAW_OFFSCREEN_END;
            operation.instanceIndex = static_cast<std::uint32_t>(instances_.size());
            const auto beginOperation = layerOperationStack_.back();
            layerOperations_[beginOperation].endOperationIndex = static_cast<std::uint32_t>(layerOperations_.size());
            layerOperations_[beginOperation].endInstanceIndex = operation.instanceIndex;
            layerOperations_.push_back(std::move(operation));
            layerOperationStack_.pop_back();
            continue;
        }
        // 空裁剪把框内内容全部裁掉：命令本身合法，但没有像素落在框内，因此不产生实例。
        // An empty clip hides everything inside it: the command is valid but no pixel lands inside the box, so it
        // produces no instance.
        if (!clipStates_.empty() && clipStates_.back().bounds.Empty()) continue;
        // 命名离屏表面采样：发射一个 kind 6 占位实例，采样 UV 留待提交期按表面实际尺寸折算（与图层合成
        // 实例如出一辙），因此目标框、乘算色与旋转在这里烘进实例，变换、不透明度与裁剪走与普通图元
        // 完全相同的烘培路径。操作记录不压作用域栈——它不是作用域，渲染期按顺序处理。
        // Named surface sampling: emit a kind 6 placeholder instance whose sampling UVs are computed at
        // submission time from the surface's real size (the same trick as the layer composite instances), so
        // the destination box, multiply tint and rotation are baked here while the transform, opacity and clip
        // go through exactly the same baking path as ordinary primitives. The operation record does not join
        // the scope stack — it is not a scope, and the renderer processes it in sequence.
        if (c.kind == CRIMSON_DRAW_SURFACE_REGION) {
            if (instances_.size() >= MaxInstances) {
                instances_.resize(begin);
                layerOperations_.resize(operationBegin);
                layerOperationStack_ = layerStackSnapshot;
                clipDescriptors_.resize(descriptorCount);
                clipPathVertices_.resize(pathVertexBegin);
                clipStates_ = clipSnapshot;
                return acceptedAll_ = false;
            }
            const std::size_t first = instances_.size();
            Instance instance{};
            instance.bounds[0] = c.left;
            instance.bounds[1] = c.top;
            instance.bounds[2] = c.right;
            instance.bounds[3] = c.bottom;
            // 乘算色与 BGRA 同口径：tint.a 为零表示不着色（白色、满不透明度），否则 rgb 乘算、a 作为不透明度。
            // The multiply tint follows the BGRA rule: a zero tint.a means no tint (white at full opacity),
            // otherwise rgb multiplies and a is the opacity.
            if (c.tint.a) {
                instance.color[0] = c.tint.r / 255.f;
                instance.color[1] = c.tint.g / 255.f;
                instance.color[2] = c.tint.b / 255.f;
                instance.color[3] = c.tint.a / 255.f;
            } else {
                instance.color[0] = instance.color[1] = instance.color[2] = instance.color[3] = 1.0f;
            }
            instance.params[0] = 6.0f;
            instance.params[3] = float(static_cast<std::uint32_t>(blend_));
            if (CRIMSON_PAINT_HAS(c.paint, blend_mode))
                instance.params[3] = float(c.paint->blend_mode);
            instance.gradientEnabled = aliased_ ? 0x80000000u : 0u;
            // 逆旋转绕目标中心：四个角按真实位置给出，实例携带从角点出发的两条边向量，与 UiQuadCorners
            // 同一条路径，因此旋转与错切都精确。
            // Counter-rotation about the destination centre: the four corners arrive at their real places and
            // the instance carries the two edge vectors from the corner, the same path as UiQuadCorners, so
            // rotation and shear are exact.
            const float rotation = CRIMSON_PAINT_HAS(c.paint, surface_rotation) ? c.paint->surface_rotation
                                                                                : 0.0f;
            if (rotation != 0.0f) {
                const float centreX = (c.left + c.right) * 0.5f;
                const float centreY = (c.top + c.bottom) * 0.5f;
                const float cosine = std::cos(rotation);
                const float sine = std::sin(rotation);
                const auto rotate = [&](float x, float y) {
                    const float dx = x - centreX;
                    const float dy = y - centreY;
                    return Point{centreX + dx * cosine - dy * sine, centreY + dx * sine + dy * cosine};
                };
                const Point topLeft = rotate(c.left, c.top);
                const Point topRight = rotate(c.right, c.top);
                const Point bottomLeft = rotate(c.left, c.bottom);
                const Point bottomRight = rotate(c.right, c.bottom);
                instance.bounds[0] = topLeft.x;
                instance.bounds[1] = topLeft.y;
                instance.uvBasis[0] = topRight.x - topLeft.x;
                instance.uvBasis[1] = topRight.y - topLeft.y;
                instance.uvBasis[2] = bottomLeft.x - topLeft.x;
                instance.uvBasis[3] = bottomLeft.y - topLeft.y;
                instance.bounds[2] = (std::max)((std::max)(topLeft.x, topRight.x),
                                                (std::max)(bottomLeft.x, bottomRight.x));
                instance.bounds[3] = (std::max)((std::max)(topLeft.y, topRight.y),
                                                (std::max)(bottomLeft.y, bottomRight.y));
            }
            instances_.push_back(instance);
            LayerOperation operation{};
            operation.kind = CRIMSON_DRAW_SURFACE_REGION;
            operation.instanceIndex = static_cast<std::uint32_t>(first);
            operation.surfaceName = c.paint->surface;
            // "@background" 采样游戏帧副本：与 include_game_frame 走同一条需求声明——Present 后端每帧
            // 读取 GameFrameRequested() 决定下一帧是否拷贝，这里置位就接通了副本。
            // "@background" samples the game-frame copy: the same demand declaration as
            // include_game_frame — the Present backend reads GameFrameRequested() once per frame to decide
            // the next frame's copy, so setting the flag here connects the copy.
            if (operation.surfaceName == kSurfaceBackground) gameFrameRequested_ = true;
            if (CRIMSON_PAINT_HAS(c.paint, surface_source)) {
                operation.surfaceSource = Rect{c.paint->surface_source[0], c.paint->surface_source[1],
                                               c.paint->surface_source[2], c.paint->surface_source[3]};
            }
            operation.surfaceRotation = rotation;
            layerOperations_.push_back(std::move(operation));
            ApplyState(first);
            ApplyClipState(first);
            continue;
        }
        const size_t first = instances_.size();
        const bool deviceText = c.kind <= CRIMSON_DRAW_TEXT_WIDE &&
            transform_.m11 > 0.f && transform_.m11 == transform_.m22 &&
            transform_.m12 == 0.f && transform_.m21 == 0.f;
        if (!(c.kind == CRIMSON_DRAW_FILL_RECT_GRADIENT ? AddGradient(c) :
              c.kind == CRIMSON_DRAW_BGRA ? AddImage(c) :
              c.kind == CRIMSON_DRAW_IMAGE ? AddResidentImage(c) :
              c.kind == CRIMSON_DRAW_PATH_FILL || c.kind == CRIMSON_DRAW_PATH_STROKE ? AddPath(c) :
              c.kind == CRIMSON_DRAW_MESH ? AddMesh(c) :
              c.kind <= CRIMSON_DRAW_TEXT_WIDE ? AddText(c, deviceText) : AddShape(c))) {
            instances_.resize(begin);
            layerOperations_.resize(operationBegin);
            layerOperationStack_ = layerStackSnapshot;
            clipDescriptors_.resize(descriptorCount);
            clipPathVertices_.resize(pathVertexBegin);
            clipStates_ = clipSnapshot;
            return acceptedAll_ = false;
        }
        // 混合模式作用于本条命令新发射的全部实例，旧 paint 结构缺少该字段时仍沿用常规覆盖。
        // Apply the blend mode to every instance emitted by this command; an older paint block without the field keeps normal source-over.
        if (c.paint && CRIMSON_PAINT_HAS(c.paint, blend_mode)) {
            const float mode = float(c.paint->blend_mode);
            for (size_t instance = first; instance < instances_.size(); ++instance)
                instances_[instance].params[3] = mode;
        }
        if (c.kind != CRIMSON_DRAW_FILL_RECT_GRADIENT && c.paint &&
            CRIMSON_PAINT_HAS(c.paint, gradient_enabled) && c.paint->gradient_enabled) {
            const auto* paint = c.paint;
            const auto channel = [](std::uint8_t value) { return float(value) / 255.0f; };
            for (size_t index = first; index < instances_.size(); ++index) {
                auto& instance = instances_[index];
                instance.gradientEnabled = 1u | (aliased_ ? 0x80000000u : 0u);
                instance.gradientBounds[0] = c.left; instance.gradientBounds[1] = c.top;
                instance.gradientBounds[2] = c.right; instance.gradientBounds[3] = c.bottom;
                instance.gradientAxis = c.gradient_vertical;
                instance.gradientTiling = float(paint->gradient_tiling);
                instance.gradientScale = paint->gradient_repeat_scale;
                instance.gradientOffset = paint->gradient_repeat_offset;
                instance.uvBasis[0] = float(paint->gradient_mode);
                instance.uvBasis[1] = std::remainder(paint->gradient_angle, 6.283185307f);
                instance.color2[0] = channel(c.color_secondary.r);
                instance.color2[1] = channel(c.color_secondary.g);
                instance.color2[2] = channel(c.color_secondary.b);
                instance.color2[3] = channel(c.color_secondary.a);
            }
        }
        // 状态在发射之后烘进本条命令的实例：不透明度乘进 alpha，变换改写角点。
        // The state is baked after emission: opacity multiplies into alpha and the transform rewrites the corners.
        ApplyState(first, !deviceText);
        ApplyClipState(first);
    }
    revert.commit = true;
    return true;
}

bool GpuDrawBatch::Gradient(float left, float top, float right, float bottom,
                            CrimsonColorRGBA start, CrimsonColorRGBA end, bool vertical) {
    if (!std::isfinite(left) || !std::isfinite(top) || !std::isfinite(right) || !std::isfinite(bottom))
        return acceptedAll_ = false;
    if (right <= left || bottom <= top) return true;
    if (instances_.size() >= MaxInstances) return acceptedAll_ = false;
    const std::size_t first = instances_.size();
    Instance instance{{left, top, right, bottom},
        {start.r / 255.f, start.g / 255.f, start.b / 255.f, start.a / 255.f},
        {5.f, 0.f, vertical ? 1.f : 0.f, 0.f},
        {end.r / 255.f, end.g / 255.f, end.b / 255.f, end.a / 255.f}, {}};
    // 混合模式随实例携带，落在参数块唯一空闲的第四个 float 上，实例布局不变。
    // The blend mode rides with the instance in the parameter block's only unused fourth float, so the layout
    // does not change.
    instance.params[3] = float(static_cast<std::uint32_t>(blend_));
    // 抗锯齿标记放在 gradientEnabled 的最高位，bit 0 的渐变语义不受影响。
    // The antialias flag rides in the top bit of gradientEnabled; bit 0's gradient meaning is unaffected.
    instance.gradientEnabled = aliased_ ? 0x80000000u : 0u;
    instances_.push_back(instance);
    ApplyClipState(first);
    return true;
}

// 当前片装不下时推进到下一片：需要时按需创建新切片——像素向量按片追加（新区域零填充）并推进内容版本，
// 后端据此重建纹理数组并整体重传；已经登记的图像留在原切片不动，每片独立的 UV 空间因此不受影响。
// 装包游标整组重置到新片原点。触顶（UiAtlasMaxSlices）返回假，调用方走挂起重排的旧口径。
// Advance to the next slice when the current one is full: creates the new slice on demand — the pixel vector
// is appended per slice (new area zero-filled) and the content revision advances so backends rebuild the
// texture array and re-send it in full; already-registered images stay in their slices, whose independent UV
// spaces are unaffected. The packer cursor resets as a group to the new slice's origin. Returns false at the
// cap (UiAtlasMaxSlices), where the caller takes the pended-repack path.
bool GpuDrawBatch::AdvanceUiSlice() {
    if (uiCurrentSlice_ + 1 >= uiAtlasSliceLimit_) return false;
    const unsigned next = uiCurrentSlice_ + 1;
    if (next >= uiSliceCount_) {
        // 先分配成功再提交游标与切片数：resize 抛出的异常不能让 uiCurrentSlice_ 先行递增，否则游标与
        // 已分配切片数就不一致了；失败按「放不下」处理，调用方走挂起重排的旧口径。
        // Commit the cursor and slice count only after the allocation succeeds: an exception from resize must not
        // leave uiCurrentSlice_ incremented ahead of the allocated slice count; a failure is treated as "does not
        // fit" and the caller takes the pended-repack path.
        try {
            uiAtlas_.resize(size_t(next + 1) * kUiSliceBytes);
        } catch (...) {
            return false;
        }
        uiSliceCount_ = next + 1;
        ++uiRevision_;
        uiUploadRevision_ = NextAtlasRevision();
    }
    uiCurrentSlice_ = next;
    uiX_ = uiY_ = uiRowHeight_ = 0;
    return true;
}

bool GpuDrawBatch::AddUiBitmap(std::uint64_t id, const std::uint8_t* pixels, unsigned width, unsigned height,
                               unsigned stride, std::uint64_t revision) {
    if (!id || !pixels || !width || !height || width > UiAtlasWidth || height > UiAtlasHeight) return false;
    if (std::uint64_t(width) * 4 > stride) return false;
    auto found = images_.find(id);
    if (found != images_.end() && found->second.revision == revision) return true;
    // 容量测量：每次真正进入分配器的登记都计入需求字节（成功与失败都算），供图集 sizing 使用。
    // Capacity measurement: every registration that reaches the allocator counts toward the demand
    // bytes (successes and failures alike), which is what atlas sizing reads.
    uiDemandBytes_ += std::uint64_t(width) * height * 4;
    // 首次登记创建第 0 片；之后当前片装不下时由下面的 allocate 按需追加新切片。
    // The first registration creates slice 0; later growth is appended on demand by the allocate lambda below
    // when the current slice no longer fits the image.
    if (uiAtlas_.empty()) {
        // 分配失败按登记失败处理：异常不能穿过 Append 传播到 C API 调用方。
        // An allocation failure is handled as a failed registration: the exception must not propagate through
        // Append to the C API caller.
        try {
            uiAtlas_.resize(kUiSliceBytes);
        } catch (...) {
            return false;
        }
        uiSliceCount_ = 1;
        uiCurrentSlice_ = 0;
    }
    // 货架式分配：行内递增，行满换行；当前片纵向装不下时推进到下一片（按需创建），触顶才失败。
    // Shelf packing: advance within a row, wrap when full; advance to the next slice (created on demand) when
    // the image no longer fits vertically in the current slice, and fail only at the cap.
    const auto allocate = [&](Region& region, unsigned& slice) {
        if (uiX_ + width > UiAtlasWidth) {
            uiY_ += uiRowHeight_;
            uiX_ = 0;
            uiRowHeight_ = 0;
        }
        if (uiY_ + height > UiAtlasHeight && !AdvanceUiSlice()) return false;
        region = {uiX_, uiY_, width, height};
        slice = uiCurrentSlice_;
        uiX_ += width;
        uiRowHeight_ = (std::max)(uiRowHeight_, height);
        return true;
    };
    Region region{};
    unsigned slice = 0;
    if (!allocate(region, slice)) {
        // 只有切片数已触顶（UiAtlasMaxSlices）仍放不下才会走到这里：图集满了不能中帧清空重排，本帧早先
        // 发射的四边形把 uv 烘进实例里，清空会让它们采样被清零或重分配的空间（行背景消失、图像错位），登记表
        // 里的其他标识也会被连带驱逐。改为把重排挂起到下一帧 Begin()，本次登记失败，调用方只跳过这一条命令。
        // This path is reachable only when the slice count already hit the cap (UiAtlasMaxSlices) with no fit:
        // a full atlas must not be repacked mid-frame, because quads emitted earlier this frame have their uv
        // baked into the instances, and clearing would make them sample zeroed or reassigned space (vanished
        // row backgrounds, displaced images) while evicting every other live registration. Defer the repack to
        // the next Begin() and fail this registration so the caller skips just this command.
        uiRepackPending_ = true;
        // 日志按批次而非会话限次：每个批次第一次溢出必定可见，之后每 8 次带计数再报一次，
        // 计数本身始终通过 UiFullCount() 可查。
        // Logging is throttled per batch, not per session: each batch's first overflow is always
        // visible, every eighth failure is logged again with the count, and the counter itself is
        // always queryable through UiFullCount().
        ++uiFullCount_;
        if (!uiFullLogged_ || (uiFullCount_ % 8) == 0) {
            uiFullLogged_ = true;
            cmm::LogError("Crimson Mod Menu: the resident image atlas reached its slice cap on this batch; "
                          "the repack was deferred to the next frame boundary and images that did not fit were "
                          "skipped (failures on this batch: %u, demand %.2f MB, peak rows %u of %u, atlas "
                          "%ux%u in %u slices).", uiFullCount_,
                          double(uiDemandBytes_) / (1024.0 * 1024.0), uiPeakRows_, UiAtlasHeight,
                          UiAtlasWidth, UiAtlasHeight, uiSliceCount_);
        }
        return false;
    }
    uiPeakRows_ = (std::max)(uiPeakRows_, uiY_ + uiRowHeight_);
    // 像素写进所在切片的片内偏移：切片在向量中首尾相接，每片 kUiSliceBytes 字节。
    // Pixels are written at the slice's offset: slices sit back to back in the vector, kUiSliceBytes each.
    std::uint8_t* const sliceData = uiAtlas_.data() + size_t(slice) * kUiSliceBytes;
    for (unsigned y = 0; y < height; ++y)
        std::memcpy(sliceData + (size_t(region.y + y) * UiAtlasWidth + region.x) * 4,
                    pixels + size_t(y) * stride, size_t(width) * 4);
    images_[id] = CachedImage{region, slice, revision};
    ++uiRevision_;
    uiUploadRevision_ = NextAtlasRevision();
    return true;
}

void GpuDrawBatch::SetUiTexture(Instance& instance, const Region& region, const Rect& source) {
    const float x = float(region.x), y = float(region.y);
    const float w = float(region.width), h = float(region.height);
    // UV 在切片内归一化：每片独立的 0..1 空间，除数就是切片尺寸常量，加片不改变任何已有 UV。
    // UVs normalize inside the slice: every slice owns an independent 0..1 space, so the divisors are the
    // slice dimension constants and adding slices never changes any existing UV.
    auto& uv = instance.texture;
    uv[0] = (x + (std::max)(0.f, source.left)) / UiAtlasWidth;
    uv[1] = (y + (std::max)(0.f, source.top)) / UiAtlasHeight;
    uv[2] = (x + (std::min)(w, source.right)) / UiAtlasWidth;
    uv[3] = (y + (std::min)(h, source.bottom)) / UiAtlasHeight;

    // kind 6 用 color1 存储从源矩形到整张位图边缘纹素中心的偏移，保留裁剪与内边距。
    // For kind 6, color1 holds offsets from the source UVs to the first and last texel centers
    // of the whole bitmap. Clipped tiles and padded sprites keep their original sampling phase.
    instance.color1[0] = (x + 0.5f) / UiAtlasWidth - uv[0];
    instance.color1[1] = (y + 0.5f) / UiAtlasHeight - uv[1];
    instance.color1[2] = (x + w - 0.5f) / UiAtlasWidth - uv[2];
    instance.color1[3] = (y + h - 0.5f) / UiAtlasHeight - uv[3];
}

bool GpuDrawBatch::UiQuad(std::uint64_t id, float left, float top, float right, float bottom,
                          const Rect& source, CrimsonColorRGBA tint, const Rect& clip) {
    if (!std::isfinite(left) || !std::isfinite(top) || !std::isfinite(right) || !std::isfinite(bottom))
        return acceptedAll_ = false;
    if (right <= left || bottom <= top) return true;
    const auto found = images_.find(id);
    if (found == images_.end()) return false;
    if (instances_.size() >= MaxInstances) return acceptedAll_ = false;
    const std::size_t first = instances_.size();
    Instance instance{{left, top, right, bottom},
        {tint.r / 255.f, tint.g / 255.f, tint.b / 255.f, tint.a / 255.f},
        {6.f, 0.f, 0.f, 0.f},
        {},
        {clip.left, clip.top, clip.right, clip.bottom},
        {}};
    SetUiTexture(instance, found->second.region, source);
    // 位图实例指向所在切片：着色器按 float3(uv, slice) 采样图集数组。
    // The bitmap instance points at its slice: the shader samples the atlas array as float3(uv, slice).
    instance.sliceIndex = found->second.slice;
    // 混合模式随实例携带，落在参数块唯一空闲的第四个 float 上，实例布局不变。
    // The blend mode rides with the instance in the parameter block's only unused fourth float, so the layout
    // does not change.
    instance.params[3] = float(static_cast<std::uint32_t>(blend_));
    // 抗锯齿标记放在 gradientEnabled 的最高位，bit 0 的渐变语义不受影响。
    // The antialias flag rides in the top bit of gradientEnabled; bit 0's gradient meaning is unaffected.
    instance.gradientEnabled = aliased_ ? 0x80000000u : 0u;
    instances_.push_back(instance);
    ApplyClipState(first);
    return true;
}

// 旋转位图：四个角按真实位置给出，实例携带从角点出发的两条边向量，着色器据此前推与反解 uv。
// 贴图块与 UiQuad 完全一致，因此同一张位图在旋转前后取到同样的像素。
// A rotated bitmap takes its four real corners; the instance carries the two edge vectors from the corner, and the
// shader both places vertices and solves uv from them. The atlas block matches UiQuad exactly, so one bitmap reads
// the same texels before and after a rotation.
bool GpuDrawBatch::UiQuadCorners(std::uint64_t id, const Point& topLeft, const Point& topRight,
                                 const Point& bottomRight, const Point& bottomLeft, const Rect& source,
                                 CrimsonColorRGBA tint, const Rect& clip) {
    const Point* corners[4]{&topLeft, &topRight, &bottomRight, &bottomLeft};
    for (const Point* corner : corners)
        if (!std::isfinite(corner->x) || !std::isfinite(corner->y)) return acceptedAll_ = false;
    const auto found = images_.find(id);
    if (found == images_.end()) return false;
    // 退化四边形（零边或两边共线）覆盖不到像素，直接跳过。
    // A degenerate quad — a zero edge or two collinear edges — covers no pixels, so it is skipped.
    const float ux = topRight.x - topLeft.x, uy = topRight.y - topLeft.y;
    const float vx = bottomLeft.x - topLeft.x, vy = bottomLeft.y - topLeft.y;
    if (std::fabs(ux * vy - uy * vx) <= 1.0e-6f) return true;
    if (instances_.size() >= MaxInstances) return acceptedAll_ = false;
    const std::size_t first = instances_.size();
    // bounds 的左上角必须是四边形的原点角：着色器按 bounds.xy + u*basis.xy + v*basis.zw 摆顶点，
    // 写入包围框左上角会把整个平行四边形平移错位。右下角仍记录四角的包围框，供裁剪与统计使用。
    // bounds' top-left must be the quad's origin corner: the shader places vertices as
    // bounds.xy + u*basis.xy + v*basis.zw, and writing the bounding box's corner instead shifts the whole
    // parallelogram. The bottom-right stays the corner bounding box for clipping and bookkeeping.
    const float left = topLeft.x;
    const float top = topLeft.y;
    const float right = (std::max)((std::max)(topLeft.x, topRight.x), (std::max)(bottomRight.x, bottomLeft.x));
    const float bottom = (std::max)((std::max)(topLeft.y, topRight.y), (std::max)(bottomRight.y, bottomLeft.y));
    Instance instance{{left, top, right, bottom},
        {tint.r / 255.f, tint.g / 255.f, tint.b / 255.f, tint.a / 255.f},
        {6.f, 0.f, 0.f, 0.f},
        {},
        {clip.left, clip.top, clip.right, clip.bottom},
        {ux, uy, vx, vy}};
    SetUiTexture(instance, found->second.region, source);
    // 位图实例指向所在切片：着色器按 float3(uv, slice) 采样图集数组。
    // The bitmap instance points at its slice: the shader samples the atlas array as float3(uv, slice).
    instance.sliceIndex = found->second.slice;
    // 混合模式随实例携带，落在参数块唯一空闲的第四个 float 上，实例布局不变。
    // The blend mode rides with the instance in the parameter block's only unused fourth float, so the layout
    // does not change.
    instance.params[3] = float(static_cast<std::uint32_t>(blend_));
    // 抗锯齿标记放在 gradientEnabled 的最高位，bit 0 的渐变语义不受影响。
    // The antialias flag rides in the top bit of gradientEnabled; bit 0's gradient meaning is unaffected.
    instance.gradientEnabled = aliased_ ? 0x80000000u : 0u;
    instances_.push_back(instance);
    ApplyClipState(first);
    return true;
}

bool GpuDrawBatch::AddLayout(const TextLayout& layout, float originX, float originY, float scale,
                             CrimsonColorRGBA color, const Rect& clip, int decoration,
                             const FontStack* layoutFonts, float strokeAlpha, const TextStyleEx* ex, bool applyClip) {
    // Glyph indices are local to the faces that shaped this layout.
    const auto* faces = layoutFonts ? layoutFonts : fonts_;
    if (!faces || !layout.Valid()) return false;
    if (!std::isfinite(scale) || scale <= 0.f || scale > 16.f) return false;
    const float size = layout.Size() * scale;
    if (!std::isfinite(size) || size < 1.f || size > 512.f) return false;
    const std::size_t first = instances_.size();
    CrimsonDrawCommand clipCommand{};
    clipCommand.left = clip.left;
    clipCommand.top = clip.top;
    clipCommand.right = clip.right;
    clipCommand.bottom = clip.bottom;

    // 阴影与描边复用同一份排版，只改变核变体、偏移与颜色：阴影走九点模糊核，描边走最大覆盖率膨胀核。
    // ex 的加粗标记并进每个发射变体的位 31，使阴影/描边/正文轮廓一致。
    // Shadow and stroke reuse one layout and only change the kernel variant, offset and colour: the shadow takes
    // the nine-tap blur kernel, the stroke the max-coverage dilation kernel. The bold flag from ex rides in bit
    // 31 of every emitted variant, keeping the shadow/stroke/body outlines consistent.
    const unsigned boldFlag = (ex && ex->bold) ? kGlyphBoldFlag : 0u;
    const auto emit = [&](float offsetX, float offsetY, CrimsonColorRGBA tint, unsigned variant) {
        for (const auto& line : layout.Lines()) {
            const float baseline = originY + (line.top + line.baseline) * scale + offsetY;
            // 行级裁剪前置：整行包围盒与裁剪框不相交时跳过整行，不可见文本不再产生字形查询、
            // 栅格化与图集分配（长文本滚动时这是逐帧卡顿与图集耗尽的根因之一）。
            // Line-level cull moved ahead of glyph processing: lines whose bounds miss the clip rect are
            // skipped, so invisible text causes no glyph lookups, rasterization or atlas allocation
            // (one of the root causes of per-frame stalls and atlas exhaustion with long scrolled text).
            const float cullMargin = size + 4.0f;
            const float lineTop = originY + line.top * scale + offsetY;
            const float lineBottom = originY + (line.top + line.height) * scale + offsetY;
            const float lineLeft = originX + line.x * scale + offsetX;
            if (lineBottom + cullMargin < clip.top || lineTop - cullMargin > clip.bottom ||
                lineLeft + line.width * scale + cullMargin < clip.left || lineLeft - cullMargin > clip.right) continue;
            for (const auto& placed : line.glyphs) {
                // 字形级水平裁剪同样前置到 GlyphFor 之前：按笔位置加保守边距拒绝水平方向
                // 不可见的字形；垂直方向由上面的行级裁剪覆盖。
                // Glyph-level horizontal cull also precedes GlyphFor: reject glyphs outside the clip
                // horizontally by pen position plus a conservative margin; vertical coverage comes from
                // the line-level cull above.
                const float penX = originX + (line.x + placed.x) * scale + offsetX;
                const float glyphMargin = size * 2.0f + 4.0f;
                if (penX + placed.advance * scale + glyphMargin < clip.left ||
                    penX - glyphMargin > clip.right) continue;
                NativeFont* face = faces->Font(placed.font);
                if (!face) continue;
                const CachedGlyph* cached = nullptr;
                bool hardFallback = false;
                if (!GlyphFor(face, placed.index, size, scale, variant, cached, hardFallback)) return false;
                if (!cached) continue;
                const auto& region = cached->region;
                // 装饰核不可用时的旧口径回退：阴影画硬偏移实心字，描边画四向拷贝（偏移按半径缩放）。
                // Legacy fallback when the decoration kernel is unavailable: a solid hard-offset glyph for the
                // shadow, four copies for the stroke with offsets scaled by the radius.
                static constexpr float kHardStroke[4][2] = {{-1.0f, 0.0f}, {1.0f, 0.0f}, {0.0f, -1.0f}, {0.0f, 1.0f}};
                const unsigned kernel = variant & kGlyphKernelMask;
                const unsigned radius = kernel == kGlyphStrokeDilate
                    ? std::max(1u, (variant >> kGlyphStrokeRadiusShift) & kGlyphKernelMask)
                    : 1u;
                const unsigned copies = hardFallback && kernel == kGlyphStrokeDilate ? 4u : 1u;
                for (unsigned copy = 0; copy < copies; ++copy) {
                    const float extraX = copies == 4u ? kHardStroke[copy][0] * float(radius) : 0.0f;
                    const float extraY = copies == 4u ? kHardStroke[copy][1] * float(radius) : 0.0f;
                    // 与 TextLine 相同的像素对齐：小数设备坐标 + 线性采样会让字形发虚。
                    // Same pixel alignment as TextLine: fractional device coordinates plus linear sampling blur
                    // the glyph.
                    const float glyphX = std::floor(originX + (line.x + placed.x) * scale + float(cached->left) + offsetX + extraX + 0.5f);
                    const float glyphY = std::floor(baseline + placed.y - float(cached->top) + extraY + 0.5f);
                    if (glyphX >= clip.right || glyphY >= clip.bottom ||
                        glyphX + float(region.width) <= clip.left || glyphY + float(region.height) <= clip.top) continue;
                    if (instances_.size() >= MaxInstances) return false;
                    Quad(glyphX, glyphY, glyphX + float(region.width), glyphY + float(region.height),
                         tint, 4, 0, 0, &region, &clipCommand);
                }
            }
        }
        return true;
    };

    // 装饰位：1 阴影、2 描边、4 仅阴影；按阴影、描边、正文的次序绘制。
    // Decoration bits: 1 shadow, 2 stroke, 4 shadow only; drawn as shadow, stroke, body.
    const CrimsonColorRGBA shadow{24, 24, 24, color.a};
    // 阴影在位 1（阴影加正文）或位 4（仅阴影）时发射。只看位 1 会让装饰 4 在提前返回前什么都不发射，
    // 调用方因此静默丢失整层阴影；位 4 与位 1 组合（5）与单独位 4 相同，仍是仅阴影。
    // The shadow emits for bit 1 (shadow plus body) or bit 4 (shadow only). Gating on bit 1 alone made
    // decoration 4 emit nothing before the early return, silently dropping the caller's whole shadow layer;
    // bit 4 combined with bit 1 (5) behaves exactly like bit 4 alone, still shadow only.
    // [GameCSS] cdcommon_font.css:6 text-shadow: 2px 2px 1px #181818：偏移 2 个逻辑像素、模糊采样间距 1 个
    // 逻辑像素，按设备像素缩放；[GameDXIL] font.dxil.txt:1570-1632 的九点核按整行执行（AddLayoutShadow），
    // 相邻字形阴影的重叠区在覆盖率域相加后只合成一次，与迁移前整段位图口径一致。
    // [GameCSS] cdcommon_font.css:6 text-shadow: 2px 2px 1px #181818: a 2-logical-pixel offset and a
    // 1-logical-pixel blur sampling distance, both scaled to device pixels; the nine-tap kernel of
    // [GameDXIL] font.dxil.txt:1570-1632 runs once per line (AddLayoutShadow), so overlaps of adjacent
    // glyph shadows are summed in the coverage domain and composited once, matching the pre-migration
    // whole-string bitmap.
    if ((decoration & 5) && !AddLayoutShadow(layout, faces, originX, originY, scale, size, boldFlag, shadow, clipCommand)) return false;
    if (decoration & 4) { if (applyClip) ApplyClipState(first); return true; }
    // [GameCSS] templatecommon.css:366 的 1px 描边：[GameDXIL] font.dxil.txt:747-825 的九邻域最大覆盖率膨胀核，
    // 半径固定 1 个设备像素、不平移；strokeAlpha 可配置，0 表示不描边。半径现在显式编码进 variant 位 8..15。
    // [GameCSS] templatecommon.css:366 1px stroke: the nine-neighbour max-coverage dilation kernel of
    // [GameDXIL] font.dxil.txt:747-825, a fixed one-device-pixel radius without translation; strokeAlpha is
    // configurable and 0 disables the stroke. The radius is now encoded explicitly in variant bits 8..15.
    if ((decoration & 2) && std::isfinite(strokeAlpha) && strokeAlpha > 0.0f) {
        const auto alpha = static_cast<std::uint8_t>(std::clamp(std::lround(strokeAlpha * 255.0f), 0L, 255L));
        const CrimsonColorRGBA stroke{0, 0, 0, alpha};
        if (!emit(0.0f, 0.0f, stroke, kGlyphStrokeDilate | (1u << kGlyphStrokeRadiusShift) | boldFlag)) return false;
    }
    // API 描边（CrimsonDrawTextParams.stroke_width/stroke_color）：在填充之外追加一层指定颜色的膨胀描边。
    // 宽度按绘制变换缩放到设备像素后向上取整为半径，最小 1px、上限 kGlyphMaxStrokeRadius；
    // 与 decoration 位 2 的内部描边独立，两者同时成立时叠加发射。
    // API stroke (CrimsonDrawTextParams.stroke_width/stroke_color): a dilation stroke in the requested color,
    // appended in addition to the fill. The width scales to device pixels by the draw transform and rounds up to
    // the radius, minimum 1px, capped at kGlyphMaxStrokeRadius; it is independent of the decoration-bit-2
    // internal stroke, and both emit additively when both are active.
    if (ex && std::isfinite(ex->strokeWidth) && ex->strokeWidth > 0.0f) {
        const float deviceWidth = ex->strokeWidth * scale;
        const unsigned radius = static_cast<unsigned>(std::lround(std::ceil(
            std::clamp(deviceWidth, 1.0f, static_cast<float>(kGlyphMaxStrokeRadius)))));
        if (!emit(0.0f, 0.0f, ex->strokeColor,
                  kGlyphStrokeDilate | (radius << kGlyphStrokeRadiusShift) | boldFlag)) return false;
    }
    if (!emit(0.0f, 0.0f, color, kGlyphPlain | boldFlag)) return false;
    if (applyClip) ApplyClipState(first);
    return true;
}

bool GpuDraw11::Initialize(ID3D11Device* device) {
    if (!device || Ready() || device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) return false;
    ComPtr<ID3DBlob> vertex, pixel;
    if (!DrawShaders(vertex, pixel)) return false;
    GpuDraw11 ready;
    ready.device_ = device;
    ready.threadingCapsKnown_ = SUCCEEDED(device->CheckFeatureSupport(
        D3D11_FEATURE_THREADING, &ready.threadingCaps_, sizeof(ready.threadingCaps_)));
    if (FAILED(device->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), nullptr, &ready.vs_)) ||
        FAILED(device->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr, &ready.ps_))) return false;
    D3D11_BUFFER_DESC buffer{};
    D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = DXGI_FORMAT_UNKNOWN;
    srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    D3D11_BUFFER_DESC structured{};
    structured.ByteWidth = sizeof(GpuDrawBatch::ClipDescriptor) * CRIMSON_DRAW_MAX_COMMANDS;
    structured.Usage = D3D11_USAGE_DYNAMIC;
    structured.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    structured.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    structured.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    structured.StructureByteStride = sizeof(GpuDrawBatch::ClipDescriptor);
    if (FAILED(device->CreateBuffer(&structured, nullptr, &ready.clipDescriptors_))) return false;
    srv = {};
    srv.Format = DXGI_FORMAT_UNKNOWN;
    srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    srv.Buffer.NumElements = CRIMSON_DRAW_MAX_COMMANDS;
    if (FAILED(device->CreateShaderResourceView(ready.clipDescriptors_.Get(), &srv,
                                                &ready.clipDescriptorsSrv_))) return false;
    structured.ByteWidth = sizeof(Point) * GpuDrawBatch::MaxClipPathVertices;
    structured.StructureByteStride = sizeof(Point);
    if (FAILED(device->CreateBuffer(&structured, nullptr, &ready.clipPathVertices_))) return false;
    srv = {};
    srv.Format = DXGI_FORMAT_UNKNOWN;
    srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    srv.Buffer.NumElements = GpuDrawBatch::MaxClipPathVertices;
    if (FAILED(device->CreateShaderResourceView(ready.clipPathVertices_.Get(), &srv,
                                                &ready.clipPathVerticesSrv_))) return false;
    buffer = {};
    buffer.ByteWidth = 16;
    buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(device->CreateBuffer(&buffer, nullptr, &ready.constants_))) return false;
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device->CreateSamplerState(&sampler, &ready.sampler_))) return false;
    // 十五种混合模式：颜色与 alpha 使用同一组运算，全部按预乘 alpha 计算。
    // 加色刻意让 alpha 也相加，发光才会在透明目标上留下痕迹；
    // 挖孔、模板与模板内绘制把源项置零或改用目标 alpha，因此不需要读取目标的着色器分支。
    // Fifteen blend modes with colour and alpha sharing one op, all on premultiplied alpha. Add deliberately
    // accumulates alpha too so a glow leaves a trace on a transparent target, while the cut-out, stencil and
    // draw-inside-stencil modes zero the source term or switch to destination alpha, so no shader branch has
    // to read the destination.
    struct BlendPair {
        D3D11_BLEND source, destination, sourceAlpha, destinationAlpha;
    };
    static const BlendPair kModes[kBlendModeCount] = {
        {D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA},
        {D3D11_BLEND_DEST_COLOR, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA},
        {D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_COLOR, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA},
        {D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_ONE},
        {D3D11_BLEND_ZERO, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_ZERO, D3D11_BLEND_INV_SRC_ALPHA},
        {D3D11_BLEND_ZERO, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_ZERO, D3D11_BLEND_SRC_ALPHA},
        {D3D11_BLEND_DEST_ALPHA, D3D11_BLEND_ZERO, D3D11_BLEND_DEST_ALPHA, D3D11_BLEND_ZERO},
        {D3D11_BLEND_ZERO, D3D11_BLEND_ZERO, D3D11_BLEND_ZERO, D3D11_BLEND_ZERO},
        {D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_ZERO},
        {D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_ONE},
        {D3D11_BLEND_INV_DEST_ALPHA, D3D11_BLEND_ONE, D3D11_BLEND_INV_DEST_ALPHA, D3D11_BLEND_ONE},
        {D3D11_BLEND_INV_DEST_ALPHA, D3D11_BLEND_ZERO, D3D11_BLEND_INV_DEST_ALPHA, D3D11_BLEND_ZERO},
        {D3D11_BLEND_DEST_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_DEST_ALPHA, D3D11_BLEND_INV_SRC_ALPHA},
        {D3D11_BLEND_INV_DEST_ALPHA, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_DEST_ALPHA, D3D11_BLEND_SRC_ALPHA},
        {D3D11_BLEND_INV_DEST_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_INV_DEST_ALPHA, D3D11_BLEND_INV_SRC_ALPHA}};
    for (unsigned i = 0; i < kBlendModeCount; ++i) {
        D3D11_BLEND_DESC blend{};
        blend.RenderTarget[0] = {TRUE, kModes[i].source, kModes[i].destination, D3D11_BLEND_OP_ADD,
            kModes[i].sourceAlpha, kModes[i].destinationAlpha, D3D11_BLEND_OP_ADD,
            D3D11_COLOR_WRITE_ENABLE_ALL};
        if (FAILED(device->CreateBlendState(&blend, &ready.blends_[i]))) return false;
    }
    // 覆盖状态：滤镜通行的内部重写步骤关闭混合，直接写目标区域。
    // Overwrite state: a filter pass's internal rewrite step disables blending and writes its region directly.
    D3D11_BLEND_DESC overwrite{};
    overwrite.RenderTarget[0] = {TRUE, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD,
        D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
    if (FAILED(device->CreateBlendState(&overwrite, &ready.overwrite_))) return false;
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    if (FAILED(device->CreateRasterizerState(&raster, &ready.raster_))) return false;
    raster.ScissorEnable = TRUE;
    if (FAILED(device->CreateRasterizerState(&raster, &ready.scissoredRaster_))) return false;
    // 滤镜通行需要的着色器、常量缓冲与镜像采样器；与 D3D12 共用同一份 HLSL 源码，因此两边编译的是同一个程序。
    // 这些资源此前只在 FilterPass 里被使用、从未创建，D3D11 的滤镜链因此从未真正执行过。
    // The shaders, constant buffer and mirror sampler the filter passes need, compiled from the same HLSL
    // source the D3D12 path uses. These were only ever read in FilterPass and never created, so the D3D11
    // filter chain had never actually run.
    ComPtr<ID3DBlob> filterVertex, filterPixel;
    if (!FilterShaders(filterVertex, filterPixel)) return false;
    if (FAILED(device->CreateVertexShader(filterVertex->GetBufferPointer(), filterVertex->GetBufferSize(),
                                          nullptr, &ready.filterVs_)) ||
        FAILED(device->CreatePixelShader(filterPixel->GetBufferPointer(), filterPixel->GetBufferSize(),
                                         nullptr, &ready.filterPs_))) return false;
    D3D11_BUFFER_DESC filterBuffer{};
    filterBuffer.ByteWidth = sizeof(FilterConstants);
    filterBuffer.Usage = D3D11_USAGE_DEFAULT;
    filterBuffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(device->CreateBuffer(&filterBuffer, nullptr, &ready.filterConstants_))) return false;
    D3D11_SAMPLER_DESC mirror{};
    mirror.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    mirror.AddressU = mirror.AddressV = mirror.AddressW = D3D11_TEXTURE_ADDRESS_MIRROR;
    mirror.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
    mirror.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device->CreateSamplerState(&mirror, &ready.mirrorSampler_))) return false;
    D3D11_SAMPLER_DESC wrap = mirror;
    wrap.AddressU = wrap.AddressV = wrap.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    if (FAILED(device->CreateSamplerState(&wrap, &ready.wrapSampler_))) return false;
    *this = std::move(ready);
    return true;
}

bool GpuDraw11::EnsureAtlas() {
    if (atlasSrv_) return true;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = GpuDrawBatch::AtlasWidth;
    desc.Height = GpuDrawBatch::AtlasHeight;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> atlas;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &atlas)) ||
        FAILED(device_->CreateShaderResourceView(atlas.Get(), nullptr, &atlasSrv_))) return false;
    atlas_ = std::move(atlas);
    return true;
}

bool GpuDraw11::EnsureUiAtlas(unsigned slices) {
    // 空批次也保证至少 1 片：采样槽 t5 始终绑定有效的数组视图。
    // Even an empty batch guarantees at least 1 slice, so sample slot t5 always binds a valid array view.
    const unsigned arraySlices = slices ? slices : 1;
    if (uiAtlasSrv_) {
        D3D11_TEXTURE2D_DESC existing{};
        uiAtlas_->GetDesc(&existing);
        if (existing.ArraySize == arraySlices) return true;
        // 加片让切片数变大：重建纹理数组与视图。D3D11 运行时会为仍在飞的提交保留旧资源引用，这里直接
        // 释放旧纹理是安全的；内容版本已随加片推进，随后逐片整体重传。
        // Adding slices raised the slice count: rebuild the texture array and view. The D3D11 runtime keeps
        // references for submissions still in flight, so releasing the old texture here is safe; the content
        // revision already advanced with the growth, so every slice is re-sent right after.
        uiAtlasSrv_.Reset();
        uiAtlas_.Reset();
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = GpuDrawBatch::UiAtlasWidth;
    desc.Height = GpuDrawBatch::UiAtlasHeight;
    desc.MipLevels = 1;
    desc.ArraySize = arraySlices;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> atlas;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &atlas))) return false;
    D3D11_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    view.Texture2DArray.MostDetailedMip = 0;
    view.Texture2DArray.MipLevels = 1;
    view.Texture2DArray.FirstArraySlice = 0;
    view.Texture2DArray.ArraySize = arraySlices;
    if (FAILED(device_->CreateShaderResourceView(atlas.Get(), &view, &uiAtlasSrv_))) return false;
    uiAtlas_ = std::move(atlas);
    return true;
}

bool GpuDraw11::EnsureFilterTarget(unsigned depth, unsigned slot, unsigned width, unsigned height,
                                   DXGI_FORMAT format) {
    if (slot > 1 || depth >= CRIMSON_MAX_LAYER_DEPTH) return false;
    auto& targets = filterTargets_[slot];
    if (targets.size() < CRIMSON_MAX_LAYER_DEPTH) targets.resize(CRIMSON_MAX_LAYER_DEPTH);
    auto& target = targets[depth];
    if (target.texture && target.width == width && target.height == height && target.format == format) return true;
    target = {};
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &texture)) ||
        FAILED(device_->CreateRenderTargetView(texture.Get(), nullptr, &target.rtv)) ||
        FAILED(device_->CreateShaderResourceView(texture.Get(), nullptr, &target.srv))) return false;
    target.width = width;
    target.height = height;
    target.format = format;
    target.texture = std::move(texture);
    return true;
}

// 一遍滤镜：先解绑采样槽、清空目标区域，再用普通预乘混合写入。
// 清空后叠加与直接覆盖等价，因此既不需要额外的混合状态，也不会把上一帧的残留混进来。
// One filter pass: unbind the sample slot, clear the destination region, then write with ordinary
// premultiplied blending. Over a cleared target that is equivalent to an overwrite, so no extra blend state
// is needed and no previous frame's leftovers mix in.
bool GpuDraw11::FilterPass(ID3D11DeviceContext* context, ID3D11RenderTargetView* destination,
                           ID3D11ShaderResourceView* source, const FilterConstants& constants,
                           const D3D11_RECT& region, FilterMode mode, bool blend) {
    if (!context || !destination || !source) return false;
    ID3D11ShaderResourceView* none[2]{};
    context->PSSetShaderResources(0, 2, none);
    context->OMSetRenderTargets(1, &destination, nullptr);
    // 内部重写步骤关闭混合，直接覆盖目标区域；投影步骤按预乘 alpha 叠在父目标上。
    // Internal rewrite steps disable blending and overwrite the region; the shadow step blends over the parent
    // target with premultiplied alpha.
    context->OMSetBlendState(blend ? blends_[0].Get() : overwrite_.Get(), nullptr, UINT_MAX);
    context->RSSetState(raster_.Get());
    const D3D11_VIEWPORT viewport{static_cast<float>(region.left), static_cast<float>(region.top),
        static_cast<float>(region.right - region.left), static_cast<float>(region.bottom - region.top), 0.f, 1.f};
    context->RSSetViewports(1, &viewport);
    context->UpdateSubresource(filterConstants_.Get(), 0, nullptr, &constants, 0, 0);
    auto* constantsBuffer = filterConstants_.Get();
    (void)mode;
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(filterVs_.Get(), nullptr, 0);
    context->VSSetConstantBuffers(0, 1, &constantsBuffer);
    context->PSSetShader(filterPs_.Get(), nullptr, 0);
    context->PSSetConstantBuffers(0, 1, &constantsBuffer);
    ID3D11ShaderResourceView* resources[1]{source};
    context->PSSetShaderResources(0, 1, resources);
    ID3D11SamplerState* samplers[3]{sampler_.Get(), mirrorSampler_.Get(), wrapSampler_.Get()};
    context->PSSetSamplers(0, 3, samplers);
    context->Draw(3, 0);
    context->PSSetShaderResources(0, 1, none);
    return true;
}

// 层的滤镜链：有效区域取层范围与设备边界相交，按 3 sigma 与投影偏移膨胀；
// 模糊在两遍可分离通行里完成，步数由质量旋钮决定。
// A layer's filter chain: the effective region is the layer bounds intersected with the device bounds and
// inflated by 3 sigma plus the shadow offset; the blur runs as two separable passes whose tap count comes from
// the quality knob.
bool GpuDraw11::ApplyLayerFilters(ID3D11DeviceContext* context, unsigned depth,
                                  const GpuDrawBatch::LayerOperation& layer, unsigned width, unsigned height,
                                  DXGI_FORMAT format, ID3D11RenderTargetView* destination) {
    if (!layer.layer.filter_count || depth >= layerTargets_.size() || !layerTargets_[depth].texture) return true;
    const unsigned count = layer.layer.filter_count < layer.filters.size()
        ? layer.layer.filter_count : static_cast<unsigned>(layer.filters.size());
    if (!count) return true;
    float sigma = 0.f, offsetX = 0.f, offsetY = 0.f;
    unsigned taps = 0;
    bool blur = false;
    for (unsigned i = 0; i < count; ++i) {
        const auto& filter = layer.filters[i];
        if (filter.kind == CRIMSON_LAYER_BLUR || filter.kind == CRIMSON_LAYER_SHADOW) {
            sigma = (std::max)(sigma, filter.radius * 0.5f);
            const float quality = std::clamp(filter.quality, 0.f, 1.f);
            taps = (std::max)(taps, (std::min)(2u + static_cast<unsigned>(std::lround(quality * 10.f)), 16u));
            blur = blur || filter.kind == CRIMSON_LAYER_BLUR;
        }
        if (filter.kind == CRIMSON_LAYER_SHADOW) {
            offsetX = (std::max)(offsetX, std::fabs(filter.offset[0]));
            offsetY = (std::max)(offsetY, std::fabs(filter.offset[1]));
        }
    }
    // 膨胀与裁剪：范围与设备边界相交，再按 3 sigma 与投影偏移扩张。
    // Inflation and clamping: the bounds intersect the device bounds and then grow by 3 sigma plus the offset.
    float left = (std::max)(layer.layer.left - (3.f * sigma + offsetX + 1.f), 0.f);
    float top = (std::max)(layer.layer.top - (3.f * sigma + offsetY + 1.f), 0.f);
    float right = (std::min)(layer.layer.right + 3.f * sigma + offsetX + 1.f, float(width));
    float bottom = (std::min)(layer.layer.bottom + 3.f * sigma + offsetY + 1.f, float(height));
    if (right <= left || bottom <= top) return true;
    const D3D11_RECT region{static_cast<LONG>(std::floor(left)), static_cast<LONG>(std::floor(top)),
        static_cast<LONG>(std::ceil(right)), static_cast<LONG>(std::ceil(bottom))};
    auto& layerTarget = layerTargets_[depth];
    if (!EnsureFilterTarget(depth, 0, width, height, format) ||
        !EnsureFilterTarget(depth, 1, width, height, format)) return false;
    // 通行常量：目标与源区域取同一块有效区域，纹理尺寸取整张目标，因此任何矩形都能复用同一段着色器。
    // Pass constants: destination and source share the effective region and the texture sizes are the whole
    // target, so any rectangle reuses the same shader body.
    FilterConstants constants{};
    constants.dst[0] = constants.src[0] = float(region.left);
    constants.dst[1] = constants.src[1] = float(region.top);
    constants.dst[2] = constants.src[2] = float(region.right - region.left);
    constants.dst[3] = constants.src[3] = float(region.bottom - region.top);
    constants.size[0] = constants.size[2] = float(width);
    constants.size[1] = constants.size[3] = float(height);
    constants.params[1] = float(taps);
    constants.params[2] = sigma;
    // 一次可分离模糊：水平写暂存 0，垂直写回 inpaintTarget（调用方给出目标）。
    // One separable blur: horizontal into scratch 0 and vertical back into the caller's destination surface.
    const auto blurInto = [&](ID3D11ShaderResourceView* source, ID3D11RenderTargetView* horizontal,
                              ID3D11ShaderResourceView* horizontalSrv, ID3D11RenderTargetView* vertical) {
        FilterConstants h = constants;
        h.params[0] = float(static_cast<unsigned>(FilterMode::Blur));
        h.dir[0] = 1.f;
        h.dir[1] = 0.f;
        if (!FilterPass(context, horizontal, source, h, region, FilterMode::Blur, false)) return false;
        FilterConstants v = constants;
        v.params[0] = float(static_cast<unsigned>(FilterMode::Blur));
        v.dir[0] = 0.f;
        v.dir[1] = 1.f;
        return FilterPass(context, vertical, horizontalSrv, v, region, FilterMode::Blur, false);
    };
    // 一条颜色矩阵通行：先分级进暂存 0，再原样拷回层表面，因为读写的永远是两张不同表面。
    // One colour-matrix pass: grade into scratch 0 and copy back into the layer surface, since source and
    // destination always stay two different surfaces.
    const auto gradeLayer = [&](const float* matrix, float amount) {
        FilterConstants graded = constants;
        graded.params[0] = float(static_cast<unsigned>(FilterMode::Grade));
        // params.w 是 matrix_amount：直通色与分级色按它混合，0 表示完全不改色。
        // params.w is matrix_amount, blending the straight and graded colour; 0 leaves it unchanged.
        graded.params[3] = amount;
        for (unsigned row = 0; row < 5; ++row)
            for (unsigned column = 0; column < 4; ++column) graded.matrix[row][column] = matrix[row * 4 + column];
        if (!FilterPass(context, filterTargets_[0][depth].rtv.Get(), layerTarget.srv.Get(), graded, region,
                        FilterMode::Grade, false)) return false;
        FilterConstants copy{};
        copy.dst[0] = copy.src[0] = constants.dst[0];
        copy.dst[1] = copy.src[1] = constants.dst[1];
        copy.dst[2] = copy.src[2] = constants.dst[2];
        copy.dst[3] = copy.src[3] = constants.dst[3];
        copy.size[0] = copy.size[2] = constants.size[0];
        copy.size[1] = copy.size[3] = constants.size[1];
        copy.params[0] = float(static_cast<unsigned>(FilterMode::Grade));
        copy.params[3] = 1.f;
        for (unsigned i = 0; i < 4; ++i) copy.matrix[i][i] = 1.f;
        return FilterPass(context, layerTarget.rtv.Get(), filterTargets_[0][depth].srv.Get(), copy, region,
                          FilterMode::Grade, false);
    };
    // 一条噪点通行：与颜色矩阵同样的往返——先把噪点叠加进暂存 0，再原样拷回层表面。
    // params.w 承载强度（0 到 1），dir.z 承载种子，保证同一种子同一像素结果一致。
    // One noise pass: the same round-trip as the colour matrix — add noise into scratch 0, then copy back
    // into the layer surface. params.w carries the strength (0 to 1) and dir.z the seed, so the same seed
    // at the same pixel always produces the same result.
    const auto noiseLayer = [&](float amount, std::uint32_t seed) {
        FilterConstants noisy = constants;
        noisy.params[0] = float(static_cast<unsigned>(FilterMode::Noise));
        noisy.params[3] = std::clamp(amount, 0.f, 1.f);
        noisy.dir[2] = float(seed);
        if (!FilterPass(context, filterTargets_[0][depth].rtv.Get(), layerTarget.srv.Get(), noisy, region,
                        FilterMode::Noise, false)) return false;
        FilterConstants copy{};
        copy.dst[0] = copy.src[0] = constants.dst[0];
        copy.dst[1] = copy.src[1] = constants.dst[1];
        copy.dst[2] = copy.src[2] = constants.dst[2];
        copy.dst[3] = copy.src[3] = constants.dst[3];
        copy.size[0] = copy.size[2] = constants.size[0];
        copy.size[1] = copy.size[3] = constants.size[1];
        copy.params[0] = float(static_cast<unsigned>(FilterMode::Grade));
        copy.params[3] = 1.f;
        for (unsigned i = 0; i < 4; ++i) copy.matrix[i][i] = 1.f;
        return FilterPass(context, layerTarget.rtv.Get(), filterTargets_[0][depth].srv.Get(), copy, region,
                          FilterMode::Grade, false);
    };
    // 按滤镜链的声明次序执行：模糊作用在层内容上，投影用同一段模糊的 alpha 落在父目标上，
    // 因此它自然位于随后的合成之下；颜色矩阵与着色最后修正层内容。
    // Run the chain in its declared order: the blur works on the layer content, the shadow paints the same
    // blurred alpha into the parent target so it lands beneath the later composite, and the colour matrix and
    // tint finally grade the layer content.
    for (unsigned i = 0; i < count; ++i) {
        const auto& filter = layer.filters[i];
        // 每条滤镜自己的边缘模式写进 offset.z，通行拷贝常量时一并继承。
        // Each filter's own edge mode goes into offset.z; the passes copy the constants and inherit it.
        constants.offset[2] = float(filter.edge);
        if (filter.kind == CRIMSON_LAYER_BLUR) {
            if (sigma <= 0.01f) continue;
            if (!blurInto(layerTarget.srv.Get(), filterTargets_[0][depth].rtv.Get(),
                          filterTargets_[0][depth].srv.Get(), layerTarget.rtv.Get())) return false;
        } else if (filter.kind == CRIMSON_LAYER_SHADOW) {
            if (sigma <= 0.01f) continue;
            // 投影：先把（可能已经模糊的）层内容再模糊两遍到暂存 1，再把 tint 化的 alpha 画进父目标。
            // Shadow: blur the (possibly already blurred) layer content into scratch 1 and paint the tinted
            // alpha into the parent target.
            if (!EnsureFilterTarget(depth, 1, width, height, format)) return false;
            if (!blurInto(layerTarget.srv.Get(), filterTargets_[0][depth].rtv.Get(),
                          filterTargets_[0][depth].srv.Get(), filterTargets_[1][depth].rtv.Get())) return false;
            FilterConstants shadow = constants;
            shadow.params[0] = float(static_cast<unsigned>(FilterMode::Shadow));
            shadow.offset[0] = filter.offset[0];
            shadow.offset[1] = filter.offset[1];
            // CrimsonColorRGBA 的分量是 0..255，着色器按 0..1 直通 alpha 使用，这里与宿主其他颜色路径一样除以 255 归一化。
            // CrimsonColorRGBA channels are 0..255 while the shader consumes 0..1 straight alpha, so normalize by
            // 255 here like every other colour path in the host.
            const float alpha = std::clamp(filter.color.a / 255.f * (1.f + filter.spread), 0.f, 1.f);
            shadow.tint[0] = filter.color.r / 255.f;
            shadow.tint[1] = filter.color.g / 255.f;
            shadow.tint[2] = filter.color.b / 255.f;
            shadow.tint[3] = alpha;
            if (!FilterPass(context, destination, filterTargets_[1][depth].srv.Get(), shadow, region,
                            FilterMode::Shadow, true)) return false;
        } else if (filter.kind == CRIMSON_LAYER_COLOR_MATRIX) {
            if (!gradeLayer(filter.matrix, std::clamp(filter.matrix_amount, 0.f, 1.f))) return false;
        } else if (filter.kind == CRIMSON_LAYER_TINT) {
            // 着色折进同一份颜色矩阵：按颜色缩放前三个颜色列。分量是 0..255，先除以 255 归一化到 0..1 乘子。
            // Tint folds into the same colour matrix by scaling the first three colour columns. The channels are
            // 0..255, so divide by 255 first to normalize them into 0..1 multipliers.
            float tint[20]{};
            tint[0] = filter.color.r / 255.f;
            tint[5] = filter.color.g / 255.f;
            tint[10] = filter.color.b / 255.f;
            tint[15] = filter.color.a / 255.f;
            if (!gradeLayer(tint, 1.f)) return false;
        } else if (filter.kind == CRIMSON_LAYER_NOISE) {
            if (!noiseLayer(filter.amount, filter.seed)) return false;
        }
    }
    (void)blur;
    return true;
}

bool GpuDraw11::EnsureLayerTarget(unsigned depth, unsigned width, unsigned height, DXGI_FORMAT format) {
    if (depth >= CRIMSON_MAX_LAYER_DEPTH || !width || !height) return false;
    if (format == DXGI_FORMAT_UNKNOWN) format = DXGI_FORMAT_B8G8R8A8_UNORM;
    if (layerTargets_.size() < CRIMSON_MAX_LAYER_DEPTH) layerTargets_.resize(CRIMSON_MAX_LAYER_DEPTH);
    auto& target = layerTargets_[depth];
    if (target.texture && target.width == width && target.height == height && target.format == format) return true;
    target = {};
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &target.texture)) ||
        FAILED(device_->CreateRenderTargetView(target.texture.Get(), nullptr, &target.rtv)) ||
        FAILED(device_->CreateShaderResourceView(target.texture.Get(), nullptr, &target.srv))) {
        target = {};
        return false;
    }
    target.width = width;
    target.height = height;
    target.format = format;
    return true;
}

// 采样折算的实现见头文件声明处的说明；两个后端与无头光栅器共用这一份定义。
// The implementation of the sampling fixup; see the header declaration for the contract. Both backends and
// the headless rasterizer share this one definition.
bool FixupSurfaceRegionInstance(GpuDrawBatch::Instance& instance, const Rect& source, unsigned surfaceWidth,
                                unsigned surfaceHeight) {
    if (!surfaceWidth || !surfaceHeight) return false;
    float left = source.left, top = source.top, right = source.right, bottom = source.bottom;
    if (!(right > left) || !(bottom > top)) {
        left = 0.0f;
        top = 0.0f;
        right = float(surfaceWidth);
        bottom = float(surfaceHeight);
    }
    left = std::clamp(left, 0.0f, float(surfaceWidth));
    top = std::clamp(top, 0.0f, float(surfaceHeight));
    right = std::clamp(right, 0.0f, float(surfaceWidth));
    bottom = std::clamp(bottom, 0.0f, float(surfaceHeight));
    if (!(right > left) || !(bottom > top)) return false;
    instance.texture[0] = left / float(surfaceWidth);
    instance.texture[1] = top / float(surfaceHeight);
    instance.texture[2] = right / float(surfaceWidth);
    instance.texture[3] = bottom / float(surfaceHeight);
    instance.color1[0] = 0.5f / float(surfaceWidth) - instance.texture[0];
    instance.color1[1] = 0.5f / float(surfaceHeight) - instance.texture[1];
    instance.color1[2] = (float(surfaceWidth) - 0.5f) / float(surfaceWidth) - instance.texture[2];
    instance.color1[3] = (float(surfaceHeight) - 0.5f) / float(surfaceHeight) - instance.texture[3];
    return true;
}

bool GpuDraw11::EnsureSurfaceTarget(const std::string& name, unsigned width, unsigned height,
                                     DXGI_FORMAT format) {
    if (name.empty() || !width || !height) return false;
    if (format == DXGI_FORMAT_UNKNOWN) format = DXGI_FORMAT_B8G8R8A8_UNORM;
    auto& target = surfaceTargets_[name];
    if (target.texture && target.width == width && target.height == height && target.format == format)
        return true;
    target = {};
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &target.texture)) ||
        FAILED(device_->CreateRenderTargetView(target.texture.Get(), nullptr, &target.rtv)) ||
        FAILED(device_->CreateShaderResourceView(target.texture.Get(), nullptr, &target.srv))) {
        target = {};
        surfaceTargets_.erase(name);
        return false;
    }
    target.width = width;
    target.height = height;
    target.format = format;
    return true;
}

bool GpuDraw11::EnsureGameFrameSrv(ID3D11Texture2D* texture) {
    if (!texture) return false;
    if (gameFrameSrvTexture_.Get() == texture && gameFrameSrv_) return true;
    // 指针变化（副本重建）才重建视图；缓存持有旧纹理的引用，旧副本即使被后端释放，地址也不会被新纹理
    // 复用顶替，指针比较因此不会误判。
    // The view is rebuilt only when the pointer changes (the copy was recreated); the cache holds a
    // reference to the old texture, so even after the backend releases the old copy its address cannot be
    // reused by a new texture behind the cache's back and the pointer comparison cannot misfire.
    gameFrameSrv_.Reset();
    gameFrameSrvTexture_ = texture;
    if (FAILED(device_->CreateShaderResourceView(texture, nullptr, &gameFrameSrv_))) {
        gameFrameSrvTexture_.Reset();
        return false;
    }
    return true;
}

bool GpuDraw11::Record(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                       unsigned width, unsigned height, const GpuDrawBatch& batch, float sdrWhiteNits,
                       const GameFrameView& gameFrame, const RECT* damage) {
    if (!Ready() || !context || !target || !width || !height || !batch.AcceptedAll()) return false;
    if (damage && !batch.LayerOperations().empty()) return false;
    if (batch.Instances().empty()) return true;
    const unsigned glyphRows = batch.GlyphRows();
    const unsigned imageStart = batch.ImageFirstRow();
    const bool useAtlas = glyphRows || imageStart < GpuDrawBatch::AtlasHeight;
    if (!batch.ClipDescriptors().empty()) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(clipDescriptors_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
        std::memcpy(mapped.pData, batch.ClipDescriptors().data(),
                    batch.ClipDescriptors().size() * sizeof(GpuDrawBatch::ClipDescriptor));
        context->Unmap(clipDescriptors_.Get(), 0);
    }
    if (!batch.ClipPathVertices().empty()) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(clipPathVertices_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
        std::memcpy(mapped.pData, batch.ClipPathVertices().data(),
                    batch.ClipPathVertices().size() * sizeof(Point));
        context->Unmap(clipPathVertices_.Get(), 0);
    }
    if (useAtlas && !EnsureAtlas()) return false;
    // 界面图集纹理数组常驻：纹理按需创建（空批次也保证 1 片，使 t5 采样槽始终有效），内容仅在版本变化时
    // 逐片整体重传。
    // The UI atlas texture array is resident: the texture is created on demand (an empty batch still gets
    // 1 slice so the t5 sample slot always stays valid), and content is re-sent slice by slice only on a
    // revision change.
    const bool useUiAtlas = !batch.UiAtlas().empty();
    if (!EnsureUiAtlas(batch.UiAtlasSlices())) return false;
    const auto& operations = batch.LayerOperations();
    D3D11_RENDER_TARGET_VIEW_DESC targetView{};
    target->GetDesc(&targetView);
    const DXGI_FORMAT layerFormat = targetView.Format;
    // 只有需要合成图层或修正表面采样坐标时才复制批次实例。
    // Copy batch instances only when adding layer composites or resolving surface sample coordinates.
    const bool needsGeometryScratch = std::any_of(operations.begin(), operations.end(), [](const auto& op) {
        return op.kind == CRIMSON_DRAW_LAYER_BEGIN || op.kind == CRIMSON_DRAW_SURFACE_REGION;
    });
    if (needsGeometryScratch)
        geometryScratch_.assign(batch.Instances().begin(), batch.Instances().end());
    const auto& geometry = needsGeometryScratch ? geometryScratch_ : batch.Instances();
    compositeScratch_.assign(operations.size(), 0xffffffffu);
    std::vector<unsigned>& compositeInstances = compositeScratch_;
    for (unsigned index = 0; index < operations.size(); ++index) {
        const auto& operation = operations[index];
        if (operation.kind != CRIMSON_DRAW_LAYER_BEGIN) continue;
        if (geometry.size() >= GpuDrawBatch::MaxInstances) return false;
        GpuDrawBatch::Instance composite{};
        composite.bounds[0] = (std::max)(0.0f, operation.layer.left);
        composite.bounds[1] = (std::max)(0.0f, operation.layer.top);
        composite.bounds[2] = (std::min)(float(width), operation.layer.right);
        composite.bounds[3] = (std::min)(float(height), operation.layer.bottom);
        composite.color[0] = composite.color[1] = composite.color[2] = 1.0f;
        composite.color[3] = operation.layer.opacity;
        composite.params[0] = 6.0f;
        composite.params[3] = static_cast<float>(operation.blend);
        // Layers use full-size targets. Sample only the clipped destination rectangle.
        composite.texture[0] = composite.bounds[0] / float(width);
        composite.texture[1] = composite.bounds[1] / float(height);
        composite.texture[2] = composite.bounds[2] / float(width);
        composite.texture[3] = composite.bounds[3] / float(height);
        compositeInstances[index] = static_cast<unsigned>(geometry.size());
        geometryScratch_.push_back(composite);
    }
    // 命名离屏表面：本批引用的每个名称都按当前目标尺寸确保存在（表面跨帧复用，尺寸或格式变化时重建），
    // 随后把 SURFACE_REGION 占位实例的采样 UV 按表面实际尺寸折算；折算失败或表面建不起来的采样命令记下跳过。
    // 只读的 "@background" 不走表面创建——它采样本帧的游戏帧副本，采样 UV 按副本实际尺寸折算，副本取不到
    // 或格式与目标不一致时记下跳过，渲染期按既有降级口径处理。
    // Named offscreen surfaces: every name this batch references is ensured at the current target size (surfaces
    // are reused across frames and rebuilt when the size or format changes), then each SURFACE_REGION
    // placeholder instance gets its sampling UVs computed from the surface's real size; a sampling command
    // whose fixup fails or whose surface could not be created is marked skipped. The read-only "@background"
    // takes no surface creation — it samples this frame's game-frame copy, with the sampling UVs computed
    // from the copy's real size; a missing copy or a format disagreeing with the target marks the command
    // skipped, and render time takes the existing degrade path.
    regionSkippedScratch_.assign(operations.size(), false);
    std::vector<bool>& regionSkipped = regionSkippedScratch_;
    bool anyBackgroundRegion = false;
    for (unsigned index = 0; index < operations.size(); ++index) {
        const auto& operation = operations[index];
        if (operation.kind != CRIMSON_DRAW_OFFSCREEN_BEGIN && operation.kind != CRIMSON_DRAW_SURFACE_REGION)
            continue;
        if (operation.surfaceName == kSurfaceBackground) {
            // OFFSCREEN_BEGIN 对 "@background" 在录制期已被拒绝（只读），这里只剩采样命令。
            // An OFFSCREEN_BEGIN on "@background" was already refused at record time (read-only), so only
            // sampling commands remain here.
            if (operation.kind != CRIMSON_DRAW_SURFACE_REGION) continue;
            anyBackgroundRegion = true;
            if (!gameFrame.d3d11 || gameFrame.format != layerFormat || !gameFrame.width || !gameFrame.height ||
                operation.instanceIndex >= geometry.size() ||
                !FixupSurfaceRegionInstance(geometryScratch_[operation.instanceIndex], operation.surfaceSource,
                                            gameFrame.width, gameFrame.height)) {
                regionSkipped[index] = true;
            }
            continue;
        }
        if (!EnsureSurfaceTarget(operation.surfaceName, width, height, layerFormat)) {
            if (operation.kind == CRIMSON_DRAW_SURFACE_REGION) regionSkipped[index] = true;
            continue;
        }
        if (operation.kind != CRIMSON_DRAW_SURFACE_REGION) continue;
        const auto found = surfaceTargets_.find(operation.surfaceName);
        if (found == surfaceTargets_.end() || operation.instanceIndex >= geometry.size() ||
            !FixupSurfaceRegionInstance(geometryScratch_[operation.instanceIndex], operation.surfaceSource,
                                        found->second.width, found->second.height)) {
            regionSkipped[index] = true;
        }
    }
    // "@background" 采样用的副本视图：只有本批确实有采样命令、本帧确实交来副本且格式与目标一致时才创建；
    // 视图按副本纹理指针缓存（见 EnsureGameFrameSrv）。
    // The copy view for "@background" sampling: created only when this batch really has a sampling command,
    // this frame really handed over a copy, and the format agrees with the target; the view is cached by
    // the copy texture pointer (see EnsureGameFrameSrv).
    bool gameFrameSrvReady = false;
    if (anyBackgroundRegion && gameFrame.d3d11 && gameFrame.format == layerFormat &&
        gameFrame.width && gameFrame.height) {
        gameFrameSrvReady = EnsureGameFrameSrv(gameFrame.d3d11);
    }
    if (geometry.size() > instanceCapacity_) {
        const unsigned capacity = std::bit_ceil(static_cast<unsigned>(geometry.size()));
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = capacity * sizeof(GpuDrawBatch::Instance);
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        desc.StructureByteStride = sizeof(GpuDrawBatch::Instance);
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};
        view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        view.Buffer.NumElements = capacity;
        ComPtr<ID3D11Buffer> buffer;
        ComPtr<ID3D11ShaderResourceView> srv;
        if (FAILED(device_->CreateBuffer(&desc, nullptr, &buffer)) ||
            FAILED(device_->CreateShaderResourceView(buffer.Get(), &view, &srv))) return false;
        instances_ = std::move(buffer);
        instancesSrv_ = std::move(srv);
        instanceCapacity_ = capacity;
    }
    D3D11_MAPPED_SUBRESOURCE instanceUpload{};
    if (FAILED(context->Map(instances_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &instanceUpload))) return false;
    std::memcpy(instanceUpload.pData, geometry.data(), geometry.size() * sizeof(GpuDrawBatch::Instance));
    context->Unmap(instances_.Get(), 0);
    const bool uploadImages = imageStart < GpuDrawBatch::AtlasHeight;
    const bool uploadGlyphs = glyphRows != 0 && uploadedGlyphRevision_ != batch.GlyphRevision();
    if (uploadGlyphs || uploadImages) {
        const bool deferred = context->GetType() == D3D11_DEVICE_CONTEXT_DEFERRED;
        if (deferred && !threadingCapsKnown_) {
            context->UpdateSubresource(atlas_.Get(), 0, nullptr, batch.Atlas().data(), kAtlasPitch, 0);
        } else {
            // 无原生命令列表的延迟上下文会再次将目标偏移加到源指针上。
            // A deferred context without native command lists adds the destination offset to the source pointer.
            const bool appliesOffset = deferred && !threadingCaps_.DriverCommandLists;
            const auto uploadRows = [&](unsigned first, unsigned end) {
                const D3D11_BOX box{0, first, 0, GpuDrawBatch::AtlasWidth, end, 1};
                const auto* source = batch.Atlas().data() + (appliesOffset ? 0 : size_t(first) * kAtlasPitch);
                context->UpdateSubresource(atlas_.Get(), 0, &box, source, kAtlasPitch, 0);
            };
            if (uploadGlyphs) {
                const unsigned first = uploadedGlyphGeneration_ == batch.GlyphGeneration()
                    ? uploadedGlyphShelfStart_ : 0u;
                uploadRows(first, batch.GlyphAtlasEnd());
            }
            if (uploadImages) uploadRows(imageStart, GpuDrawBatch::AtlasHeight);
        }
    }
    if (uploadGlyphs) {
        uploadedGlyphRevision_ = batch.GlyphRevision();
        uploadedGlyphShelfStart_ = batch.GlyphShelfStart();
        uploadedGlyphGeneration_ = batch.GlyphGeneration();
    }
    if (useUiAtlas && uploadedUiRevision_ != batch.UiUploadRevision()) {
        // 纹理数组按切片逐片上传：每片 2048x2048，行距固定为切片宽度乘四字节，片内偏移按 kUiSliceBytes 推进。
        // The texture array is uploaded slice by slice: each slice is 2048x2048 with a fixed row pitch of
        // slice width times four bytes, advancing by kUiSliceBytes per slice.
        const unsigned slices = batch.UiAtlasSlices();
        for (unsigned slice = 0; slice < slices; ++slice)
            context->UpdateSubresource(uiAtlas_.Get(), slice, nullptr,
                                       batch.UiAtlas().data() + size_t(slice) * kUiSliceBytes,
                                       kUiAtlasPitch, 0);
        uploadedUiRevision_ = batch.UiUploadRevision();
    }
    const float constants[]{float(width), float(height), sdrWhiteNits, 0.f};
    context->UpdateSubresource(constants_.Get(), 0, nullptr, constants, 0, 0);
    auto* constantsBuffer = constants_.Get();
    auto* instances = instancesSrv_.Get();
    auto* sampler = sampler_.Get();
    const D3D11_VIEWPORT viewport{0, 0, float(width), float(height), 0, 1};
    context->RSSetViewports(1, &viewport);
    // 局部呈现保持原视口与采样坐标，所有混合写入都限制在本帧已清空的区域。
    // Keep the viewport and sampling coordinates intact. Confine all blended writes to the region cleared this frame.
    context->RSSetState(damage ? scissoredRaster_.Get() : raster_.Get());
    if (damage) context->RSSetScissorRects(1, damage);
    context->OMSetBlendState(blends_[0].Get(), nullptr, UINT_MAX);
    context->OMSetRenderTargets(1, &target, nullptr);
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs_.Get(), nullptr, 0);
    context->VSSetConstantBuffers(0, 1, &constantsBuffer);
    context->PSSetShader(ps_.Get(), nullptr, 0);
    context->PSSetConstantBuffers(0, 1, &constantsBuffer);
    // t2 只在界面图集存在时绑定，其余路径保持原来的两张资源。
    // Bind t2 only when the UI atlas exists; the other paths keep the original two resources.
    context->PSSetSamplers(0, 1, &sampler);
    std::size_t drawUploadCursor = 0;
    const auto drawRange = [&](unsigned first, unsigned last, ID3D11RenderTargetView* destination,
                               ID3D11ShaderResourceView* texture) -> bool {
        if (last <= first) return true;
        // 滤镜通行会换掉着色器、常量缓冲、采样器与视口，因此每段绘制都重新绑定主程序状态；
        // 否则滤镜之后的合成会带着滤镜着色器绘制，而 t0 上绑定的是实例结构化缓冲，运行时因此崩溃。
        // A filter pass replaces the shaders, constant buffers, samplers and viewport, so every draw range
        // binds the main program state again; otherwise the composite after a filter draws with the filter
        // shaders while t0 holds the instance structured buffer, which crashes inside the runtime.
        context->RSSetViewports(1, &viewport);
        context->VSSetShader(vs_.Get(), nullptr, 0);
        context->VSSetConstantBuffers(0, 1, &constantsBuffer);
        context->PSSetShader(ps_.Get(), nullptr, 0);
        context->PSSetConstantBuffers(0, 1, &constantsBuffer);
        context->PSSetSamplers(0, 1, &sampler);
        context->OMSetRenderTargets(1, &destination, nullptr);
        // 槽位 0..5 依次为 t0实例、t1字形图集、t2每范围二维表面、t3裁剪描述符、t4裁剪路径、t5界面图集数组；
        // t5 的数组视图整个 Record 恒定，随每段绘制一起重新绑定，滤镜通行后也不会丢。
        // Slots 0..5 are t0 instances, t1 glyph atlas, t2 per-range 2D surface, t3 clip descriptors, t4 clip
        // path, t5 UI atlas array; the t5 array view is constant for the whole Record and is re-bound with
        // every draw range, so filter passes cannot drop it.
        ID3D11ShaderResourceView* drawResources[]{nullptr, atlasSrv_.Get(), texture,
                                                 clipDescriptorsSrv_.Get(), clipPathVerticesSrv_.Get(),
                                                 uiAtlasSrv_.Get()};
        while (first < last) {
            const unsigned mode = static_cast<unsigned>(geometry[first].params[3]);
            unsigned count = 1;
            while (first + count < last &&
                   static_cast<unsigned>(geometry[first + count].params[3]) == mode) ++count;
            ID3D11ShaderResourceView* localInstances = instances;
            if (first != 0) {
                if (drawUploadCursor == drawUploads_.size()) drawUploads_.emplace_back();
                auto& upload = drawUploads_[drawUploadCursor++];
                if (upload.capacity < count) {
                    upload = {};
                    D3D11_BUFFER_DESC uploadDesc{};
                    uploadDesc.ByteWidth = sizeof(GpuDrawBatch::Instance) * count;
                    uploadDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                    uploadDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
                    uploadDesc.StructureByteStride = sizeof(GpuDrawBatch::Instance);
                    D3D11_SHADER_RESOURCE_VIEW_DESC uploadView{};
                    uploadView.Format = DXGI_FORMAT_UNKNOWN;
                    uploadView.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
                    uploadView.Buffer.NumElements = count;
                    if (FAILED(device_->CreateBuffer(&uploadDesc, nullptr, &upload.buffer)) ||
                        FAILED(device_->CreateShaderResourceView(upload.buffer.Get(), &uploadView, &upload.view))) return false;
                    upload.capacity = count;
                }
                const D3D11_BOX uploadRange{0, 0, 0,
                    static_cast<UINT>(std::size_t(count) * sizeof(GpuDrawBatch::Instance)), 1, 1};
                context->UpdateSubresource(upload.buffer.Get(), 0, &uploadRange, geometry.data() + first, 0, 0);
                localInstances = upload.view.Get();
            }
            context->VSSetShaderResources(0, 1, &localInstances);
            drawResources[0] = localInstances;
            context->PSSetShaderResources(0, 6, drawResources);
            context->OMSetBlendState(blends_[mode < kBlendModeCount ? mode : 0].Get(), nullptr, UINT_MAX);
            context->DrawInstanced(6, count, 0, 0);
            first += count;
        }
        return true;
    };
    // activeSurface 是当前绑定为渲染目标的命名表面名称（空串表示主目标或图层暂存）：采样正被渲染的表面
    // 在 D3D 里是非法的反馈环，渲染期据它跳过。
    // activeSurface names the named surface currently bound as the render target (empty for the main target or
    // a layer scratch): sampling the surface being rendered is an illegal feedback loop in D3D, and the
    // renderer skips it based on this.
    std::function<bool(unsigned, unsigned, unsigned, unsigned, ID3D11RenderTargetView*, unsigned,
                       const std::string&)> renderSegment;
    renderSegment = [&](unsigned opFirst, unsigned opLast, unsigned instanceFirst, unsigned instanceLast,
                        ID3D11RenderTargetView* destination, unsigned depth,
                        const std::string& activeSurface) {
        unsigned cursor = instanceFirst;
        unsigned op = opFirst;
        while (op < opLast) {
            const auto& operation = operations[op];
            if (operation.kind == CRIMSON_DRAW_SURFACE_REGION) {
                // 采样命令在录制期原地发射了一个实例：先把之前的内容按界面图集画完，再单独绑定命名表面
                // 采样这一个实例。
                // A sampling command emitted its instance in place at record time: flush the preceding content
                // against the UI atlas, then draw this one instance with the named surface bound.
                if (!drawRange(cursor, operation.instanceIndex, destination,
                               nullptr)) return false;
                if (operation.surfaceName == kSurfaceBackground) {
                    // 只读的 "@background" 采样本帧的游戏帧副本：副本纹理在本次 Record 里不作为渲染目标
                    // 绑定，不存在反馈环；副本取不到（本帧没有拷贝、格式不符或视图创建失败）时按既有
                    // 降级口径跳过本次采样并只记录一次原因。
                    // The read-only "@background" samples this frame's game-frame copy: the copy texture is
                    // never bound as a render target inside this Record, so no feedback loop is possible; when
                    // the copy is unavailable (no copy this frame, format mismatch, or view creation failed)
                    // the sample is skipped under the existing degrade rule with the reason logged once.
                    if (!regionSkipped[op] && gameFrameSrvReady) {
                        if (!drawRange(operation.instanceIndex, operation.instanceIndex + 1, destination,
                                       gameFrameSrv_.Get())) return false;
                    } else {
                        LogLayerDegrade(LayerDegrade::SurfaceSample);
                    }
                } else {
                    const auto found = surfaceTargets_.find(operation.surfaceName);
                    if (!regionSkipped[op] && found != surfaceTargets_.end() &&
                        operation.surfaceName != activeSurface) {
                        if (!drawRange(operation.instanceIndex, operation.instanceIndex + 1, destination,
                                       found->second.srv.Get())) return false;
                    } else {
                        LogLayerDegrade(LayerDegrade::SurfaceSample);
                    }
                }
                cursor = operation.instanceIndex + 1;
                ++op;
                continue;
            }
            if (operation.kind == CRIMSON_DRAW_OFFSCREEN_BEGIN) {
                if (operation.endOperationIndex >= opLast || operation.endOperationIndex <= op) return false;
                if (!drawRange(cursor, operation.instanceIndex, destination,
                               nullptr)) return false;
                const auto found = surfaceTargets_.find(operation.surfaceName);
                if (found == surfaceTargets_.end()) {
                    // 取不到表面时按图层退化同口径：内容直接画进父目标，只报一次原因。前缀内容已经在
                    // 上面冲刷过，这里从作用域起点接着画，避免重复绘制。
                    // The same degrade rule as a layer without a target: the content draws straight into the
                    // parent target and the reason is logged once. The prefix was flushed above, so drawing
                    // resumes at the scope start to avoid drawing it twice.
                    LogLayerDegrade(LayerDegrade::SurfaceTarget);
                    if (!drawRange(operation.instanceIndex, operation.endInstanceIndex, destination,
                                   nullptr)) return false;
                    cursor = operation.endInstanceIndex;
                    op = operation.endOperationIndex + 1;
                    continue;
                }
                auto& surface = found->second;
                // 绑定表面为目标之前解开采样槽：上一段区域绘制可能还把这张表面的视图留在 t2 上，
                // 同时占着渲染目标与采样视图是 D3D11 的非法状态。
                // Unbind the sample slot before binding the surface as a target: the previous region draw may
                // still have this surface's view on t2, and holding it as render target and shader resource at
                // once is an illegal D3D11 state.
                ID3D11ShaderResourceView* noSample[1]{};
                context->PSSetShaderResources(2, 1, noSample);
                if (operation.clearSurface) {
                    // 清屏色按预乘 BGRA 原样写入，与无头光栅器逐字节一致。
                    // The clear color is written verbatim as premultiplied BGRA, byte-identical to the headless
                    // rasterizer.
                    const float clear[4]{operation.clearColor.r / 255.f, operation.clearColor.g / 255.f,
                                         operation.clearColor.b / 255.f, operation.clearColor.a / 255.f};
                    context->ClearRenderTargetView(surface.rtv.Get(), clear);
                }
                // 离屏作用域不消耗图层深度：它自己的命名表面就是这一层的目标，内部图层从当前深度继续取暂存。
                // An offscreen scope consumes no layer depth: its named surface is this level's target, and
                // inner layers keep taking scratch from the current depth.
                if (!renderSegment(op + 1, operation.endOperationIndex, operation.instanceIndex,
                                   operation.endInstanceIndex, surface.rtv.Get(), depth,
                                   operation.surfaceName)) return false;
                cursor = operation.endInstanceIndex;
                op = operation.endOperationIndex + 1;
                continue;
            }
            const auto& layer = operation;
            if (layer.kind != CRIMSON_DRAW_LAYER_BEGIN || layer.endOperationIndex >= opLast ||
                layer.endOperationIndex <= op) return false;
            if (!drawRange(cursor, layer.instanceIndex, destination, nullptr)) return false;
            if (layer.filtersRejected)
                LogLayerDegrade(layer.filtersMalformed ? LayerDegrade::FilterDecl
                                                       : LayerDegrade::FilterChain);
            // 合成需要离屏目标；声明游戏帧底图的层额外需要一张本帧确实拷下的可读帧副本，格式与尺寸都
            // 和层目标一致时把整帧副本铺进层目标，滤镜因此连游戏画面一起处理（背景模糊）；HDR PQ 下后端已在
            // 采集时把副本转成与层目标一致的 BGRA8，这里仍保留格式校验作为防线——副本取不到或格式仍不符
            // （如色彩模式刚切换）时按既有口径降级：内容直接画进父目标并只报一次原因，不拒整批。
            // Compositing needs an offscreen target; a layer declaring the game-frame backdrop additionally
            // needs a readable frame copy really taken this frame. When the copy matches the layer target in
            // format and size, the whole frame is seeded into the layer target so filters process the game
            // frame too (backdrop blur); under HDR PQ the backend now converts the copy to the layer target's
            // BGRA8 at capture time, and the format check here stays as a guard — when the copy is missing or
            // the format still disagrees (e.g. the color mode just switched), the layer takes the existing
            // degrade path: content goes straight into the parent target with the reason logged once, and the
            // batch is not refused.
            const bool wantsGameFrame = layer.layer.include_game_frame != 0;
            const bool seedGameFrame = wantsGameFrame && gameFrame.d3d11 &&
                gameFrame.format == layerFormat && gameFrame.width == width && gameFrame.height == height;
            if ((wantsGameFrame && !seedGameFrame) || !EnsureLayerTarget(depth, width, height, layerFormat)) {
                LogLayerDegrade(wantsGameFrame && !seedGameFrame ? LayerDegrade::GameFrame
                                                                 : LayerDegrade::LayerTarget);
                if (!layer.skipWhenUnsupported &&
                    !drawRange(cursor, layer.endInstanceIndex, destination,
                               nullptr)) return false;
                cursor = layer.endInstanceIndex;
                op = layer.endOperationIndex + 1;
                continue;
            }
            auto offscreenRtv = layerTargets_[depth].rtv;
            if (seedGameFrame) {
                // 铺底前解开采样槽：层目标与副本都不得带着管线绑定参与拷贝（与命名表面同款保护）。
                // Unbind the sample slot before seeding: neither the layer target nor the copy may take part
                // in the copy while still bound to the pipeline (same guard as the named surfaces).
                ID3D11ShaderResourceView* noSample[1]{};
                context->PSSetShaderResources(2, 1, noSample);
                context->CopyResource(layerTargets_[depth].texture.Get(), gameFrame.d3d11);
            } else {
                const float clear[4]{};
                context->ClearRenderTargetView(offscreenRtv.Get(), clear);
            }
            // 图层内容渲染时绑定的是图层暂存而不是命名表面，因此反馈保护的活跃表面清空。
            // While layer content renders, the bound target is the layer scratch rather than a named surface,
            // so the feedback guard's active surface clears.
            if (!renderSegment(op + 1, layer.endOperationIndex, layer.instanceIndex,
                               layer.endInstanceIndex, offscreenRtv.Get(), depth + 1, std::string())) return false;
            // 内容画完、合成之前跑滤镜链；投影直接落在父目标上，因此位于内容之下。
            // The filter chain runs after the content and before the composite; the shadow lands straight in
            // the parent target and therefore sits beneath the content.
            // 滤镜链中途失败时保留已经画好的层内容：合成照常进行，只是不带剩下的滤镜。
            // A failure inside the chain keeps the layer content already drawn: the composite still happens,
            // just without the remaining filters.
            if (!ApplyLayerFilters(context, depth, layer, width, height, layerFormat, destination))
                LogLayerDegrade(LayerDegrade::FilterChain);
            const unsigned composite = compositeInstances[op];
            if (!drawRange(composite, composite + 1, destination, layerTargets_[depth].srv.Get())) return false;
            cursor = layer.endInstanceIndex;
            op = layer.endOperationIndex + 1;
        }
        if (!drawRange(cursor, instanceLast, destination, nullptr)) return false;
        return true;
    };
    if (!renderSegment(0, static_cast<unsigned>(operations.size()), 0,
                       static_cast<unsigned>(batch.Instances().size()), target, 0, std::string())) return false;
    ID3D11ShaderResourceView* empty[6]{};
    context->VSSetShaderResources(0, 1, empty);
    context->PSSetShaderResources(0, 6, empty);
    return true;
}

// 初始化失败必须说出是哪一步、错误码是什么：调用方只看到一个 false，否则一次失败的调用会让整个后端
// 安静地不画任何东西。
// An initialization failure has to name the step and the code: callers only see a false, and without
// this one failed call would silently cost every frame of the backend.
bool InitFailed(const char* step, HRESULT hr) {
    cmm::LogError("Crimson Mod Menu: renderer initialization failed at %s (hr=0x%08lX)", step,
                  static_cast<unsigned long>(hr));
    return false;
}

bool GpuDraw12::Initialize(ID3D12Device* device, DXGI_FORMAT format, unsigned slots) {
    if (!device || !slots || slots > 16 || Ready()) return false;
    ComPtr<ID3DBlob> vs, ps, signature;
    if (!DrawShaders(vs, ps)) return InitFailed("DrawShaders", E_FAIL);
    D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1, 0, 0};
    // 第四个根参数暴露 t2：每绘制范围绑定的二维纹理——命名离屏表面、图层合成目标与游戏帧副本
    // （kind 6 哨兵实例采样它）；常规范围不采样 t2，绑定回退描述符即可。
    // The fourth root parameter exposes t2: the per-draw-range 2D texture — named offscreen surfaces, layer
    // composite targets and the game-frame copy (sampled by kind 6 sentinel instances); regular ranges sample
    // no t2 and bind the fallback descriptor.
    D3D12_DESCRIPTOR_RANGE uiRange{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 2, 0, 0};
    // 裁剪描述符表覆盖 t3 与 t4 两个寄存器，与 EnsureFrame 每槽写入的两个描述符一一对应。
    // The clip descriptor table spans t3 and t4, matching the two descriptors EnsureFrame writes per slot.
    D3D12_DESCRIPTOR_RANGE clipRange{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 3, 0, 0};
    // 第六个根参数暴露 t5：界面图集纹理数组。描述符按帧槽隔离（UiAtlasSrvIndex），整个 Record 期间恒定绑定，
    // 加片重建数组时各槽在自己围栏等待后的 Record 里渐进切换。
    // The sixth root parameter exposes t5: the UI atlas texture array. Its descriptor is isolated per frame
    // slot (UiAtlasSrvIndex) and bound constantly for the whole Record; when adding slices rebuilds the array,
    // slots switch over one by one inside their post-fence Record.
    D3D12_DESCRIPTOR_RANGE uiArrayRange{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 5, 0, 0};
    D3D12_ROOT_PARAMETER params[6]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[0].Descriptor = {0, 0};
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {1, &range};
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[2].Constants = {0, 0, 4};
    params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[3].DescriptorTable = {1, &uiRange};
    params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[4].DescriptorTable = {1, &clipRange};
    params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[5].DescriptorTable = {1, &uiArrayRange};
    params[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC sampler{};
    //寄存器必须显式写成 s0：留空虽也落在 0，但与滤镜签名里那个曾让序列化失败的遗漏同类。
    // The register is written explicitly as s0: leaving it unset also lands on 0, but it is the same class of
    // omission that broke the filter signature.
    sampler.ShaderRegister = 0;
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    const D3D12_ROOT_SIGNATURE_DESC rootDesc{6, params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    const HRESULT rootSerializeHr = D3D12SerializeRootSignature(&rootDesc, D3D_ROOT_SIGNATURE_VERSION_1,
                                                                &signature, nullptr);
    if (FAILED(rootSerializeHr))
        return InitFailed("D3D12SerializeRootSignature(main)", rootSerializeHr);

    GpuDraw12 ready;
    ready.device_ = device;
    ready.targetFormat_ = format;
    const HRESULT createRootHr = device->CreateRootSignature(0, signature->GetBufferPointer(),
                                                             signature->GetBufferSize(),
                                                             IID_PPV_ARGS(&ready.root_));
    if (FAILED(createRootHr)) return InitFailed("CreateRootSignature(main)", createRootHr);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC state{};
    state.pRootSignature = ready.root_.Get();
    state.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    state.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    state.BlendState.RenderTarget[0] = {TRUE, FALSE, D3D12_BLEND_ONE, D3D12_BLEND_INV_SRC_ALPHA,
        D3D12_BLEND_OP_ADD, D3D12_BLEND_ONE, D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_OP_ADD,
        D3D12_LOGIC_OP_NOOP, D3D12_COLOR_WRITE_ENABLE_ALL};
    state.SampleMask = UINT_MAX;
    state.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    state.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    state.RasterizerState.DepthClipEnable = TRUE;
    state.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    state.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    state.NumRenderTargets = 1;
    state.RTVFormats[0] = format;
    state.SampleDesc.Count = 1;
    // 十五种混合模式与 D3D11 的因子表逐项一致，因此两个后端产出同样的像素。
    // All fifteen blend modes match the D3D11 factor table entry for entry, so both backends produce the same pixels.
    struct BlendFactors {
        D3D12_BLEND source, destination, sourceAlpha, destinationAlpha;
    };
    static const BlendFactors kModes[kBlendModeCount] = {
        {D3D12_BLEND_ONE, D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_ONE, D3D12_BLEND_INV_SRC_ALPHA},
        {D3D12_BLEND_DEST_COLOR, D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_ONE, D3D12_BLEND_INV_SRC_ALPHA},
        {D3D12_BLEND_ONE, D3D12_BLEND_INV_SRC_COLOR, D3D12_BLEND_ONE, D3D12_BLEND_INV_SRC_ALPHA},
        {D3D12_BLEND_ONE, D3D12_BLEND_ONE, D3D12_BLEND_ONE, D3D12_BLEND_ONE},
        {D3D12_BLEND_ZERO, D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_ZERO, D3D12_BLEND_INV_SRC_ALPHA},
        {D3D12_BLEND_ZERO, D3D12_BLEND_SRC_ALPHA, D3D12_BLEND_ZERO, D3D12_BLEND_SRC_ALPHA},
        {D3D12_BLEND_DEST_ALPHA, D3D12_BLEND_ZERO, D3D12_BLEND_DEST_ALPHA, D3D12_BLEND_ZERO},
        {D3D12_BLEND_ZERO, D3D12_BLEND_ZERO, D3D12_BLEND_ZERO, D3D12_BLEND_ZERO},
        {D3D12_BLEND_ONE, D3D12_BLEND_ZERO, D3D12_BLEND_ONE, D3D12_BLEND_ZERO},
        {D3D12_BLEND_ZERO, D3D12_BLEND_ONE, D3D12_BLEND_ZERO, D3D12_BLEND_ONE},
        {D3D12_BLEND_INV_DEST_ALPHA, D3D12_BLEND_ONE, D3D12_BLEND_INV_DEST_ALPHA, D3D12_BLEND_ONE},
        {D3D12_BLEND_INV_DEST_ALPHA, D3D12_BLEND_ZERO, D3D12_BLEND_INV_DEST_ALPHA, D3D12_BLEND_ZERO},
        {D3D12_BLEND_DEST_ALPHA, D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_DEST_ALPHA, D3D12_BLEND_INV_SRC_ALPHA},
        {D3D12_BLEND_INV_DEST_ALPHA, D3D12_BLEND_SRC_ALPHA, D3D12_BLEND_INV_DEST_ALPHA, D3D12_BLEND_SRC_ALPHA},
        {D3D12_BLEND_INV_DEST_ALPHA, D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_INV_DEST_ALPHA, D3D12_BLEND_INV_SRC_ALPHA}};
    for (unsigned i = 0; i < kBlendModeCount; ++i) {
        state.BlendState.RenderTarget[0] = {TRUE, FALSE, kModes[i].source, kModes[i].destination,
            D3D12_BLEND_OP_ADD, kModes[i].sourceAlpha, kModes[i].destinationAlpha, D3D12_BLEND_OP_ADD,
            D3D12_LOGIC_OP_NOOP, D3D12_COLOR_WRITE_ENABLE_ALL};
        const HRESULT blendHr = device->CreateGraphicsPipelineState(&state,
                                                                    IID_PPV_ARGS(&ready.blendPipelines_[i]));
        if (FAILED(blendHr)) {
            char step[64];
            std::snprintf(step, sizeof(step), "CreateGraphicsPipelineState(blend %u)", i);
            return InitFailed(step, blendHr);
        }
    }
    // 滤镜根签名：192 字节常量加两张采样纹理，采样器 s0 夹取、s1 镜像，与 D3D11 一一对应。
    // The filter root signature: 192 bytes of constants plus two sampled textures, clamp at s0 and mirror at
    // s1, matching D3D11 one to one.
    D3D12_DESCRIPTOR_RANGE filterRange{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0};
    D3D12_ROOT_PARAMETER filterParams[2]{};
    filterParams[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    filterParams[0].Constants = {0, 0, sizeof(FilterConstants) / 4};
    filterParams[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    filterParams[1].DescriptorTable = {1, &filterRange};
    filterParams[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    // 三个静态采样器对应着色器的 s0 夹取、s1 镜像、s2 重复，供 offset.z 选择的边缘取样模式使用。
    // Three static samplers match the shader's s0 clamp, s1 mirror and s2 wrap, which offset.z selects
    // between for edge sampling.
    D3D12_STATIC_SAMPLER_DESC filterSamplers[3]{};
    for (unsigned i = 0; i < 3; ++i) {
        // 采样器寄存器必须与着色器一致：s0 夹取、s1 镜像；两个采样器都留在默认的 s0 会让根签名序列化以
        // E_INVALIDARG 失败，整个 Initialize 因此从未成功过。
        // The sampler registers must match the shader, s0 clamp and s1 mirror; leaving both on the default s0
        // makes root signature serialization fail with E_INVALIDARG, so Initialize never succeeded at all.
        filterSamplers[i].ShaderRegister = i;
        filterSamplers[i].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        filterSamplers[i].AddressU = filterSamplers[i].AddressV = filterSamplers[i].AddressW =
            i == 0 ? D3D12_TEXTURE_ADDRESS_MODE_CLAMP
                   : (i == 1 ? D3D12_TEXTURE_ADDRESS_MODE_MIRROR : D3D12_TEXTURE_ADDRESS_MODE_WRAP);
        filterSamplers[i].MaxAnisotropy = 1;
        filterSamplers[i].ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        filterSamplers[i].MaxLOD = D3D12_FLOAT32_MAX;
        filterSamplers[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    }
    const D3D12_ROOT_SIGNATURE_DESC filterRootDesc{2, filterParams, 3, filterSamplers,
        D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> filterBlob, filterError, filterVs, filterPs;
    const HRESULT filterSerializeHr = D3D12SerializeRootSignature(&filterRootDesc,
                                                                  D3D_ROOT_SIGNATURE_VERSION_1,
                                                                  &filterBlob, &filterError);
    if (FAILED(filterSerializeHr))
        return InitFailed("D3D12SerializeRootSignature(filter)", filterSerializeHr);
    const HRESULT filterRootHr = device->CreateRootSignature(0, filterBlob->GetBufferPointer(),
                                                             filterBlob->GetBufferSize(),
                                                             IID_PPV_ARGS(&ready.filterRoot_));
    if (FAILED(filterRootHr)) return InitFailed("CreateRootSignature(filter)", filterRootHr);
    if (!FilterShaders(filterVs, filterPs)) return InitFailed("FilterShaders", E_FAIL);
    for (unsigned i = 0; i < 2; ++i) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC filterState{};
        filterState.pRootSignature = ready.filterRoot_.Get();
        filterState.VS = {filterVs->GetBufferPointer(), filterVs->GetBufferSize()};
        filterState.PS = {filterPs->GetBufferPointer(), filterPs->GetBufferSize()};
        filterState.BlendState.RenderTarget[0] = i == 0
            ? D3D12_RENDER_TARGET_BLEND_DESC{TRUE, FALSE, D3D12_BLEND_ONE, D3D12_BLEND_ZERO, D3D12_BLEND_OP_ADD,
                D3D12_BLEND_ONE, D3D12_BLEND_ZERO, D3D12_BLEND_OP_ADD, D3D12_LOGIC_OP_NOOP,
                D3D12_COLOR_WRITE_ENABLE_ALL}
            : D3D12_RENDER_TARGET_BLEND_DESC{TRUE, FALSE, D3D12_BLEND_ONE, D3D12_BLEND_INV_SRC_ALPHA,
                D3D12_BLEND_OP_ADD, D3D12_BLEND_ONE, D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_OP_ADD,
                D3D12_LOGIC_OP_NOOP, D3D12_COLOR_WRITE_ENABLE_ALL};
        filterState.SampleMask = UINT_MAX;
        filterState.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        filterState.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        filterState.RasterizerState.DepthClipEnable = TRUE;
        filterState.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        filterState.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        filterState.NumRenderTargets = 1;
        // 取初始化参数而非 targetFormat_ 成员：此时成员仍是默认值 DXGI_FORMAT_UNKNOWN，真实驱动会以
        // E_INVALIDARG 拒绝这样的 PSO。
        // Take the initialization parameter rather than the targetFormat_ member: the member is still its
        // default DXGI_FORMAT_UNKNOWN here and a real driver rejects such a PSO with E_INVALIDARG.
        filterState.RTVFormats[0] = format;
        filterState.SampleDesc.Count = 1;
        const HRESULT filterPsoHr = device->CreateGraphicsPipelineState(
            &filterState, IID_PPV_ARGS(&ready.filterPipelines_[i]));
        if (FAILED(filterPsoHr)) {
            char step[64];
            std::snprintf(step, sizeof(step), "CreateGraphicsPipelineState(filter %u)", i);
            return InitFailed(step, filterPsoHr);
        }
    }
    // 图层资源视图按帧槽与嵌套深度隔离，避免在仍被 GPU 使用的帧槽之间覆盖描述符；命名离屏表面的描述符
    // 排在全部层表面与滤镜暂存之后，既有下标因此不变。最后每帧槽一份游戏帧副本 SRV，供只读的
    // "@background" 采样绑定（副本只读，不占 RTV 槽位）。界面图集 SRV 同样按帧槽隔离、排在最后：动态扩页
    // 会重建共用纹理，共用一个描述符会让仍在飞的帧读到写了一半的描述符，每槽一份则各槽只在自己的
    // 围栏等待之后改写自己的那份。
    // Layer resource views are isolated by frame slot and nesting depth so descriptors are not overwritten while
    // a slot is in flight; the named offscreen surface descriptors sit after all layer surfaces and filter
    // scratch, so existing indices are unchanged. One game-frame copy SRV per frame slot comes last but one,
    // bound when the read-only "@background" samples (the copy is read-only and takes no RTV slot). The UI
    // atlas SRVs are isolated per frame slot too and come last: dynamic page growth rebuilds the shared
    // texture, and one shared descriptor would let in-flight frames read a half-written descriptor, while
    // per-slot descriptors let each slot rewrite only its own after its own fence wait.
    const D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                         slots * 3 + 1 + slots * CRIMSON_MAX_LAYER_DEPTH * 3 +
                                             slots * kMaxSurfaces + slots + slots,
                                         D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    const HRESULT srvHeapHr = device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&ready.descriptors_));
    if (FAILED(srvHeapHr)) return InitFailed("CreateDescriptorHeap(srv)", srvHeapHr);
    ready.descriptorSize_ = device->GetDescriptorHandleIncrementSize(desc.Type);
    const D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
                                             slots * CRIMSON_MAX_LAYER_DEPTH * 3 + slots * kMaxSurfaces,
                                             D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    const HRESULT rtvHeapHr = device->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&ready.layerRtvs_));
    if (FAILED(rtvHeapHr)) return InitFailed("CreateDescriptorHeap(rtv)", rtvHeapHr);
    ready.frames_.resize(slots);
    *this = std::move(ready);
    return true;
}

bool GpuDraw12::EnsureFrame(Frame& frame, unsigned slot, bool useAtlas, unsigned instanceCount) {
    if (instanceCount > frame.instanceCapacity) {
        const unsigned capacity = std::bit_ceil(instanceCount);
        ComPtr<ID3D12Resource> buffer;
        if (!Buffer(device_.Get(), sizeof(GpuDrawBatch::Instance) * capacity, buffer.GetAddressOf())) return false;
        frame.instances = std::move(buffer);
        frame.instanceCapacity = capacity;
    }
    if (useAtlas && !frame.upload &&
        !Buffer(device_.Get(), size_t(kAtlasPitch) * GpuDrawBatch::AtlasHeight, frame.upload.GetAddressOf())) return false;
    if (!frame.clipDescriptors &&
        !Buffer(device_.Get(), sizeof(GpuDrawBatch::ClipDescriptor) * CRIMSON_DRAW_MAX_COMMANDS,
                frame.clipDescriptors.GetAddressOf())) return false;
    if (!frame.clipPathVertices &&
        !Buffer(device_.Get(), sizeof(Point), frame.clipPathVertices.GetAddressOf())) return false;
    if (!frame.clipPathCapacity) frame.clipPathCapacity = 1;
    // 图集纹理常驻：即使本帧只有渐变或纯色实例，描述符也必须指向有效资源。
    // Keep the atlas resident: the descriptor must reference a live resource even on gradient-only frames.
    if (!frame.atlas) {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        heap.CreationNodeMask = heap.VisibleNodeMask = 1;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = GpuDrawBatch::AtlasWidth;
        desc.Height = GpuDrawBatch::AtlasHeight;
        desc.DepthOrArraySize = desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&frame.atlas)))) return false;
    }
    auto handle = descriptors_->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += slot * 3 * size_t(descriptorSize_);
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture2D.MipLevels = 1;
    device_->CreateShaderResourceView(frame.atlas.Get(), &view, handle);
    D3D12_SHADER_RESOURCE_VIEW_DESC structuredView{};
    structuredView.Format = DXGI_FORMAT_UNKNOWN;
    structuredView.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    structuredView.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    structuredView.Buffer.NumElements = CRIMSON_DRAW_MAX_COMMANDS;
    structuredView.Buffer.StructureByteStride = sizeof(GpuDrawBatch::ClipDescriptor);
    auto clipHandle = descriptors_->GetCPUDescriptorHandleForHeapStart();
    clipHandle.ptr += (slot * 3 + 1) * size_t(descriptorSize_);
    device_->CreateShaderResourceView(frame.clipDescriptors.Get(), &structuredView, clipHandle);
    structuredView.Buffer.NumElements = frame.clipPathCapacity;
    structuredView.Buffer.StructureByteStride = sizeof(Point);
    clipHandle.ptr += size_t(descriptorSize_);
    device_->CreateShaderResourceView(frame.clipPathVertices.Get(), &structuredView, clipHandle);
    return true;
}

unsigned GpuDraw12::LayerSrvIndex(unsigned slot, unsigned depth) const noexcept {
    return static_cast<unsigned>(frames_.size()) * 3 + 1 + slot * CRIMSON_MAX_LAYER_DEPTH + depth;
}

unsigned GpuDraw12::FilterSrvIndex(unsigned slot, unsigned depth, unsigned which) const noexcept {
    const unsigned base = static_cast<unsigned>(frames_.size()) * 3 + 1 +
        static_cast<unsigned>(frames_.size()) * CRIMSON_MAX_LAYER_DEPTH;
    return base + (slot * CRIMSON_MAX_LAYER_DEPTH + depth) * 2 + which;
}

unsigned GpuDraw12::FilterRtvIndex(unsigned slot, unsigned depth, unsigned which) const noexcept {
    const unsigned base = static_cast<unsigned>(frames_.size()) * CRIMSON_MAX_LAYER_DEPTH;
    return base + (slot * CRIMSON_MAX_LAYER_DEPTH + depth) * 2 + which;
}

D3D12_CPU_DESCRIPTOR_HANDLE GpuDraw12::LayerRtv(unsigned slot, unsigned depth) const noexcept {
    auto handle = layerRtvs_->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += size_t(slot * CRIMSON_MAX_LAYER_DEPTH + depth) *
        device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    return handle;
}

D3D12_CPU_DESCRIPTOR_HANDLE GpuDraw12::FilterRtv(unsigned slot, unsigned depth, unsigned which) const noexcept {
    auto handle = layerRtvs_->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += size_t(FilterRtvIndex(slot, depth, which)) *
        device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    return handle;
}

D3D12_GPU_DESCRIPTOR_HANDLE GpuDraw12::SrvTable(unsigned index) const noexcept {
    auto handle = descriptors_->GetGPUDescriptorHandleForHeapStart();
    handle.ptr += size_t(index) * descriptorSize_;
    return handle;
}

unsigned GpuDraw12::SurfaceIndex(const std::string& name) noexcept {
    if (name == kSurfaceAux) return 0;
    if (name == kSurfaceAux2) return 1;
    // "@background" 在这里同样返回 kMaxSurfaces：它不是可创建的渲染目标，采样走每槽游戏帧 SRV。
    // "@background" returns kMaxSurfaces here too: it is not a creatable render target and sampling goes
    // through the per-slot game-frame SRV.
    return kMaxSurfaces;
}

unsigned GpuDraw12::SurfaceSrvIndex(unsigned slot, unsigned surface) const noexcept {
    const unsigned base = static_cast<unsigned>(frames_.size()) * 3 + 1 +
        static_cast<unsigned>(frames_.size()) * CRIMSON_MAX_LAYER_DEPTH * 3;
    return base + slot * kMaxSurfaces + surface;
}

unsigned GpuDraw12::SurfaceRtvIndex(unsigned slot, unsigned surface) const noexcept {
    const unsigned base = static_cast<unsigned>(frames_.size()) * CRIMSON_MAX_LAYER_DEPTH * 3;
    return base + slot * kMaxSurfaces + surface;
}

unsigned GpuDraw12::GameFrameSrvIndex(unsigned slot) const noexcept {
    const unsigned base = static_cast<unsigned>(frames_.size()) * 3 + 1 +
        static_cast<unsigned>(frames_.size()) * CRIMSON_MAX_LAYER_DEPTH * 3 +
        static_cast<unsigned>(frames_.size()) * kMaxSurfaces;
    return base + slot;
}

unsigned GpuDraw12::UiAtlasSrvIndex(unsigned slot) const noexcept {
    // 排在全部游戏帧副本描述符之后，既有下标不变；原先所有槽共用的那个界面图集描述符槽位保留但不再使用。
    // Sits after all game-frame copy descriptors, so existing indices are unchanged; the descriptor slot
    // originally shared by all slots is kept but no longer used.
    const unsigned base = static_cast<unsigned>(frames_.size()) * 3 + 1 +
        static_cast<unsigned>(frames_.size()) * CRIMSON_MAX_LAYER_DEPTH * 3 +
        static_cast<unsigned>(frames_.size()) * kMaxSurfaces + static_cast<unsigned>(frames_.size());
    return base + slot;
}

bool GpuDraw12::EnsureFilterTarget(Frame& frame, unsigned slot, unsigned depth, unsigned which, unsigned width,
                                   unsigned height) {
    if (slot >= frames_.size() || depth >= CRIMSON_MAX_LAYER_DEPTH || which > 1 || !width || !height) return false;
    auto& targets = frame.filterTargets[which];
    if (targets.size() < CRIMSON_MAX_LAYER_DEPTH) targets.resize(CRIMSON_MAX_LAYER_DEPTH);
    auto& target = targets[depth];
    if (target.texture && target.width == width && target.height == height) return true;
    target = {};
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC description{};
    description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    description.Width = width;
    description.Height = height;
    description.DepthOrArraySize = 1;
    description.MipLevels = 1;
    description.Format = targetFormat_;
    description.SampleDesc.Count = 1;
    description.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    const D3D12_CLEAR_VALUE clear{targetFormat_, {0, 0, 0, 0}};
    if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
        D3D12_RESOURCE_STATE_RENDER_TARGET, &clear, IID_PPV_ARGS(&target.texture)))) return false;
    target.width = width;
    target.height = height;
    target.state = D3D12_RESOURCE_STATE_RENDER_TARGET;
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = targetFormat_;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture2D.MipLevels = 1;
    auto srv = descriptors_->GetCPUDescriptorHandleForHeapStart();
    srv.ptr += size_t(FilterSrvIndex(slot, depth, which)) * descriptorSize_;
    device_->CreateShaderResourceView(target.texture.Get(), &view, srv);
    device_->CreateRenderTargetView(target.texture.Get(), nullptr, FilterRtv(slot, depth, which));
    return true;
}

void GpuDraw12::FilterPass(ID3D12GraphicsCommandList* list, D3D12_CPU_DESCRIPTOR_HANDLE rtv, unsigned srvIndex,
                           const FilterConstants& constants, const RECT& region, bool blend) {
    list->SetGraphicsRootSignature(filterRoot_.Get());
    list->SetPipelineState(filterPipelines_[blend ? 1 : 0].Get());
    list->SetGraphicsRoot32BitConstants(0, sizeof(FilterConstants) / 4, &constants, 0);
    list->SetGraphicsRootDescriptorTable(1, SrvTable(srvIndex));
    const D3D12_VIEWPORT viewport{static_cast<float>(region.left), static_cast<float>(region.top),
        static_cast<float>(region.right - region.left), static_cast<float>(region.bottom - region.top), 0.f, 1.f};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &region);
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);
}

// 层的滤镜链：与 D3D11 同一套次序与同一份常量，因此两个后端产出同样的像素。
// 每一遍之前把读的一侧切到采样状态、写的一侧切到渲染目标状态；离开函数时层表面回到渲染目标状态，
// 让调用方随后那次渲染目标到采样状态的迁移始终成立。
// A layer's filter chain: the same order and the same constants as D3D11, so both backends produce the same
// pixels. Before every pass the read side becomes a sampled resource and the write side a render target; on
// return the layer surface is back in the render target state so the caller's following transition to a
// sampled resource always holds.
bool GpuDraw12::ApplyLayerFilters(ID3D12GraphicsCommandList* list, Frame& frame, unsigned slot, unsigned depth,
                                  const GpuDrawBatch::LayerOperation& layer, unsigned width, unsigned height,
                                  D3D12_CPU_DESCRIPTOR_HANDLE destination) {
    if (!list || !layer.layer.filter_count || depth >= CRIMSON_MAX_LAYER_DEPTH) return true;
    const unsigned total = layer.layer.filter_count < layer.filters.size()
        ? layer.layer.filter_count : static_cast<unsigned>(layer.filters.size());
    // 暂存目标的向量由下面的 EnsureFilterTarget 按需扩容，因此这里不能用它是否已扩容作提前返回的条件：
    // 那个条件在首帧永远为真，滤镜链会被永远静默跳过。
    // The scratch vectors are grown by the EnsureFilterTarget calls below, so their current size cannot gate
    // an early return here: on the first frame that condition is always true and the chain would be skipped
    // silently forever.
    if (!total || !frame.layerTargets[depth].texture) return true;
    if (!EnsureFilterTarget(frame, slot, depth, 0, width, height) ||
        !EnsureFilterTarget(frame, slot, depth, 1, width, height)) return false;
    auto& content = frame.layerTargets[depth];
    auto& scratch0 = frame.filterTargets[0][depth];
    auto& scratch1 = frame.filterTargets[1][depth];
    float sigma = 0.f, offsetX = 0.f, offsetY = 0.f;
    unsigned taps = 0;
    for (unsigned i = 0; i < total; ++i) {
        const auto& filter = layer.filters[i];
        if (filter.kind == CRIMSON_LAYER_BLUR || filter.kind == CRIMSON_LAYER_SHADOW) {
            sigma = (std::max)(sigma, filter.radius * 0.5f);
            const float quality = std::clamp(filter.quality, 0.f, 1.f);
            taps = (std::max)(taps, (std::min)(2u + static_cast<unsigned>(std::lround(quality * 10.f)), 16u));
        }
        if (filter.kind == CRIMSON_LAYER_SHADOW) {
            offsetX = (std::max)(offsetX, std::fabs(filter.offset[0]));
            offsetY = (std::max)(offsetY, std::fabs(filter.offset[1]));
        }
    }
    const float left = (std::max)(layer.layer.left - (3.f * sigma + offsetX + 1.f), 0.f);
    const float top = (std::max)(layer.layer.top - (3.f * sigma + offsetY + 1.f), 0.f);
    const float right = (std::min)(layer.layer.right + 3.f * sigma + offsetX + 1.f, float(width));
    const float bottom = (std::min)(layer.layer.bottom + 3.f * sigma + offsetY + 1.f, float(height));
    if (right <= left || bottom <= top) return true;
    const RECT region{static_cast<LONG>(std::floor(left)), static_cast<LONG>(std::floor(top)),
        static_cast<LONG>(std::ceil(right)), static_cast<LONG>(std::ceil(bottom))};
    FilterConstants constants{};
    constants.dst[0] = constants.src[0] = float(region.left);
    constants.dst[1] = constants.src[1] = float(region.top);
    constants.dst[2] = constants.src[2] = float(region.right - region.left);
    constants.dst[3] = constants.src[3] = float(region.bottom - region.top);
    constants.size[0] = constants.size[2] = float(width);
    constants.size[1] = constants.size[3] = float(height);
    constants.params[1] = float(taps);
    constants.params[2] = sigma;
    const auto sampled = [&](Frame::LayerTarget& target) {
        if (target.state == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) return;
        Transition(list, target.texture.Get(), target.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        target.state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    };
    const auto target = [&](Frame::LayerTarget& surface) {
        if (surface.state == D3D12_RESOURCE_STATE_RENDER_TARGET) return;
        Transition(list, surface.texture.Get(), surface.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
        surface.state = D3D12_RESOURCE_STATE_RENDER_TARGET;
    };
    const unsigned contentSrv = LayerSrvIndex(slot, depth);
    const unsigned scratch0Srv = FilterSrvIndex(slot, depth, 0);
    const unsigned scratch1Srv = FilterSrvIndex(slot, depth, 1);
    // 两遍可分离模糊：水平进暂存 0，垂直写出到调用方指定的表面。
    // Two separable passes: horizontal into scratch 0 and vertical into the caller's surface.
    const auto blurInto = [&](D3D12_CPU_DESCRIPTOR_HANDLE finalRtv, Frame::LayerTarget& finalSurface) {
        FilterConstants horizontal = constants;
        horizontal.dir[0] = 1.f;
        horizontal.dir[1] = 0.f;
        sampled(content);
        target(scratch0);
        FilterPass(list, FilterRtv(slot, depth, 0), contentSrv, horizontal, region, false);
        FilterConstants vertical = constants;
        vertical.dir[0] = 0.f;
        vertical.dir[1] = 1.f;
        sampled(scratch0);
        target(finalSurface);
        FilterPass(list, finalRtv, scratch0Srv, vertical, region, false);
    };
    // 一条颜色矩阵通行：分级进暂存 0，再原样拷回层表面。
    // One colour-matrix pass: grade into scratch 0 and copy back into the layer surface.
    const auto gradeInto = [&](const float* matrix, float amount) {
        FilterConstants graded = constants;
        graded.params[0] = float(static_cast<unsigned>(FilterMode::Grade));
        graded.params[3] = amount;
        for (unsigned row = 0; row < 5; ++row)
            for (unsigned column = 0; column < 4; ++column) graded.matrix[row][column] = matrix[row * 4 + column];
        sampled(content);
        target(scratch0);
        FilterPass(list, FilterRtv(slot, depth, 0), contentSrv, graded, region, false);
        FilterConstants copy = constants;
        copy.params[0] = float(static_cast<unsigned>(FilterMode::Grade));
        copy.params[3] = 1.f;
        for (unsigned i = 0; i < 4; ++i) copy.matrix[i][i] = 1.f;
        sampled(scratch0);
        target(content);
        FilterPass(list, LayerRtv(slot, depth), scratch0Srv, copy, region, false);
    };
    // 一条噪点通行：与颜色矩阵同样的往返——噪点叠加进暂存 0，再原样拷回层表面。
    // params.w 承载强度（0 到 1），dir.z 承载种子。
    // One noise pass: the same round-trip as the colour matrix — noise into scratch 0, then copy back
    // into the layer surface. params.w carries the strength (0 to 1) and dir.z the seed.
    const auto noiseInto = [&](float amount, std::uint32_t seed) {
        FilterConstants noisy = constants;
        noisy.params[0] = float(static_cast<unsigned>(FilterMode::Noise));
        noisy.params[3] = std::clamp(amount, 0.f, 1.f);
        noisy.dir[2] = float(seed);
        sampled(content);
        target(scratch0);
        FilterPass(list, FilterRtv(slot, depth, 0), contentSrv, noisy, region, false);
        FilterConstants copy = constants;
        copy.params[0] = float(static_cast<unsigned>(FilterMode::Grade));
        copy.params[3] = 1.f;
        for (unsigned i = 0; i < 4; ++i) copy.matrix[i][i] = 1.f;
        sampled(scratch0);
        target(content);
        FilterPass(list, LayerRtv(slot, depth), scratch0Srv, copy, region, false);
    };
    for (unsigned i = 0; i < total; ++i) {
        const auto& filter = layer.filters[i];
        constants.offset[2] = float(filter.edge);
        if (filter.kind == CRIMSON_LAYER_BLUR) {
            if (sigma <= 0.01f) continue;
            blurInto(LayerRtv(slot, depth), content);
        } else if (filter.kind == CRIMSON_LAYER_SHADOW) {
            if (sigma <= 0.01f) continue;
            blurInto(FilterRtv(slot, depth, 1), scratch1);
            FilterConstants shadow = constants;
            shadow.params[0] = float(static_cast<unsigned>(FilterMode::Shadow));
            shadow.offset[0] = filter.offset[0];
            shadow.offset[1] = filter.offset[1];
            // CrimsonColorRGBA 的分量是 0..255，着色器按 0..1 直通 alpha 使用，这里与宿主其他颜色路径一样除以 255 归一化。
            // CrimsonColorRGBA channels are 0..255 while the shader consumes 0..1 straight alpha, so normalize by
            // 255 here like every other colour path in the host.
            const float alpha = std::clamp(filter.color.a / 255.f * (1.f + filter.spread), 0.f, 1.f);
            shadow.tint[0] = filter.color.r / 255.f;
            shadow.tint[1] = filter.color.g / 255.f;
            shadow.tint[2] = filter.color.b / 255.f;
            shadow.tint[3] = alpha;
            sampled(scratch1);
            FilterPass(list, destination, scratch1Srv, shadow, region, true);
        } else if (filter.kind == CRIMSON_LAYER_COLOR_MATRIX) {
            gradeInto(filter.matrix, std::clamp(filter.matrix_amount, 0.f, 1.f));
        } else if (filter.kind == CRIMSON_LAYER_TINT) {
            // 分量同样是 0..255，折进颜色矩阵前除以 255 归一化到 0..1 乘子。
            // The channels are 0..255 too; divide by 255 to normalize them into 0..1 multipliers before folding
            // them into the colour matrix.
            float tint[20]{};
            tint[0] = filter.color.r / 255.f;
            tint[5] = filter.color.g / 255.f;
            tint[10] = filter.color.b / 255.f;
            tint[15] = filter.color.a / 255.f;
            gradeInto(tint, 1.f);
        } else if (filter.kind == CRIMSON_LAYER_NOISE) {
            noiseInto(filter.amount, filter.seed);
        }
    }
    // 离开时层表面必须是渲染目标状态，调用方随后的迁移才成立。
    // The layer surface must leave in the render target state for the caller's following transition to hold.
    target(content);
    return true;
}

bool GpuDraw12::EnsureLayerTarget(Frame& frame, unsigned slot, unsigned depth, unsigned width, unsigned height) {
    if (slot >= frames_.size() || depth >= CRIMSON_MAX_LAYER_DEPTH || !width || !height) return false;
    if (frame.layerTargets.size() < CRIMSON_MAX_LAYER_DEPTH) frame.layerTargets.resize(CRIMSON_MAX_LAYER_DEPTH);
    auto& target = frame.layerTargets[depth];
    if (!target.texture || target.width != width || target.height != height) {
        target = {};
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        heap.CreationNodeMask = heap.VisibleNodeMask = 1;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = width;
        desc.Height = height;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = targetFormat_;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        const D3D12_CLEAR_VALUE clear{targetFormat_, {0, 0, 0, 0}};
        if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_RENDER_TARGET, &clear, IID_PPV_ARGS(&target.texture)))) return false;
        target.width = width;
        target.height = height;
        target.state = D3D12_RESOURCE_STATE_RENDER_TARGET;
        auto srv = descriptors_->GetCPUDescriptorHandleForHeapStart();
        srv.ptr += (frames_.size() * 3 + 1 + slot * CRIMSON_MAX_LAYER_DEPTH + depth) * size_t(descriptorSize_);
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = targetFormat_;
        view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Texture2D.MipLevels = 1;
        device_->CreateShaderResourceView(target.texture.Get(), &view, srv);
        auto rtv = layerRtvs_->GetCPUDescriptorHandleForHeapStart();
        rtv.ptr += (slot * CRIMSON_MAX_LAYER_DEPTH + depth) *
            size_t(device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV));
        device_->CreateRenderTargetView(target.texture.Get(), nullptr, rtv);
    }
    return true;
}

bool GpuDraw12::EnsureSurfaceTarget(const std::string& name, unsigned slot, unsigned width, unsigned height) {
    if (name.empty() || slot >= frames_.size() || !width || !height) return false;
    const unsigned surface = SurfaceIndex(name);
    if (surface >= kMaxSurfaces) return false;
    auto& target = surfaceTargets_[name];
    if (!target.texture || target.width != width || target.height != height) {
        // 先创建新纹理、成功后才退役旧纹理：旧纹理可能仍被其他槽的在飞帧采样或其描述符引用，
        // target = {} 式的立即释放会让那些帧读到已释放的资源。创建失败时旧纹理同样先退役、
        // 表面按缺失处理（Record 对空纹理走降级路径）。
        // Create the new texture first and retire the old one only afterwards: the old texture may still be
        // sampled by other slots' in-flight frames or referenced by their descriptors, and an immediate
        // target = {} release would let those frames read freed resources. On creation failure the old texture
        // is retired the same way and the surface is treated as missing (Record degrades a null texture).
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        heap.CreationNodeMask = heap.VisibleNodeMask = 1;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = width;
        desc.Height = height;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = targetFormat_;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        const D3D12_CLEAR_VALUE clear{targetFormat_, {0, 0, 0, 0}};
        Microsoft::WRL::ComPtr<ID3D12Resource> fresh;
        const HRESULT created = device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_RENDER_TARGET, &clear, IID_PPV_ARGS(&fresh));
        if (target.texture) {
            // 旧纹理进入退役列表：等所有槽都在自己围栏等待后的 Record 里重写描述符（掩码清零）才释放。
            // The old texture joins the retire list and is released only once every slot has rewritten its
            // descriptor inside its post-fence Record (the mask clears).
            target.retiredTextures.push_back(std::move(target.texture));
            target.retireMask = frames_.size() >= 32 ? 0xffffffffu
                : ((1u << static_cast<unsigned>(frames_.size())) - 1u);
        }
        if (FAILED(created)) {
            target.width = target.height = 0;
            target.descriptorSlots = 0;
            return false;
        }
        target.texture = std::move(fresh);
        target.width = width;
        target.height = height;
        target.state = D3D12_RESOURCE_STATE_RENDER_TARGET;
        // 描述符位掩码清零，让每个槽重新写自己的那份。
        // The descriptor bitmask clears so every slot rewrites its own descriptors.
        target.descriptorSlots = 0;
    }
    // 描述符按帧槽写入：表面纹理由所有槽共享，但每个槽有自己的描述符范围，首次使用时补写。
    // Descriptors are written per frame slot: the surface texture is shared by all slots, but each slot owns
    // its descriptor range and writes it on first use.
    const std::uint32_t slotBit = 1u << slot;
    if ((target.descriptorSlots & slotBit) == 0) {
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = targetFormat_;
        view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Texture2D.MipLevels = 1;
        auto srv = descriptors_->GetCPUDescriptorHandleForHeapStart();
        srv.ptr += size_t(SurfaceSrvIndex(slot, surface)) * descriptorSize_;
        device_->CreateShaderResourceView(target.texture.Get(), &view, srv);
        auto rtv = layerRtvs_->GetCPUDescriptorHandleForHeapStart();
        rtv.ptr += size_t(SurfaceRtvIndex(slot, surface)) *
            size_t(device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV));
        device_->CreateRenderTargetView(target.texture.Get(), nullptr, rtv);
        target.descriptorSlots |= slotBit;
        // 本槽已切换到当前纹理：清除退役掩码里的对应位，全部槽切换完成后释放退役纹理。
        // This slot has switched to the current texture: clear its bit in the retire mask and release the retired
        // textures once every slot has switched.
        if (slot < 32) target.retireMask &= ~slotBit;
        if (!target.retireMask) target.retiredTextures.clear();
    }
    return true;
}

bool GpuDraw12::EnsureUiAtlas(ID3D12GraphicsCommandList* list, unsigned slot, Frame& frame, const GpuDrawBatch& batch) {
    if (!list) return false;
    const unsigned slices = batch.UiAtlasSlices();
    // 空批次也保证至少 1 片：t5 采样槽始终绑定有效的数组视图，描述符因此总是可写有效。
    // Even an empty batch guarantees at least 1 slice, so the t5 sample slot always binds a valid array view
    // and the descriptor is always writable and valid.
    const unsigned arraySlices = slices ? slices : 1;
    // 共用纹理数组按需创建；加片让切片数变大（只增不减）时重建。
    // The shared texture array is created on demand and rebuilt when adding slices raises the slice count
    // (slices only ever grow).
    D3D12_RESOURCE_DESC existing{};
    if (uiAtlas_) existing = uiAtlas_->GetDesc();
    if (!uiAtlas_ || existing.DepthOrArraySize < arraySlices) {
        if (uiAtlas_) {
            // 旧纹理可能仍被其他槽的在飞帧采样，D3D12 不替应用保管资源生命周期，不能立即释放：先退役，
            // 等所有槽都在重建之后各自记录过一帧再释放。各槽 Record 前调用方已经完成该槽的围栏等待，
            // 掩码清零意味着重建前的所有 GPU 工作必然已经完成。
            // The old texture may still be sampled by other slots' in-flight frames, and D3D12 does not keep
            // resource lifetimes for the application, so it cannot be released immediately: retire it and
            // release only after every slot has recorded one frame since the rebuild. The caller completes
            // each slot's fence wait before Record, so a cleared mask proves all pre-rebuild GPU work has
            // finished.
            retiredUiAtlases_.push_back(std::move(uiAtlas_));
            uiAtlasRetireMask_ = frames_.size() >= 32 ? 0xffffffffu
                : ((1u << static_cast<unsigned>(frames_.size())) - 1u);
        }
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        heap.CreationNodeMask = heap.VisibleNodeMask = 1;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = GpuDrawBatch::UiAtlasWidth;
        desc.Height = GpuDrawBatch::UiAtlasHeight;
        desc.DepthOrArraySize = static_cast<UINT16>(arraySlices);
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&uiAtlas_)))) return false;
        uiAtlasState_ = D3D12_RESOURCE_STATE_COPY_DEST;
        ++uiAtlasGeneration_;
        uploadedUiRevision_ = 0;
    }
    // 描述符按帧槽隔离：只在本槽围栏等待后的 Record 里改写自己的那份，在飞帧不会读到写了一半的描述符；
    // 切换后清除本槽在退役掩码里的位。
    // Descriptors are isolated per frame slot: each slot rewrites only its own inside its post-fence Record,
    // so in-flight frames never read a half-written descriptor. Switching also clears the slot's retire bit.
    if (frame.uiAtlasGeneration != uiAtlasGeneration_) {
        auto handle = descriptors_->GetCPUDescriptorHandleForHeapStart();
        handle.ptr += size_t(UiAtlasSrvIndex(slot)) * size_t(descriptorSize_);
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Texture2DArray.MostDetailedMip = 0;
        view.Texture2DArray.MipLevels = 1;
        view.Texture2DArray.FirstArraySlice = 0;
        view.Texture2DArray.ArraySize = uiAtlas_->GetDesc().DepthOrArraySize;
        view.Texture2DArray.PlaneSlice = 0;
        device_->CreateShaderResourceView(uiAtlas_.Get(), &view, handle);
        frame.uiAtlasGeneration = uiAtlasGeneration_;
        // 槽号按 32 位掩码记录；帧槽数受 Initialize 参数约束，这里防御性跳过越界槽。
        // The slot bit lives in a 32-bit mask; the frame slot count is bounded by Initialize, and this
        // defensively skips out-of-range slots.
        if (slot < 32) uiAtlasRetireMask_ &= ~(1u << slot);
        // 所有槽都切换过来了：重建前的 GPU 工作必然全部完成，退役纹理可以释放。
        // Every slot has switched over: all pre-rebuild GPU work has necessarily completed, so the retired
        // textures can be released.
        if (!uiAtlasRetireMask_) retiredUiAtlases_.clear();
    }
    // 空图集没有内容可传，到此为止（纹理与描述符已经就绪）。
    // An empty atlas has nothing to upload; stop here (texture and descriptor are already in place).
    if (!slices || uploadedUiRevision_ == batch.UiUploadRevision()) return true;
    // 上传缓冲由帧槽持有。版本属于共用 GPU 纹理，另一帧槽上次上传的内容可能已经覆盖本槽曾提交的内容。
    // Each frame slot owns its upload buffer. The revision belongs to the shared GPU texture, whose contents
    // may have been replaced by an upload from another slot.
    if (!frame.uiUpload || frame.uiUploadSlices < slices) {
        frame.uiUpload.Reset();
        if (!Buffer(device_.Get(), kUiSliceBytes * slices,
                    frame.uiUpload.GetAddressOf())) return false;
        frame.uiUploadSlices = slices;
    }
    // 上传缓冲常驻，整张图集一次复制进缓冲，再按切片逐片拷进纹理数组；版本未变时整段跳过。
    // The upload buffer is resident: the whole atlas is copied into it at once, then copied slice by slice
    // into the texture array; the block is skipped while the revision holds.
    void* mapped = nullptr;
    const D3D12_RANGE noRead{};
    if (FAILED(frame.uiUpload->Map(0, &noRead, &mapped))) return false;
    std::memcpy(mapped, batch.UiAtlas().data(), kUiSliceBytes * slices);
    frame.uiUpload->Unmap(0, nullptr);
    if (uiAtlasState_ != D3D12_RESOURCE_STATE_COPY_DEST) {
        Transition(list, uiAtlas_.Get(), uiAtlasState_, D3D12_RESOURCE_STATE_COPY_DEST);
        uiAtlasState_ = D3D12_RESOURCE_STATE_COPY_DEST;
    }
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource = frame.uiUpload.Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    D3D12_TEXTURE_COPY_LOCATION dest{};
    dest.pResource = uiAtlas_.Get();
    dest.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    for (unsigned slice = 0; slice < slices; ++slice) {
        // 每片从缓冲的片内偏移拷进纹理数组的对应子资源（MipLevels 为 1，子资源号即切片号）。
        // Each slice copies from its offset in the buffer into the matching array subresource (with
        // MipLevels 1 the subresource index is the slice index).
        src.PlacedFootprint.Offset = UINT64(kUiSliceBytes) * slice;
        src.PlacedFootprint.Footprint = {DXGI_FORMAT_B8G8R8A8_UNORM, GpuDrawBatch::UiAtlasWidth,
                                         GpuDrawBatch::UiAtlasHeight, 1, kUiAtlasPitch};
        dest.SubresourceIndex = slice;
        list->CopyTextureRegion(&dest, 0, 0, 0, &src, nullptr);
    }
    Transition(list, uiAtlas_.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    uiAtlasState_ = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    uploadedUiRevision_ = batch.UiUploadRevision();
    return true;
}

bool GpuDraw12::Record(ID3D12GraphicsCommandList* list, unsigned slot, D3D12_CPU_DESCRIPTOR_HANDLE target,
                       unsigned width, unsigned height, const GpuDrawBatch& batch, float sdrWhiteNits,
                       const GameFrameView& gameFrame) {
    if (!Ready() || !list || slot >= frames_.size() || !width || !height || !batch.AcceptedAll()) return false;
    if (batch.Instances().empty()) return true;
    auto& frame = frames_[slot];
    const auto& operations = batch.LayerOperations();
    // 只有需要合成图层或修正表面采样坐标时才复制批次实例。
    // Copy batch instances only when adding layer composites or resolving surface sample coordinates.
    const bool needsGeometryScratch = std::any_of(operations.begin(), operations.end(), [](const auto& op) {
        return op.kind == CRIMSON_DRAW_LAYER_BEGIN || op.kind == CRIMSON_DRAW_SURFACE_REGION;
    });
    if (needsGeometryScratch)
        geometryScratch_.assign(batch.Instances().begin(), batch.Instances().end());
    const auto& geometry = needsGeometryScratch ? geometryScratch_ : batch.Instances();
    compositeScratch_.assign(operations.size(), 0xffffffffu);
    std::vector<unsigned>& compositeInstances = compositeScratch_;
    for (unsigned index = 0; index < operations.size(); ++index) {
        const auto& operation = operations[index];
        if (operation.kind != CRIMSON_DRAW_LAYER_BEGIN) continue;
        if (geometry.size() >= GpuDrawBatch::MaxInstances) return false;
        GpuDrawBatch::Instance composite{};
        composite.bounds[0] = (std::max)(0.0f, operation.layer.left);
        composite.bounds[1] = (std::max)(0.0f, operation.layer.top);
        composite.bounds[2] = (std::min)(float(width), operation.layer.right);
        composite.bounds[3] = (std::min)(float(height), operation.layer.bottom);
        composite.color[0] = composite.color[1] = composite.color[2] = 1.0f;
        composite.color[3] = operation.layer.opacity;
        composite.params[0] = 6.0f;
        composite.params[3] = static_cast<float>(operation.blend);
        // Layers use full-size targets. Sample only the clipped destination rectangle.
        composite.texture[0] = composite.bounds[0] / float(width);
        composite.texture[1] = composite.bounds[1] / float(height);
        composite.texture[2] = composite.bounds[2] / float(width);
        composite.texture[3] = composite.bounds[3] / float(height);
        compositeInstances[index] = static_cast<unsigned>(geometry.size());
        geometryScratch_.push_back(composite);
    }
    // 与 D3D11 同一套表面确保与采样折算：引用的每个名称按当前目标尺寸确保存在，SURFACE_REGION 占位
    // 实例的采样 UV 按表面实际尺寸折算，失败的采样命令记下跳过。只读的 "@background" 不走表面创建——
    // 它采样本帧的游戏帧副本，采样 UV 按副本实际尺寸折算，副本的 SRV 描述符按帧槽写入。
    // The same surface ensure and sampling fixup as D3D11: every referenced name is ensured at the current
    // target size, each SURFACE_REGION placeholder gets its sampling UVs from the surface's real size, and a
    // sampling command whose fixup fails is marked skipped. The read-only "@background" takes no surface
    // creation — it samples this frame's game-frame copy, with the sampling UVs computed from the copy's
    // real size and the copy's SRV descriptor written per frame slot.
    // 副本常驻 GENERIC_READ（含 PIXEL_SHADER_RESOURCE），采样前不需要状态迁移；格式与记录器目标一致
    // 才允许采样（与图层铺底同口径，色彩模式在录制与提交之间切换时调用方本就不传视图）。
    // The copy rests in GENERIC_READ (which includes PIXEL_SHADER_RESOURCE), so sampling needs no state
    // transition; sampling is allowed only when the format agrees with the recorder target (the same rule
    // as layer seeding — when the color mode switches between record and submit the caller passes no view).
    const bool gameFrameSampling = gameFrame.d3d12 && gameFrame.format == targetFormat_ &&
        gameFrame.width && gameFrame.height;
    regionSkippedScratch_.assign(operations.size(), false);
    std::vector<bool>& regionSkipped = regionSkippedScratch_;
    for (unsigned index = 0; index < operations.size(); ++index) {
        const auto& operation = operations[index];
        if (operation.kind != CRIMSON_DRAW_OFFSCREEN_BEGIN && operation.kind != CRIMSON_DRAW_SURFACE_REGION)
            continue;
        if (operation.surfaceName == kSurfaceBackground) {
            // OFFSCREEN_BEGIN 对 "@background" 在录制期已被拒绝（只读），这里只剩采样命令。
            // An OFFSCREEN_BEGIN on "@background" was already refused at record time (read-only), so only
            // sampling commands remain here.
            if (operation.kind != CRIMSON_DRAW_SURFACE_REGION) continue;
            if (!gameFrameSampling || operation.instanceIndex >= geometry.size() ||
                !FixupSurfaceRegionInstance(geometryScratch_[operation.instanceIndex], operation.surfaceSource,
                                            gameFrame.width, gameFrame.height)) {
                regionSkipped[index] = true;
                continue;
            }
            // 副本资源由所有帧槽共享，但每个槽有自己的描述符，指针变化（副本重建）时重写本槽那一份。
            // 槽持有旧副本的 COM 引用，旧副本释放后地址不会被新副本复用，指针比较因此不会误判。
            // The copy resource is shared by all frame slots, but each slot owns its descriptor; it is
            // rewritten for this slot when the pointer changes (the copy was rebuilt). The slot holds a COM
            // reference to the old copy, so a released copy's address cannot be reused by a new copy and the
            // pointer comparison cannot misfire.
            if (frame.gameFrameSrvResource.Get() != gameFrame.d3d12) {
                D3D12_SHADER_RESOURCE_VIEW_DESC view{};
                view.Format = gameFrame.format;
                view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
                view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                view.Texture2D.MipLevels = 1;
                auto srv = descriptors_->GetCPUDescriptorHandleForHeapStart();
                srv.ptr += size_t(GameFrameSrvIndex(slot)) * descriptorSize_;
                device_->CreateShaderResourceView(gameFrame.d3d12, &view, srv);
                frame.gameFrameSrvResource = gameFrame.d3d12;
            }
            continue;
        }
        if (!EnsureSurfaceTarget(operation.surfaceName, slot, width, height)) {
            if (operation.kind == CRIMSON_DRAW_SURFACE_REGION) regionSkipped[index] = true;
            continue;
        }
        if (operation.kind != CRIMSON_DRAW_SURFACE_REGION) continue;
        const auto found = surfaceTargets_.find(operation.surfaceName);
        // 表面创建失败时条目保留但纹理为空：按表面缺失处理，不能把空纹理交给下面的折算与渲染。
        // When surface creation failed the entry stays but the texture is null: treat it as a missing surface
        // and never hand the null texture to the fixup and rendering below.
        if (found == surfaceTargets_.end() || !found->second.texture ||
            operation.instanceIndex >= geometry.size() ||
            !FixupSurfaceRegionInstance(geometryScratch_[operation.instanceIndex], operation.surfaceSource,
                                        found->second.width, found->second.height)) {
            regionSkipped[index] = true;
        }
    }
    const unsigned glyphRows = batch.GlyphRows();
    const unsigned imageStart = batch.ImageFirstRow();
    const bool useAtlas = glyphRows || imageStart < GpuDrawBatch::AtlasHeight;
    if (!EnsureFrame(frame, slot, useAtlas, static_cast<unsigned>(geometry.size()))) return false;
    if (batch.ClipPathVertices().size() > frame.clipPathCapacity) {
        unsigned capacity = frame.clipPathCapacity;
        while (capacity < batch.ClipPathVertices().size())
            capacity = (std::min)(GpuDrawBatch::MaxClipPathVertices, capacity * 2u);
        Microsoft::WRL::ComPtr<ID3D12Resource> grown;
        if (!Buffer(device_.Get(), size_t(sizeof(Point)) * capacity, grown.GetAddressOf())) return false;
        frame.clipPathVertices = std::move(grown);
        frame.clipPathCapacity = capacity;
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = DXGI_FORMAT_UNKNOWN;
        view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Buffer.NumElements = frame.clipPathCapacity;
        view.Buffer.StructureByteStride = sizeof(Point);
        auto handle = descriptors_->GetCPUDescriptorHandleForHeapStart();
        handle.ptr += (slot * 3 + 2) * size_t(descriptorSize_);
        device_->CreateShaderResourceView(frame.clipPathVertices.Get(), &view, handle);
    }
    // 共享界面图集纹理数组在所有帧槽之间复用，仅在本批次的界面内容变化时重传；空批次也调用，保证纹理
    // 与本槽描述符就绪（t5 采样槽始终有效）。
    // The shared UI atlas texture array is reused by every frame slot and only re-sent when this batch's UI
    // content changes; it is called even for an empty batch so the texture and this slot's descriptor are
    // ready (the t5 sample slot always stays valid).
    if (!EnsureUiAtlas(list, slot, frame, batch)) return false;
    void* mapped = nullptr;
    const D3D12_RANGE noRead{};
    const size_t instanceBytes = geometry.size() * sizeof(GpuDrawBatch::Instance);
    if (FAILED(frame.instances->Map(0, &noRead, &mapped))) return false;
    std::memcpy(mapped, geometry.data(), instanceBytes);
    const D3D12_RANGE instancesWritten{0, instanceBytes};
    frame.instances->Unmap(0, &instancesWritten);
    if (!batch.ClipDescriptors().empty()) {
        if (FAILED(frame.clipDescriptors->Map(0, &noRead, &mapped))) return false;
        const size_t bytes = batch.ClipDescriptors().size() * sizeof(GpuDrawBatch::ClipDescriptor);
        std::memcpy(mapped, batch.ClipDescriptors().data(), bytes);
        const D3D12_RANGE written{0, bytes};
        frame.clipDescriptors->Unmap(0, &written);
    }
    if (!batch.ClipPathVertices().empty()) {
        if (FAILED(frame.clipPathVertices->Map(0, &noRead, &mapped))) return false;
        const size_t bytes = batch.ClipPathVertices().size() * sizeof(Point);
        std::memcpy(mapped, batch.ClipPathVertices().data(), bytes);
        const D3D12_RANGE written{0, bytes};
        frame.clipPathVertices->Unmap(0, &written);
    }
    // 从该帧槽上次上传的开放货架开始补传，同一货架内新增的字形也会被更新。
    // Start at the last open shelf uploaded to this slot so new glyphs on that shelf are included.
    const unsigned glyphUploadFrom =
        frame.uploadedGlyphGeneration == batch.GlyphGeneration() ? frame.uploadedGlyphShelfStart : 0u;
    const bool uploadGlyphs = glyphRows != 0 && frame.uploadedGlyphRevision != batch.GlyphRevision();
    if (uploadGlyphs || imageStart < GpuDrawBatch::AtlasHeight) {
        if (FAILED(frame.upload->Map(0, &noRead, &mapped))) return false;
        auto copyRows = [&](unsigned start, unsigned end) {
            if (end <= start) return;
            const size_t offset = size_t(kAtlasPitch) * start;
            std::memcpy(static_cast<std::uint8_t*>(mapped) + offset, batch.Atlas().data() + offset,
                        size_t(kAtlasPitch) * (end-start));
        };
        if (uploadGlyphs) copyRows(glyphUploadFrom, batch.GlyphAtlasEnd());
        copyRows(imageStart, GpuDrawBatch::AtlasHeight);
        frame.upload->Unmap(0, nullptr);
        if (frame.initialized)
            Transition(list, frame.atlas.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION src{};
        src.pResource = frame.upload.Get();
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        D3D12_TEXTURE_COPY_LOCATION dest{};
        dest.pResource = frame.atlas.Get();
        auto uploadRows = [&](unsigned start, unsigned end) {
            if (end <= start) return;
            src.PlacedFootprint.Offset = UINT64(kAtlasPitch) * start;
            src.PlacedFootprint.Footprint = {DXGI_FORMAT_B8G8R8A8_UNORM, GpuDrawBatch::AtlasWidth, end-start, 1, kAtlasPitch};
            list->CopyTextureRegion(&dest, 0, start, 0, &src, nullptr);
        };
        if (uploadGlyphs) uploadRows(glyphUploadFrom, batch.GlyphAtlasEnd());
        uploadRows(imageStart, GpuDrawBatch::AtlasHeight);
        Transition(list, frame.atlas.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        frame.initialized = true;
        if (uploadGlyphs) {
            frame.uploadedGlyphRevision = batch.GlyphRevision();
            frame.uploadedGlyphShelfStart = batch.GlyphShelfStart();
            frame.uploadedGlyphGeneration = batch.GlyphGeneration();
        }
    }
    auto heap = descriptors_.Get();
    auto srv = heap->GetGPUDescriptorHandleForHeapStart();
    srv.ptr += slot * 3 * size_t(descriptorSize_);
    const D3D12_VIEWPORT viewport{0, 0, float(width), float(height), 0, 1};
    const D3D12_RECT clip{0, 0, LONG(width), LONG(height)};
    const float constants[]{float(width), float(height), sdrWhiteNits, 0.f};
    list->SetDescriptorHeaps(1, &heap);
    list->SetGraphicsRootSignature(root_.Get());
    list->SetPipelineState(blendPipelines_[0].Get());
    list->SetGraphicsRootShaderResourceView(0, frame.instances->GetGPUVirtualAddress());
    list->SetGraphicsRootDescriptorTable(1, srv);
    list->SetGraphicsRoot32BitConstants(2, 4, constants, 0);
    auto clipSrv = heap->GetGPUDescriptorHandleForHeapStart();
    clipSrv.ptr += (slot * 3 + 1) * size_t(descriptorSize_);
    list->SetGraphicsRootDescriptorTable(4, clipSrv);
    // 界面图集纹理数组的 SRV 按帧槽隔离（见 UiAtlasSrvIndex）：加片重建共用纹理数组时各槽渐进切换自己的
    // 描述符。它绑定到根参数 5（着色器 t5），整个 Record 恒定，每段绘制随主根签名参数一起重新绑定。
    // The UI atlas texture array's SRV is isolated per frame slot (see UiAtlasSrvIndex): when adding slices
    // rebuilds the shared texture array, slots switch their own descriptors over one by one. It binds to root
    // parameter 5 (shader t5), constant for the whole Record, and is re-bound with every draw range along with
    // the rest of the main root signature's arguments.
    const D3D12_GPU_DESCRIPTOR_HANDLE uiArraySrv = SrvTable(UiAtlasSrvIndex(slot));
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &clip);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const auto drawRange = [&](unsigned first, unsigned last, D3D12_CPU_DESCRIPTOR_HANDLE destination,
                               D3D12_GPU_DESCRIPTOR_HANDLE texture, bool bindTexture) {
        if (last <= first) return;
        // 滤镜通行会换掉根签名并改写根参数 0 与 1，而根参数是按序号保存的，切回主根签名不会恢复它们；
        // 因此每段绘制把主根签名的全部参数重新绑定一遍，任何中间通行都不可能留下陈旧状态。
        // A filter pass replaces the root signature and rewrites root arguments 0 and 1, and root arguments are
        // stored by index, so switching the signature back does not restore them; every draw range therefore
        // re-binds all of the main root signature's arguments and no intermediate pass can leave stale state.
        list->SetGraphicsRootSignature(root_.Get());
        list->SetGraphicsRootDescriptorTable(1, srv);
        list->SetGraphicsRoot32BitConstants(2, 4, constants, 0);
        list->SetGraphicsRootDescriptorTable(4, clipSrv);
        list->SetGraphicsRootDescriptorTable(5, uiArraySrv);
        list->OMSetRenderTargets(1, &destination, FALSE, nullptr);
        list->SetGraphicsRootDescriptorTable(3, bindTexture ? texture : srv);
        while (first < last) {
            const unsigned mode = static_cast<unsigned>(geometry[first].params[3]);
            unsigned count = 1;
            while (first + count < last && static_cast<unsigned>(geometry[first + count].params[3]) == mode) ++count;
            list->SetPipelineState(blendPipelines_[mode < kBlendModeCount ? mode : 0].Get());
            list->SetGraphicsRootShaderResourceView(
                0, frame.instances->GetGPUVirtualAddress() + std::uint64_t(first) * sizeof(GpuDrawBatch::Instance));
            list->DrawInstanced(6, count, 0, 0);
            first += count;
        }
    };
    const auto layerSrv = [&](unsigned depth) {
        auto handle = heap->GetGPUDescriptorHandleForHeapStart();
        handle.ptr += (frames_.size() * 3 + 1 + slot * CRIMSON_MAX_LAYER_DEPTH + depth) * size_t(descriptorSize_);
        return handle;
    };
    const auto layerRtv = [&](unsigned depth) {
        auto handle = layerRtvs_->GetCPUDescriptorHandleForHeapStart();
        const auto increment = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        handle.ptr += (slot * CRIMSON_MAX_LAYER_DEPTH + depth) * size_t(increment);
        return handle;
    };
    // 与 D3D11 同口径：activeSurface 是当前绑定为渲染目标的命名表面名称，采样它构成非法反馈环，据此跳过。
    // Same rule as D3D11: activeSurface names the named surface currently bound as the render target; sampling
    // it would be an illegal feedback loop and is skipped on that basis.
    std::function<bool(unsigned, unsigned, unsigned, unsigned, D3D12_CPU_DESCRIPTOR_HANDLE, unsigned,
                       const std::string&)> renderSegment;
    renderSegment = [&](unsigned opFirst, unsigned opLast, unsigned instanceFirst, unsigned instanceLast,
                        D3D12_CPU_DESCRIPTOR_HANDLE destination, unsigned depth,
                        const std::string& activeSurface) {
        unsigned cursor = instanceFirst;
        unsigned op = opFirst;
        while (op < opLast) {
            const auto& operation = operations[op];
            if (operation.kind == CRIMSON_DRAW_SURFACE_REGION) {
                // 与 D3D11 同款：先按界面图集画完之前的内容，再单独绑定命名表面采样这一个实例。
                // Same as D3D11: flush the preceding content against the UI atlas, then draw this one instance
                // with the named surface bound.
                drawRange(cursor, operation.instanceIndex, destination, srv, false);
                if (operation.surfaceName == kSurfaceBackground) {
                    // 与 D3D11 同口径：只读的 "@background" 采样本帧游戏帧副本，副本常驻 GENERIC_READ
                    // （含 PIXEL_SHADER_RESOURCE），采样前无需状态迁移；副本在本次 Record 里不作为渲染
                    // 目标绑定，不存在反馈环。副本取不到时按既有降级口径跳过并只记录一次原因。
                    // Same rule as D3D11: the read-only "@background" samples this frame's game-frame copy,
                    // which rests in GENERIC_READ (including PIXEL_SHADER_RESOURCE), so sampling needs no
                    // state transition; the copy is never bound as a render target inside this Record, so no
                    // feedback loop is possible. A missing copy skips the sample under the existing degrade
                    // rule with the reason logged once.
                    if (!regionSkipped[op] && gameFrameSampling) {
                        drawRange(operation.instanceIndex, operation.instanceIndex + 1, destination,
                                  SrvTable(GameFrameSrvIndex(slot)), true);
                    } else {
                        LogLayerDegrade(LayerDegrade::SurfaceSample);
                    }
                } else {
                    const auto found = surfaceTargets_.find(operation.surfaceName);
                    // 创建失败留下的空纹理条目按表面缺失处理，不能 Transition 或采样空纹理。
                    // An entry with a null texture left by a failed creation is treated as a missing surface; a
                    // null texture must never be transitioned or sampled.
                    if (!regionSkipped[op] && found != surfaceTargets_.end() && found->second.texture &&
                        operation.surfaceName != activeSurface) {
                        auto& surface = found->second;
                        if (surface.state != D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) {
                            Transition(list, surface.texture.Get(), surface.state,
                                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                            surface.state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
                        }
                        drawRange(operation.instanceIndex, operation.instanceIndex + 1, destination,
                                  SrvTable(SurfaceSrvIndex(slot, SurfaceIndex(operation.surfaceName))), true);
                    } else {
                        LogLayerDegrade(LayerDegrade::SurfaceSample);
                    }
                }
                cursor = operation.instanceIndex + 1;
                ++op;
                continue;
            }
            if (operation.kind == CRIMSON_DRAW_OFFSCREEN_BEGIN) {
                if (operation.endOperationIndex >= opLast || operation.endOperationIndex <= op) return false;
                drawRange(cursor, operation.instanceIndex, destination, srv, false);
                const auto found = surfaceTargets_.find(operation.surfaceName);
                // 创建失败留下的空纹理条目同样按表面缺失走降级路径。
                // An entry with a null texture left by a failed creation takes the same degrade path as a
                // missing surface.
                if (found == surfaceTargets_.end() || !found->second.texture) {
                    // 与 D3D11 同一套退化规则：取不到表面时内容直接画进父目标，只报一次原因；前缀已经
                    // 冲刷过，从作用域起点接着画。
                    // The same degrade rule as D3D11: without a surface the content goes straight into the
                    // parent target and the reason is logged once; the prefix was flushed, so drawing resumes
                    // at the scope start.
                    LogLayerDegrade(LayerDegrade::SurfaceTarget);
                    drawRange(operation.instanceIndex, operation.endInstanceIndex, destination, srv,
                              false);
                    cursor = operation.endInstanceIndex;
                    op = operation.endOperationIndex + 1;
                    continue;
                }
                auto& surface = found->second;
                if (surface.state != D3D12_RESOURCE_STATE_RENDER_TARGET) {
                    Transition(list, surface.texture.Get(), surface.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
                    surface.state = D3D12_RESOURCE_STATE_RENDER_TARGET;
                }
                if (operation.clearSurface) {
                    // 清屏色按预乘 BGRA 原样写入，与 D3D11 与无头光栅器逐字节一致。
                    // The clear color is written verbatim as premultiplied BGRA, byte-identical to D3D11 and the
                    // headless rasterizer.
                    const float clear[4]{operation.clearColor.r / 255.f, operation.clearColor.g / 255.f,
                                         operation.clearColor.b / 255.f, operation.clearColor.a / 255.f};
                    auto rtv = layerRtvs_->GetCPUDescriptorHandleForHeapStart();
                    rtv.ptr += size_t(SurfaceRtvIndex(slot, SurfaceIndex(operation.surfaceName))) *
                        size_t(device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV));
                    list->ClearRenderTargetView(rtv, clear, 0, nullptr);
                }
                // 离屏作用域不消耗图层深度，与 D3D11 同口径。
                // An offscreen scope consumes no layer depth, same rule as D3D11.
                auto surfaceRtv = layerRtvs_->GetCPUDescriptorHandleForHeapStart();
                surfaceRtv.ptr += size_t(SurfaceRtvIndex(slot, SurfaceIndex(operation.surfaceName))) *
                    size_t(device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV));
                if (!renderSegment(op + 1, operation.endOperationIndex, operation.instanceIndex,
                                   operation.endInstanceIndex, surfaceRtv, depth,
                                   operation.surfaceName)) return false;
                cursor = operation.endInstanceIndex;
                op = operation.endOperationIndex + 1;
                continue;
            }
            const auto& layer = operation;
            if (layer.kind != CRIMSON_DRAW_LAYER_BEGIN || layer.endOperationIndex >= opLast ||
                layer.endOperationIndex <= op) return false;
            drawRange(cursor, layer.instanceIndex, destination, srv, false);
            if (layer.filtersRejected)
                LogLayerDegrade(layer.filtersMalformed ? LayerDegrade::FilterDecl
                                                       : LayerDegrade::FilterChain);
            // 与 D3D11 同一套规则：声明游戏帧底图的层在本帧副本确实拷下、且格式与尺寸都和层目标一致时，
            // 把整帧副本铺进层目标（背景模糊）；HDR PQ 下后端已在采集时把副本转成一致的 BGRA8，格式校验
            // 保留作防线；取不到或格式仍不符时内容直接画进父目标，只报一次原因。
            // Same rule as D3D11: a layer declaring the game-frame backdrop seeds its layer target from the
            // copy really taken this frame when format and size both match; under HDR PQ the backend now
            // converts the copy to the matching BGRA8 at capture time and the format check stays as a guard;
            // otherwise the content goes straight into the parent target with the reason logged once.
            const bool wantsGameFrame = layer.layer.include_game_frame != 0;
            const bool seedGameFrame = wantsGameFrame && gameFrame.d3d12 &&
                gameFrame.format == targetFormat_ && gameFrame.width == width && gameFrame.height == height;
            if ((wantsGameFrame && !seedGameFrame) || !EnsureLayerTarget(frame, slot, depth, width, height)) {
                LogLayerDegrade(wantsGameFrame && !seedGameFrame ? LayerDegrade::GameFrame
                                                                 : LayerDegrade::LayerTarget);
                if (!layer.skipWhenUnsupported)
                    drawRange(cursor, layer.endInstanceIndex, destination, srv, false);
                cursor = layer.endInstanceIndex;
                op = layer.endOperationIndex + 1;
                continue;
            }
            if (frame.layerTargets[depth].state != D3D12_RESOURCE_STATE_RENDER_TARGET) {
                Transition(list, frame.layerTargets[depth].texture.Get(), frame.layerTargets[depth].state,
                           D3D12_RESOURCE_STATE_RENDER_TARGET);
                frame.layerTargets[depth].state = D3D12_RESOURCE_STATE_RENDER_TARGET;
            }
            const auto rtv = layerRtv(depth);
            if (seedGameFrame) {
                // 副本常驻 GENERIC_READ（含 COPY_SOURCE），直接当拷贝源；层目标绕一圈 COPY_DEST 后回到
                // RENDER_TARGET。拷贝前把主根签名与采样描述符表重新绑定（滤镜通行可能换走了根签名），
                // 避免层目标还挂在采样槽上被写入。
                // The copy rests in GENERIC_READ (which includes COPY_SOURCE) and is used directly as the
                // copy source; the layer target round-trips through COPY_DEST back to RENDER_TARGET. The main
                // root signature and the sample descriptor table are re-bound first (a filter pass may have
                // swapped the signature), so the layer target is not written while still bound for sampling.
                list->SetGraphicsRootSignature(root_.Get());
                list->SetGraphicsRootDescriptorTable(3, srv);
                auto& layerTarget = frame.layerTargets[depth];
                Transition(list, layerTarget.texture.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                           D3D12_RESOURCE_STATE_COPY_DEST);
                layerTarget.state = D3D12_RESOURCE_STATE_COPY_DEST;
                list->CopyResource(layerTarget.texture.Get(), gameFrame.d3d12);
                Transition(list, layerTarget.texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                           D3D12_RESOURCE_STATE_RENDER_TARGET);
                layerTarget.state = D3D12_RESOURCE_STATE_RENDER_TARGET;
            } else {
                const float clear[4]{};
                list->ClearRenderTargetView(rtv, clear, 0, nullptr);
            }
            // 图层内容渲染时绑定的是图层暂存而不是命名表面，因此反馈保护的活跃表面清空，与 D3D11 同口径。
            // While layer content renders, the bound target is the layer scratch rather than a named surface,
            // so the feedback guard's active surface clears, same rule as D3D11.
            if (!renderSegment(op + 1, layer.endOperationIndex, layer.instanceIndex,
                               layer.endInstanceIndex, rtv, depth + 1, std::string())) return false;
            // 内容画完、合成之前跑滤镜链；投影写进父目标，因此位于随后的合成之下。
            // The filter chain runs after the content and before the composite; the shadow writes into the
            // parent target and therefore sits beneath the later composite.
            // 与 D3D11 一致：滤镜链中途失败时保留层内容，合成照常进行，只是不带剩下的滤镜。
            // Same as D3D11: a mid-chain failure keeps the layer content and the composite still happens,
            // just without the remaining filters.
            if (!ApplyLayerFilters(list, frame, slot, depth, layer, width, height, destination))
                LogLayerDegrade(LayerDegrade::FilterChain);
            // Filter passes narrow both rasterizer rectangles to their working region.
            // Restore the parent coordinates even if a later pass failed.
            if (layer.layer.filter_count) {
                list->RSSetViewports(1, &viewport);
                list->RSSetScissorRects(1, &clip);
            }
            Transition(list, frame.layerTargets[depth].texture.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            frame.layerTargets[depth].state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            const unsigned composite = compositeInstances[op];
            drawRange(composite, composite + 1, destination, layerSrv(depth), true);
            cursor = layer.endInstanceIndex;
            op = layer.endOperationIndex + 1;
        }
        drawRange(cursor, instanceLast, destination, srv, false);
        return true;
    };
    return renderSegment(0, static_cast<unsigned>(operations.size()), 0,
                         static_cast<unsigned>(batch.Instances().size()), target, 0, std::string());
}

}
