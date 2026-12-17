#include "cmm_gpu_draw.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <cmath>
#include <cstring>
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

std::uint64_t NextAtlasRevision() {
    static std::atomic<std::uint64_t> revision{0};
    return 1 + revision.fetch_add(1, std::memory_order_relaxed);
}

bool Valid(const CrimsonDrawCommand& command) {
    return command.kind >= CRIMSON_DRAW_TEXT_UTF8 && command.kind <= CRIMSON_DRAW_FILL_RECT_GRADIENT &&
        std::isfinite(command.left) && std::isfinite(command.top) &&
        std::isfinite(command.right) && std::isfinite(command.bottom) &&
        std::isfinite(command.stroke_width) && command.stroke_width >= 0 &&
        std::isfinite(command.radius) && command.radius >= 0 &&
        (command.kind == CRIMSON_DRAW_LINE || (command.left < command.right && command.top < command.bottom));
}

// 形状以像素距离计算覆盖率。图像和字形共用预乘 BGRA 图集。
// Shapes use pixel-distance coverage. Images and glyphs share a premultiplied BGRA atlas.
constexpr char kShader[] = R"hlsl(
struct Instance {
    float4 bounds;
    float4 color;
    float4 params;
    float4 uvRect;
    float4 clip;
};
StructuredBuffer<Instance> instances : register(t0);
Texture2D<float4> atlas : register(t1);
Texture2D<float4> uiAtlas : register(t2);
SamplerState sampler0 : register(s0);
cbuffer Frame : register(b0) { float2 size; float white; float pad; };
struct Vertex {
    float4 position : SV_POSITION;
    nointerpolation uint shapeId : INDEX;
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
    } else if (kind == 4 && item.params.y > 0) {
        position += lerp(-1.0, 1.0, uv);
    } else if (kind < 2) {
        float pad = 1.0 + item.params.y * 0.5;
        position += lerp(-pad, pad, uv);
    }
    Vertex output;
    output.position = float4(position / size * float2(2, -2) + float2(-1, 1), 0, 1);
    output.shapeId = id;
    return output;
}
float3 LinearSrgb(float3 value) {
    return lerp(pow((value + 0.055) / 1.055, 2.4), value / 12.92, step(value, 0.04045));
}
float GlyphFilter(Instance item, float2 p, bool blur) {
    const float2 stepUV = (item.uvRect.zw - item.uvRect.xy) / (item.bounds.zw - item.bounds.xy);
    float coverage = 0;
    [unroll] for (int y = -1; y <= 1; ++y) {
        [unroll] for (int x = -1; x <= 1; ++x) {
            float2 q = p + float2(x, y);
            float2 uv = item.uvRect.xy + (q - item.bounds.xy) * stepUV;
            float a = atlas.SampleLevel(sampler0, uv, 0).a;
            if (any(q < item.bounds.xy) || any(q >= item.bounds.zw)) a = 0;
            float weight = (x == 0 ? 2 : 1) * (y == 0 ? 2 : 1) / 16.0;
            coverage = blur ? coverage + a * weight : max(coverage, a);
        }
    }
    return coverage;
}
float4 PS(Vertex input) : SV_TARGET {
    Instance item = instances[input.shapeId];
    float kind = item.params.x;
    float2 p = input.position.xy;
    if (item.clip.z > item.clip.x && (any(p < item.clip.xy) || any(p >= item.clip.zw))) discard;
    float4 color = item.color;
    if (kind == 6) {
        float2 t = (p - item.bounds.xy) / (item.bounds.zw - item.bounds.xy);
        float2 edge = min(0.5 / 2048.0, (item.uvRect.zw - item.uvRect.xy) * 0.5);
        float2 uv = clamp(lerp(item.uvRect.xy, item.uvRect.zw, t), item.uvRect.xy + edge, item.uvRect.zw - edge);
        float4 texel = uiAtlas.Sample(sampler0, uv);
        color = float4(texel.rgb / max(texel.a, 0.00001) * item.color.rgb, texel.a * item.color.a);
        if (white > 0) color.rgb = LinearSrgb(color.rgb) * (white / 80.0);
        return float4(color.rgb * color.a, color.a);
    }
    if (kind == 5) {
        float2 span = item.bounds.zw - item.bounds.xy;
        float t = item.params.z > 0.5
            ? saturate((p.y - item.bounds.y) / max(span.y, 0.0001))
            : saturate((p.x - item.bounds.x) / max(span.x, 0.0001));
        color = lerp(item.color, item.uvRect, t);
    } else if (kind >= 3) {
        float2 t = (p - item.bounds.xy) / (item.bounds.zw - item.bounds.xy);
        float2 uv = lerp(item.uvRect.xy, item.uvRect.zw, t);
        if (kind == 3) {
            const float halfTexel = 0.5 / 2048.0;
            uv = clamp(uv, item.uvRect.xy + halfTexel, item.uvRect.zw - halfTexel);
        }
        float4 texel = atlas.Sample(sampler0, uv);
        if (kind == 4) {
            float coverage = texel.a;
            if (item.params.y == 1) coverage = GlyphFilter(item, p, true);
            if (item.params.y == 2) {
                // Overlapping outlines share one pixel. Only the first quad blends it.
                coverage = GlyphFilter(item, p, false);
                for (uint i = uint(item.params.z); i < uint(item.params.w); ++i) {
                    if (i == input.shapeId) continue;
                    Instance other = instances[i];
                    if (any(p < other.bounds.xy - 1) || any(p >= other.bounds.zw + 1)) continue;
                    if (i < input.shapeId) discard;
                    coverage = max(coverage, GlyphFilter(other, p, false));
                }
            }
            color.a *= coverage;
        }
        else color = float4(texel.rgb / max(texel.a, 0.00001), texel.a);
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
        color.a *= saturate(0.5 - (stroke > 0 ? abs(distance0) - stroke * 0.5 : distance0));
    }
    if (white > 0) color.rgb = LinearSrgb(color.rgb) * (white / 80.0);
    return float4(color.rgb * color.a, color.a);
}
)hlsl";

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
    glyphs_.clear();
    glyphX_ = glyphY_ = glyphRowHeight_ = 0;
}

