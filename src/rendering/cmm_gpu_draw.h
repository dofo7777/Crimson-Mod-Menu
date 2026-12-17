#pragma once

#include "crimson_mod_menu_api.h"
#include "cmm_native_text.h"
#include "cmm_text_layout.h"

#include <d3d11.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <map>
#include <vector>
#include <unordered_map>

namespace cmm::rendering {

// CPU 批次在提交期间复制模组数据。GPU 用实例带生成两个三角形。
// The CPU batch copies mod data during submission. The GPU generates two triangles per instance.
class GpuDrawBatch {
public:
    static constexpr unsigned AtlasWidth = 2048;
    static constexpr unsigned AtlasHeight = 2048;
    // 界面位图独立于字形图集常驻，跨帧不重传；2048 足以容纳四张 1024 图集。
    // UI bitmaps live in their own resident atlas so they are not re-uploaded per frame; 2048 holds four 1024 atlases.
    static constexpr unsigned UiAtlasWidth = 2048;
    static constexpr unsigned UiAtlasHeight = 2048;
    static constexpr unsigned MaxInstances = 32768;

    struct Instance {
        float bounds[4];
        float color[4];
        float params[4];
        float texture[4];
        float clip[4];
    };

    void Begin(NativeFont* font);
    bool Append(const CrimsonDrawCommand* commands, std::uint32_t count);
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
    // Draw a laid-out paragraph, rasterizing each glyph into the atlas.
    // decoration is a bitmask: 1 shadow, 2 stroke, 4 shadow only; scale is the device-pixel zoom.
    bool AddLayout(const TextLayout& layout, float originX, float originY, float scale, CrimsonColorRGBA color,
                   const Rect& clip, int decoration = 0, float shadowAlpha = 1.f, float strokeAlpha = .4f);
    // 直接追加图形实例：kind 0 矩形/圆角、1 椭圆、2 线段；clip 为空表示不裁剪。
    // Append a shape instance straight from the UI drawing target: kind 0 rect/rounded, 1 ellipse, 2 line;
    // a null clip means no clipping.
    bool Shape(const Rect& bounds, CrimsonColorRGBA color, float kind, float stroke, float radius,
               const Rect* clip) {
        if (instances_.size() >= MaxInstances) return acceptedAll_ = false;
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
        return true;
    }
    // Cache the sampled part of a bitmap. A frame can use sprites from many different sheets.
    bool UiQuad(std::uint64_t id, std::uint64_t revision, const std::uint8_t* pixels,
                unsigned width, unsigned height, const Rect& destination, const Rect& source,
                Color tint, const Rect& clip);
    const std::vector<std::uint8_t>& UiAtlas() const noexcept { return uiAtlas_; }
    // 界面图集内容版本；上传端只在版本变化时重传。
    // Revision of the UI atlas contents; the upload path only re-sends on change.
    std::uint64_t UiRevision() const noexcept { return uiRevision_; }
    const std::vector<Instance>& Instances() const noexcept { return instances_; }
    const std::vector<std::uint8_t>& Atlas() const noexcept { return atlas_; }
    unsigned GlyphRows() const noexcept { return glyphRows_; }
    std::uint64_t GlyphRevision() const noexcept { return glyphRevision_; }
    unsigned ImageFirstRow() const noexcept { return imageY_; }
    bool AcceptedAll() const noexcept { return acceptedAll_; }
    void SetFont(NativeFont* font);

private:
    struct Region { unsigned x, y, width, height; };
    struct CachedGlyph { Region region; int left, top; };
    struct CachedImage {
        Region region{};
        std::vector<size_t> draws;
    };
    bool AllocateUi(unsigned width, unsigned height, Region& region);
    bool RepackUi(unsigned width, unsigned height, Region& region);
    bool AddShape(const CrimsonDrawCommand& command);
    bool AddText(const CrimsonDrawCommand& command);
    bool AddImage(const CrimsonDrawCommand& command);
    // 渐变命令转向 Gradient 发射器；不加新实例类型，着色器 kind 5 保持不变。
    // Gradient commands forward to the Gradient emitter; no new instance kind, and shader kind 5 stays unchanged.
    bool AddGradient(const CrimsonDrawCommand& command);
    bool Allocate(unsigned width, unsigned height, Region& region);
    void Quad(float left, float top, float right, float bottom, CrimsonColorRGBA color,
              float kind, float stroke, float radius, const Region* region = nullptr,
              const CrimsonDrawCommand* clip = nullptr);
    bool TextLine(std::string_view text, const CrimsonDrawCommand& command,
                  const CrimsonDrawTextParams& style, float top, float height);
    void PutGlyph(const Region& region, const GlyphMask& mask);