void GpuDrawBatch::Begin(NativeFont* font) {
    SetFont(font);
    if (glyphY_ + glyphRowHeight_ > AtlasHeight / 2) {
        glyphRevision_ = NextAtlasRevision();
        glyphs_.clear();
        glyphX_ = glyphY_ = glyphRowHeight_ = 0;
    }
    instances_.clear();
    for (auto& image : images_) image.second.draws.clear();
    imageX_ = imageRowHeight_ = 0;
    imageY_ = AtlasHeight;
    glyphRows_ = 0;
    acceptedAll_ = true;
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
    Quad(command.left, command.top, command.right, command.bottom, {255,255,255,255}, 3, 0, 0, &region);
    return true;
}

// 渐变命令复用既有 Gradient 发射器：包围框取命令边界，色标与轴向取追加字段。
// Gradient commands reuse the existing Gradient emitter, taking bounds from the command and the second stop and
// axis from the appended fields.
bool GpuDrawBatch::AddGradient(const CrimsonDrawCommand& command) {
    return Gradient(command.left, command.top, command.right, command.bottom,
                    command.color, command.color_secondary, command.gradient_vertical != 0.f);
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

bool GpuDrawBatch::AddText(const CrimsonDrawCommand& command) {
    if (!font_) return false;
    const CrimsonDrawTextParams defaults{18.f, nullptr, 0, 0, 0, nullptr};
    const auto& style = command.text_style ? *command.text_style : defaults;
    std::string converted;
    std::string_view text;
    if (command.kind == CRIMSON_DRAW_TEXT_UTF8) {
        if (!command.utf8) return false;
        const size_t length = strnlen(command.utf8, 65537);
        if (length > 65536) return false;
        text = {command.utf8, length};
    } else {
        if (!command.wide) return false;
        const size_t length = wcsnlen(command.wide, 16385);
        if (length > 16384) return false;
        if (length) {
            const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, command.wide,
                static_cast<int>(length), nullptr, 0, nullptr, nullptr);
            if (size <= 0) return false;
            converted.resize(size);
            if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, command.wide, static_cast<int>(length),
                                    converted.data(), size, nullptr, nullptr)) return false;
        }
        text = converted;
    }
    const float fontSize = style.font_size > 0 ? style.font_size : defaults.font_size;
    if (!std::isfinite(fontSize) || fontSize < 1.f || fontSize > 512.f) return false;
    const float line = fontSize * 1.2f;
    const auto lineCount = 1 + std::count(text.begin(), text.end(), '\n');
    const float freeHeight = (std::max)(0.f, command.bottom - command.top - line * float(lineCount));
    float top = command.top + freeHeight * (style.paragraph_alignment == 1 ? .5f : style.paragraph_alignment == 2 ? 1.f : 0.f);
    while (!text.empty() && top < command.bottom) {
        const size_t end = text.find('\n');
        auto segment = text.substr(0, end);
        if (!segment.empty() && segment.back() == '\r') segment.remove_suffix(1);
        if (!TextLine(segment, command, style, top, fontSize)) return false;
        if (end == std::string_view::npos) break;
        text.remove_prefix(end + 1);
        top += line;
    }
    return true;
}

bool GpuDrawBatch::TextLine(std::string_view text, const CrimsonDrawCommand& command,
                           const CrimsonDrawTextParams& style, float top, float fontSize) {
    if (!font_->ShapeLine(text, fontSize, shaped_)) return false;
    float advance = 0;
    for (const auto& glyph : shaped_) advance += glyph.advance;
    const float freeWidth = (std::max)(0.f, command.right - command.left - advance);
    const float x = command.left + freeWidth * (style.text_alignment == 1 ? .5f : style.text_alignment == 2 ? 1.f : 0.f);
    const float baseline = top + fontSize;
    const auto color = style.color ? *style.color : CrimsonColorRGBA{255,255,255,255};
    for (const auto& glyph : shaped_) {
        const GlyphKey key{font_->Id(), std::uint32_t(std::lround(fontSize * 64.f)), glyph.index};
        auto entry = glyphs_.find(key);
        if (entry == glyphs_.end()) {
            GlyphMask mask;
            if (!font_->Rasterize(glyph.index, fontSize, mask)) return false;
            Region region{};
            if (!mask.width || !mask.height) continue;
            if (!Allocate(mask.width, mask.height, region)) return false;
            PutGlyph(region, mask);
            entry = glyphs_.emplace(key, CachedGlyph{region, mask.left, mask.top}).first;
        }
        const auto& cached = entry->second;
        const auto& region = cached.region;
        const float glyphX = x + glyph.x + float(cached.left);
        const float glyphY = baseline + glyph.y - float(cached.top);
        if (glyphX >= command.right || glyphY >= command.bottom) continue;
        if (instances_.size() + (style.shadowed ? 2 : 1) > MaxInstances) return false;
        if (style.shadowed)
            Quad(glyphX+2, glyphY+2, glyphX+2+float(region.width), glyphY+2+float(region.height),
                 {24,24,24,color.a}, 4, 0, 0, &region, &command);
        Quad(glyphX, glyphY, glyphX+float(region.width), glyphY+float(region.height), color, 4, 0, 0, &region, &command);
    }
    return true;
}

bool GpuDrawBatch::Append(const CrimsonDrawCommand* commands, std::uint32_t count) {
    if (!commands || !count || count > CRIMSON_DRAW_MAX_COMMANDS) return acceptedAll_ = false;
    const size_t begin = instances_.size();
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto& c = commands[i];
        if (!Valid(c) || instances_.size() >= MaxInstances ||
            !(c.kind == CRIMSON_DRAW_FILL_RECT_GRADIENT ? AddGradient(c) :
              c.kind == CRIMSON_DRAW_BGRA ? AddImage(c) :
              c.kind <= CRIMSON_DRAW_TEXT_WIDE ? AddText(c) : AddShape(c))) {
            instances_.resize(begin);
            return acceptedAll_ = false;
        }
    }
    return true;
}

bool GpuDrawBatch::Gradient(float left, float top, float right, float bottom,
                            CrimsonColorRGBA start, CrimsonColorRGBA end, bool vertical) {
    if (!std::isfinite(left) || !std::isfinite(top) || !std::isfinite(right) || !std::isfinite(bottom))
        return acceptedAll_ = false;
    if (right <= left || bottom <= top) return true;
    if (instances_.size() >= MaxInstances) return acceptedAll_ = false;
    Instance instance{{left, top, right, bottom},
        {start.r / 255.f, start.g / 255.f, start.b / 255.f, start.a / 255.f},
        {5.f, 0.f, vertical ? 1.f : 0.f, 0.f},
        {end.r / 255.f, end.g / 255.f, end.b / 255.f, end.a / 255.f}, {}};
    instances_.push_back(instance);
    return true;
}

bool GpuDrawBatch::AllocateUi(unsigned width, unsigned height, Region& region) {
    if (uiX_ + width > UiAtlasWidth) {
        uiY_ += uiRowHeight_;
        uiX_ = uiRowHeight_ = 0;
    }
    if (uiY_ + height > UiAtlasHeight) return false;
    region = {uiX_, uiY_, width, height};
    uiX_ += width;
    uiRowHeight_ = (std::max)(uiRowHeight_, height);
    return true;
}