    NativeFont* font_ = nullptr;
    const FontStack* fonts_ = nullptr;
    // The same fallback slot may select different faces in different layouts.
    struct GlyphKey {
        std::uint64_t face;
        std::uint32_t size, index;
        bool operator==(const GlyphKey&) const = default;
    };
    struct GlyphHash {
        size_t operator()(const GlyphKey& key) const noexcept {
            return std::hash<std::uint64_t>{}((std::uint64_t(key.size) << 32) | key.index) ^
                   (key.face * 0x9e3779b97f4a7c15ULL);
        }
    };
    std::unordered_map<GlyphKey, CachedGlyph, GlyphHash> glyphs_;
    std::vector<PositionedGlyph> shaped_;
    std::vector<Instance> instances_;
    std::vector<std::uint8_t> atlas_;
    unsigned glyphX_ = 0, glyphY_ = 0, glyphRowHeight_ = 0;
    unsigned imageX_ = 0, imageY_ = AtlasHeight, imageRowHeight_ = 0;
    unsigned glyphRows_ = 0;
    std::uint64_t glyphRevision_ = 0;
    std::map<std::array<std::uint64_t, 4>, CachedImage> images_;
    std::vector<std::uint8_t> uiAtlas_;
    unsigned uiX_ = 0, uiY_ = 0, uiRowHeight_ = 0;
    std::uint64_t uiRevision_ = 0;
    bool allocatingImage_ = false;
    bool acceptedAll_ = true;
};

// D3D11 共享相同的三角形、图集与着色器。调用方拥有独立的上下文状态。
// D3D11 uses the same triangles, atlas and shaders. The caller owns isolated context state.
class GpuDraw11 {
public:
    bool Initialize(ID3D11Device* device);
    bool Record(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                unsigned width, unsigned height, const GpuDrawBatch& batch, float sdrWhiteNits = 0.f);
    bool Ready() const noexcept { return vs_ != nullptr; }

private:
    bool EnsureAtlas();
    // 常驻界面图集；仅在内容版本变化时整体重传。
    // Resident UI atlas, re-sent as a whole only when its contents change.
    bool EnsureUiAtlas();
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> ps_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> instances_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> constants_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> instancesSrv_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> atlas_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> atlasSrv_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> uiAtlas_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> uiAtlasSrv_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> blend_;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> raster_;
    std::uint64_t uploadedGlyphRevision_ = 0;
    unsigned uploadedGlyphRows_ = 0;
    std::uint64_t uploadedUiRevision_ = 0;
};

// 每个受 fence 保护的帧槽独立持有上传缓冲、图集与描述符。
// Each fence-protected frame slot owns its upload buffer, atlas and descriptor.
class GpuDraw12 {
public:
    bool Initialize(ID3D12Device* device, DXGI_FORMAT format, unsigned slots);
    bool Record(ID3D12GraphicsCommandList* list, unsigned slot, D3D12_CPU_DESCRIPTOR_HANDLE target,
                unsigned width, unsigned height, const GpuDrawBatch& batch, float sdrWhiteNits = 0.f,
                bool overlayTarget = false);
    bool Ready() const noexcept { return pipeline_ != nullptr; }

private:
    struct Frame {
        Microsoft::WRL::ComPtr<ID3D12Resource> instances;
        Microsoft::WRL::ComPtr<ID3D12Resource> upload;
        Microsoft::WRL::ComPtr<ID3D12Resource> uiUpload;
        Microsoft::WRL::ComPtr<ID3D12Resource> atlas;
        bool initialized = false;
        std::uint64_t uploadedGlyphRevision = 0;
        unsigned uploadedGlyphRows = 0;
    };
    bool EnsureFrame(Frame& frame, unsigned slot, bool useAtlas);
    // 常驻界面图集由所有帧槽共享，上传受内容版本约束。
    // The resident UI atlas is shared by all frame slots and uploads are gated by its content revision.
    bool EnsureUiAtlas(ID3D12GraphicsCommandList* list, Frame& frame, const GpuDrawBatch& batch);
    Microsoft::WRL::ComPtr<ID3D12Device> device_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline_, overlayPipeline_;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> descriptors_;
    unsigned descriptorSize_ = 0;
    Microsoft::WRL::ComPtr<ID3D12Resource> uiAtlas_;
    std::uint64_t uiRevision_ = 0;
    bool uiReady_ = false;
    std::vector<Frame> frames_;
};

}