// Drop only unused regions. Relocate any UVs already emitted in this batch before
// the old pixels go away, including when a new menu opens on a nearly full atlas.
bool GpuDrawBatch::RepackUi(unsigned width, unsigned height, Region& region) {
    CachedImage incoming{{0, 0, width, height}};
    std::vector<CachedImage*> live{&incoming};
    for (auto it = images_.begin(); it != images_.end();) {
        if (it->second.draws.empty()) it = images_.erase(it);
        else {
            live.push_back(&it->second);
            ++it;
        }
    }
    std::sort(live.begin(), live.end(), [](auto* a, auto* b) { return a->region.height > b->region.height; });
    std::vector<Region> packed(live.size());
    uiX_ = uiY_ = uiRowHeight_ = 0;
    for (size_t i = 0; i < live.size(); ++i) {
        const Region old = live[i]->region;
        if (!AllocateUi(old.width, old.height, packed[i])) {
            uiY_ = UiAtlasHeight;
            return false;
        }
    }

    std::vector<std::uint8_t> next(uiAtlas_.size());
    for (size_t i = 0; i < live.size(); ++i) {
        auto& image = *live[i];
        const Region dst = packed[i];
        if (&image == &incoming) {
            region = dst;
            continue;
        }
        const Region old = image.region;
        for (unsigned y = 0; y < old.height; ++y)
            std::memcpy(next.data() + size_t(dst.y + y) * kUiAtlasPitch + dst.x * 4,
                        uiAtlas_.data() + size_t(old.y + y) * kUiAtlasPitch + old.x * 4, old.width * 4);
        for (auto index : image.draws) {
            auto& uv = instances_[index].texture;
            const float dx = (float(dst.x) - old.x) / UiAtlasWidth;
            const float dy = (float(dst.y) - old.y) / UiAtlasHeight;
            uv[0] += dx; uv[2] += dx;
            uv[1] += dy; uv[3] += dy;
        }
        image.region = dst;
    }
    uiAtlas_.swap(next);
    return true;
}

bool GpuDrawBatch::UiQuad(std::uint64_t id, std::uint64_t revision, const std::uint8_t* pixels,
                          unsigned width, unsigned height, const Rect& destination, const Rect& source,
                          Color tint, const Rect& clip) {
    if (!pixels || !id || !std::isfinite(destination.left) || !std::isfinite(destination.top) ||
        !std::isfinite(destination.right) || !std::isfinite(destination.bottom)) return acceptedAll_ = false;
    if (destination.Empty() || clip.Empty() || tint.a <= 0) return true;
    if (instances_.size() >= MaxInstances) return acceptedAll_ = false;
    const float left = (std::max)(0.f, source.left), top = (std::max)(0.f, source.top);
    const float right = (std::min)(float(width), source.right), bottom = (std::min)(float(height), source.bottom);
    if (right <= left || bottom <= top) return true;
    // Keep one neighboring texel for linear interpolation at the edge of a sprite.
    const unsigned x = unsigned((std::max)(0.f, left - 1)), y = unsigned((std::max)(0.f, top - 1));
    const unsigned w = (std::min)(width, unsigned(std::ceil(right)) + 1) - x;
    const unsigned h = (std::min)(height, unsigned(std::ceil(bottom)) + 1) - y;
    if (w > UiAtlasWidth || h > UiAtlasHeight) return false;
    const std::array<std::uint64_t, 4> key{id, revision, (std::uint64_t(x) << 32) | y, (std::uint64_t(w) << 32) | h};
    auto found = images_.find(key);
    if (found == images_.end()) {
        if (uiAtlas_.empty()) uiAtlas_.resize(size_t(kUiAtlasPitch) * UiAtlasHeight);
        Region region{};
        if (!AllocateUi(w, h, region) && !RepackUi(w, h, region)) return false;
        for (unsigned row = 0; row < h; ++row)
            std::memcpy(uiAtlas_.data() + size_t(region.y + row) * kUiAtlasPitch + region.x * 4,
                        pixels + (size_t(y + row) * width + x) * 4, w * 4);
        found = images_.emplace(key, CachedImage{region}).first;
        uiRevision_ = NextAtlasRevision();
    }
    auto& image = found->second;
    const float u = float(image.region.x) - x, v = float(image.region.y) - y;
    image.draws.push_back(instances_.size());
    instances_.push_back({{destination.left, destination.top, destination.right, destination.bottom},
        {tint.r, tint.g, tint.b, tint.a}, {6.f, 0.f, 0.f, 0.f},
        {(u + left) / UiAtlasWidth, (v + top) / UiAtlasHeight, (u + right) / UiAtlasWidth, (v + bottom) / UiAtlasHeight},
        {clip.left, clip.top, clip.right, clip.bottom}});
    return true;
}

bool GpuDrawBatch::AddLayout(const TextLayout& layout, float originX, float originY, float scale,
                             CrimsonColorRGBA color, const Rect& clip, int decoration, float shadowAlpha, float strokeAlpha) {
    if (!fonts_ || !layout.Valid()) return false;
    if (!std::isfinite(scale) || scale <= 0.f || scale > 16.f) return false;
    const float size = layout.Size() * scale;
    if (!std::isfinite(size) || size < 1.f || size > 512.f) return false;
    CrimsonDrawCommand clipCommand{};
    clipCommand.left = clip.left;
    clipCommand.top = clip.top;
    clipCommand.right = clip.right;
    clipCommand.bottom = clip.bottom;

    const auto emit = [&](float offsetX, float offsetY, CrimsonColorRGBA tint, float filter) {
        if (!tint.a) return true;
        for (const auto& line : layout.Lines()) {
            const size_t first = instances_.size();
            const float baseline = originY + (line.top + line.baseline) * scale + offsetY;
            for (const auto& placed : line.glyphs) {
                NativeFont* face = fonts_->Font(placed.font);
                if (!face) continue;
                const GlyphKey key{face->Id(), std::uint32_t(std::lround(size * 64.f)), placed.index};
                auto entry = glyphs_.find(key);
                if (entry == glyphs_.end()) {
                    GlyphMask mask;
                    if (!face->Rasterize(placed.index, size, mask)) return false;
                    if (!mask.width || !mask.height) continue;
                    Region region{};
                    if (!Allocate(mask.width, mask.height, region)) return false;
                    PutGlyph(region, mask);
                    entry = glyphs_.emplace(key, CachedGlyph{region, mask.left, mask.top}).first;
                }
                const auto& cached = entry->second;
                const auto& region = cached.region;
                const float glyphX = originX + (line.x + placed.x) * scale + float(cached.left) + offsetX;
                const float glyphY = baseline + placed.y - float(cached.top);
                if (glyphX >= clip.right || glyphY >= clip.bottom ||
                    glyphX + float(region.width) <= clip.left || glyphY + float(region.height) <= clip.top) continue;
                if (instances_.size() >= MaxInstances) return false;
                Quad(glyphX, glyphY, glyphX + float(region.width), glyphY + float(region.height),
                     tint, 4, filter, 0, &region, &clipCommand);
            }
            if (filter == 2) {
                // A glyph normally overlaps only its immediate neighbors.
                const size_t end = instances_.size();
                for (size_t i = first; i < end; ++i) {
                    auto& item = instances_[i];
                    size_t lo = i, hi = i + 1;
                    while (lo > first && instances_[lo - 1].bounds[2] + 2 > item.bounds[0]) --lo;
                    while (hi < end && instances_[hi].bounds[0] < item.bounds[2] + 2) ++hi;
                    item.params[2] = float(lo);
                    item.params[3] = float(hi);
                }
            }
        }
        return true;
    };

    // 装饰位：1 阴影、2 描边、4 仅阴影；按阴影、描边、正文的次序绘制。
    // Decoration bits: 1 shadow, 2 stroke, 4 shadow only; drawn as shadow, stroke, body.
    const auto alpha = [](float a) { return std::uint8_t(std::lround(std::clamp(a, 0.f, 1.f) * 255)); };
    if (decoration & 5) {
        const CrimsonColorRGBA shadow{24, 24, 24, (decoration & 4) ? color.a : alpha(shadowAlpha)};
        if (!emit(2 * scale, 2 * scale, shadow, 1)) return false;
    }
    if (decoration & 4) return true;
    if ((decoration & 2) && !emit(0, 0, {0, 0, 0, alpha(strokeAlpha)}, 2)) return false;
    return emit(0, 0, color, 0);
}

bool GpuDraw11::Initialize(ID3D11Device* device) {
    if (!device || Ready() || device->GetFeatureLevel() < D3D_FEATURE_LEVEL_11_0) return false;
    ComPtr<ID3DBlob> vertex, pixel;
    if (!DrawShaders(vertex, pixel)) return false;
    GpuDraw11 ready;
    ready.device_ = device;
    if (FAILED(device->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), nullptr, &ready.vs_)) ||
        FAILED(device->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr, &ready.ps_))) return false;
    D3D11_BUFFER_DESC buffer{};
    buffer.ByteWidth = sizeof(GpuDrawBatch::Instance) * GpuDrawBatch::MaxInstances;
    buffer.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    buffer.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    buffer.StructureByteStride = sizeof(GpuDrawBatch::Instance);
    if (FAILED(device->CreateBuffer(&buffer, nullptr, &ready.instances_))) return false;
    D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = DXGI_FORMAT_UNKNOWN;
    srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    srv.Buffer.NumElements = GpuDrawBatch::MaxInstances;
    if (FAILED(device->CreateShaderResourceView(ready.instances_.Get(), &srv, &ready.instancesSrv_))) return false;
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
    D3D11_BLEND_DESC blend{};
    blend.RenderTarget[0] = {TRUE, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD,
        D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
    if (FAILED(device->CreateBlendState(&blend, &ready.blend_))) return false;
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    if (FAILED(device->CreateRasterizerState(&raster, &ready.raster_))) return false;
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

bool GpuDraw11::EnsureUiAtlas() {
    if (uiAtlasSrv_) return true;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = GpuDrawBatch::UiAtlasWidth;
    desc.Height = GpuDrawBatch::UiAtlasHeight;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> atlas;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &atlas)) ||
        FAILED(device_->CreateShaderResourceView(atlas.Get(), nullptr, &uiAtlasSrv_))) return false;
    uiAtlas_ = std::move(atlas);
    return true;
}

bool GpuDraw11::Record(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                       unsigned width, unsigned height, const GpuDrawBatch& batch, float sdrWhiteNits) {
    if (!Ready() || !context || !target || !width || !height || !batch.AcceptedAll()) return false;
    if (batch.Instances().empty()) return true;
    const unsigned glyphRows = batch.GlyphRows();
    const unsigned imageStart = batch.ImageFirstRow();
    const bool useAtlas = glyphRows || imageStart < GpuDrawBatch::AtlasHeight;
    if (useAtlas && !EnsureAtlas()) return false;
    // 界面图集常驻：纹理按需创建，内容仅在版本变化时整体重传。
    // The UI atlas is resident: the texture is created on demand and content is re-sent only on a revision change.
    const bool useUiAtlas = !batch.UiAtlas().empty();
    if (useUiAtlas && !EnsureUiAtlas()) return false;
    const D3D11_BOX bufferRange{0, 0, 0,
        static_cast<UINT>(batch.Instances().size() * sizeof(GpuDrawBatch::Instance)), 1, 1};
    context->UpdateSubresource(instances_.Get(), 0, &bufferRange, batch.Instances().data(), 0, 0);
    const bool uploadImages = imageStart < GpuDrawBatch::AtlasHeight;
    const bool uploadGlyphs = glyphRows && (uploadedGlyphRevision_ != batch.GlyphRevision() || glyphRows > uploadedGlyphRows_);
    if (uploadImages || uploadGlyphs) {
        if (uploadImages) {
            // 延迟上下文使用零偏移更新，避免驱动对源指针重复应用纹理偏移。
            // Keep a zero-offset update on deferred contexts to avoid applying the texture offset twice.
            context->UpdateSubresource(atlas_.Get(), 0, nullptr, batch.Atlas().data(), kAtlasPitch, 0);
        } else {
            const D3D11_BOX box{0, 0, 0, GpuDrawBatch::AtlasWidth, glyphRows, 1};
            context->UpdateSubresource(atlas_.Get(), 0, &box, batch.Atlas().data(), kAtlasPitch, 0);
        }
        uploadedGlyphRevision_ = batch.GlyphRevision();
        uploadedGlyphRows_ = glyphRows;
    }
    if (useUiAtlas && uploadedUiRevision_ != batch.UiRevision()) {
        // 整张界面图集一次上传，行距固定为图集宽度乘四字节。
        // Upload the whole UI atlas at once with a fixed row pitch of width times four bytes.
        context->UpdateSubresource(uiAtlas_.Get(), 0, nullptr, batch.UiAtlas().data(), kUiAtlasPitch, 0);
        uploadedUiRevision_ = batch.UiRevision();
    }
    const float constants[]{float(width), float(height), sdrWhiteNits, 0.f};
    context->UpdateSubresource(constants_.Get(), 0, nullptr, constants, 0, 0);
    auto* constantsBuffer = constants_.Get();
    auto* instances = instancesSrv_.Get();
    auto* sampler = sampler_.Get();
    auto* uiAtlas = uiAtlasSrv_.Get();
    ID3D11ShaderResourceView* resources[]{instances, atlasSrv_.Get(), uiAtlas};
    const D3D11_VIEWPORT viewport{0, 0, float(width), float(height), 0, 1};
    context->RSSetViewports(1, &viewport);
    context->RSSetState(raster_.Get());
    context->OMSetBlendState(blend_.Get(), nullptr, UINT_MAX);
    context->OMSetRenderTargets(1, &target, nullptr);
    context->IASetInputLayout(nullptr);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs_.Get(), nullptr, 0);
    context->VSSetConstantBuffers(0, 1, &constantsBuffer);
    context->VSSetShaderResources(0, 1, &instances);
    context->PSSetShader(ps_.Get(), nullptr, 0);
    context->PSSetConstantBuffers(0, 1, &constantsBuffer);
    // t2 只在界面图集存在时绑定，其余路径保持原来的两张资源。
    // Bind t2 only when the UI atlas exists; the other paths keep the original two resources.
    context->PSSetShaderResources(0, uiAtlas ? 3 : 2, resources);
    context->PSSetSamplers(0, 1, &sampler);
    context->DrawInstanced(6, static_cast<UINT>(batch.Instances().size()), 0, 0);
    ID3D11ShaderResourceView* empty[3]{};
    context->VSSetShaderResources(0, 1, empty);
    context->PSSetShaderResources(0, 3, empty);
    return true;
}

bool GpuDraw12::Initialize(ID3D12Device* device, DXGI_FORMAT format, unsigned slots) {
    if (!device || !slots || slots > 16 || Ready()) return false;
    ComPtr<ID3DBlob> vs, ps, signature;
    if (!DrawShaders(vs, ps)) return false;
    D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1, 0, 0};
    // 第四个根参数暴露 t2，让像素着色器采样常驻界面图集。
    // The fourth root parameter exposes t2 so the pixel shader can sample the resident UI atlas.
    D3D12_DESCRIPTOR_RANGE uiRange{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 2, 0, 0};
    D3D12_ROOT_PARAMETER params[4]{};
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
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    const D3D12_ROOT_SIGNATURE_DESC rootDesc{4, params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    if (FAILED(D3D12SerializeRootSignature(&rootDesc, D3D_ROOT_SIGNATURE_VERSION_1, &signature, nullptr))) return false;

    GpuDraw12 ready;
    ready.device_ = device;
    if (FAILED(device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                          IID_PPV_ARGS(&ready.root_)))) return false;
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
    if (FAILED(device->CreateGraphicsPipelineState(&state, IID_PPV_ARGS(&ready.pipeline_)))) return false;
    // SetColorSpace1 can switch to PQ without resizing. Keep both target formats ready.
    if (format == DXGI_FORMAT_B8G8R8A8_UNORM) {
        ready.overlayPipeline_ = ready.pipeline_;
    } else {
        state.RTVFormats[0] = DXGI_FORMAT_B8G8R8A8_UNORM;
        if (FAILED(device->CreateGraphicsPipelineState(&state, IID_PPV_ARGS(&ready.overlayPipeline_)))) return false;
    }
    // 描述符堆比帧槽多一格，最后一格固定为共享界面图集。
    // The descriptor heap has one entry more than the frame slots; the last one holds the shared UI atlas.
    const D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, slots + 1,
                                         D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&ready.descriptors_)))) return false;
    ready.descriptorSize_ = device->GetDescriptorHandleIncrementSize(desc.Type);
    ready.frames_.resize(slots);
    *this = std::move(ready);
    return true;
}

bool GpuDraw12::EnsureFrame(Frame& frame, unsigned slot, bool useAtlas) {
    if (!frame.instances && !Buffer(device_.Get(), sizeof(GpuDrawBatch::Instance) * GpuDrawBatch::MaxInstances,
                                   frame.instances.GetAddressOf())) return false;
    if (useAtlas && !frame.upload &&
        !Buffer(device_.Get(), size_t(kAtlasPitch) * GpuDrawBatch::AtlasHeight, frame.upload.GetAddressOf())) return false;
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
    handle.ptr += slot * size_t(descriptorSize_);
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture2D.MipLevels = 1;
    device_->CreateShaderResourceView(frame.atlas.Get(), &view, handle);
    return true;
}

bool GpuDraw12::EnsureUiAtlas(ID3D12GraphicsCommandList* list, Frame& frame, const GpuDrawBatch& batch) {
    // 空图集没有内容可传，仅保证调用安全。
    // An empty atlas has nothing to upload, so the call simply returns.
    if (batch.UiAtlas().empty()) return true;
    if (!list) return false;
    if (!uiAtlas_) {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        heap.CreationNodeMask = heap.VisibleNodeMask = 1;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = GpuDrawBatch::UiAtlasWidth;
        desc.Height = GpuDrawBatch::UiAtlasHeight;
        desc.DepthOrArraySize = desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&uiAtlas_)))) return false;
        // 描述符写在帧槽之后，帧槽索引因此保持不变。
        // The descriptor sits after the frame slots, so their indices stay unchanged.
        auto handle = descriptors_->GetCPUDescriptorHandleForHeapStart();
        handle.ptr += frames_.size() * size_t(descriptorSize_);
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Texture2D.MipLevels = 1;
        device_->CreateShaderResourceView(uiAtlas_.Get(), &view, handle);
    }
    if (uiReady_ && uiRevision_ == batch.UiRevision()) return true;
    // A queued copy still reads its staging memory until this slot's fence completes.
    if (!frame.uiUpload && !Buffer(device_.Get(), size_t(kUiAtlasPitch) * GpuDrawBatch::UiAtlasHeight,
                                   frame.uiUpload.GetAddressOf())) return false;
    // 上传缓冲常驻，整张图集一次复制；版本未变时整段跳过。
    // The upload buffer is resident and the whole atlas is copied at once; the block is skipped while the revision holds.
    void* mapped = nullptr;
    const D3D12_RANGE noRead{};
    if (FAILED(frame.uiUpload->Map(0, &noRead, &mapped))) return false;
    std::memcpy(mapped, batch.UiAtlas().data(), size_t(kUiAtlasPitch) * GpuDrawBatch::UiAtlasHeight);
    frame.uiUpload->Unmap(0, nullptr);
    if (uiReady_)
        Transition(list, uiAtlas_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource = frame.uiUpload.Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint.Footprint = {DXGI_FORMAT_B8G8R8A8_UNORM, GpuDrawBatch::UiAtlasWidth,
                                     GpuDrawBatch::UiAtlasHeight, 1, kUiAtlasPitch};
    D3D12_TEXTURE_COPY_LOCATION dest{};
    dest.pResource = uiAtlas_.Get();
    list->CopyTextureRegion(&dest, 0, 0, 0, &src, nullptr);
    Transition(list, uiAtlas_.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    uiReady_ = true;
    uiRevision_ = batch.UiRevision();
    return true;
}

bool GpuDraw12::Record(ID3D12GraphicsCommandList* list, unsigned slot, D3D12_CPU_DESCRIPTOR_HANDLE target,
                       unsigned width, unsigned height, const GpuDrawBatch& batch, float sdrWhiteNits,
                       bool overlayTarget) {
    if (!Ready() || !list || slot >= frames_.size() || !width || !height || !batch.AcceptedAll()) return false;
    if (batch.Instances().empty()) return true;
    auto& frame = frames_[slot];
    const unsigned glyphRows = batch.GlyphRows();
    const unsigned imageStart = batch.ImageFirstRow();
    const bool useAtlas = glyphRows || imageStart < GpuDrawBatch::AtlasHeight;
    if (!EnsureFrame(frame, slot, useAtlas)) return false;
    // 共享界面图集在所有帧槽之间复用，仅在本批次的界面内容变化时重传。
    // The shared UI atlas is reused by every frame slot and only re-sent when this batch's UI content changes.
    if (!batch.UiAtlas().empty() && !EnsureUiAtlas(list, frame, batch)) return false;
    void* mapped = nullptr;
    const D3D12_RANGE noRead{};
    const size_t instanceBytes = batch.Instances().size() * sizeof(GpuDrawBatch::Instance);
    if (FAILED(frame.instances->Map(0, &noRead, &mapped))) return false;
    std::memcpy(mapped, batch.Instances().data(), instanceBytes);
    const D3D12_RANGE instancesWritten{0, instanceBytes};
    frame.instances->Unmap(0, &instancesWritten);
    const unsigned uploadGlyphRows = glyphRows &&
        (frame.uploadedGlyphRevision != batch.GlyphRevision() || glyphRows > frame.uploadedGlyphRows)
        ? glyphRows : 0;
    if (uploadGlyphRows || imageStart < GpuDrawBatch::AtlasHeight) {
        if (FAILED(frame.upload->Map(0, &noRead, &mapped))) return false;
        auto copyRows = [&](unsigned start, unsigned end) {
            if (end <= start) return;
            const size_t offset = size_t(kAtlasPitch) * start;
            std::memcpy(static_cast<std::uint8_t*>(mapped) + offset, batch.Atlas().data() + offset,
                        size_t(kAtlasPitch) * (end-start));
        };
        copyRows(0, uploadGlyphRows);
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
        uploadRows(0, uploadGlyphRows);
        uploadRows(imageStart, GpuDrawBatch::AtlasHeight);
        Transition(list, frame.atlas.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        frame.initialized = true;
        if (uploadGlyphRows) {
            frame.uploadedGlyphRevision = batch.GlyphRevision();
            frame.uploadedGlyphRows = uploadGlyphRows;
        }
    }
    auto heap = descriptors_.Get();
    auto srv = heap->GetGPUDescriptorHandleForHeapStart();
    srv.ptr += slot * size_t(descriptorSize_);
    const D3D12_VIEWPORT viewport{0, 0, float(width), float(height), 0, 1};
    const D3D12_RECT clip{0, 0, LONG(width), LONG(height)};
    const float constants[]{float(width), float(height), sdrWhiteNits, 0.f};
    list->SetDescriptorHeaps(1, &heap);
    list->SetGraphicsRootSignature(root_.Get());
    list->SetPipelineState(overlayTarget ? overlayPipeline_.Get() : pipeline_.Get());
    list->SetGraphicsRootShaderResourceView(0, frame.instances->GetGPUVirtualAddress());
    list->SetGraphicsRootDescriptorTable(1, srv);
    list->SetGraphicsRoot32BitConstants(2, 4, constants, 0);
    // 界面图集存在时绑定最后一项描述符；其余实例类型不访问 t2。
    // Bind the last descriptor entry once the UI atlas exists; the other instance kinds never touch t2.
    auto uiSrv = srv;
    if (uiAtlas_) {
        uiSrv = heap->GetGPUDescriptorHandleForHeapStart();
        uiSrv.ptr += frames_.size() * size_t(descriptorSize_);
    }
    list->SetGraphicsRootDescriptorTable(3, uiSrv);
    list->OMSetRenderTargets(1, &target, FALSE, nullptr);
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &clip);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(6, static_cast<UINT>(batch.Instances().size()), 0, 0);
    return true;
}

}
