#pragma once
#include "bridge.h"
#include "project.h"
#include <wincodec.h>
#include <DirectXPackedVector.h>
struct StudioSurface {
    Tex tex;
    SRV srv;
    RTV rtv;
    UINT w = 0, h = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    void resize(GPU& gpu, UINT width, UINT height, DXGI_FORMAT fmt = DXGI_FORMAT_B8G8R8A8_UNORM) {
        if (w == width && h == height && format == fmt && rtv)
            return;
        *this = {};
        format = fmt;
        tex = gpu.make(width, height, fmt);
        srv = gpu.view(tex);
        rtv = gpu.target(tex);
        w = width;
        h = height;
    }
};
// HDR 预览、照片和录制保留线性高光，SDR 录制与直播单独映射。
// Retain linear highlights for HDR preview, photos and recording. Map SDR video and streaming separately.
// 每次曝光最多跨两个相邻采样。每对独立，避免残影递归累积。
// Pair adjacent exposures once without feeding previous blends into future frames.
struct Shutter {
    Tex first;
    SRV input;
    void reset() {
        first.Reset();
        input.Reset();
    }
    void hold(GPU& gpu, Bridge& source) {
        D3D11_TEXTURE2D_DESC a{}, b{};
        source.raw->GetDesc(&a);
        if (first)
            first->GetDesc(&b);
        if (a.Width != b.Width || a.Height != b.Height || a.Format != b.Format) {
            first = gpu.make(a.Width, a.Height, a.Format, D3D11_BIND_SHADER_RESOURCE);
            input = gpu.view(first);
        }
        gpu.ctx->CopyResource(first.Get(), source.raw.Get());
    }
};
struct ColorPass {
    Ptr<ID3D11VertexShader> vs;
    Ptr<ID3D11PixelShader> ps;
    Ptr<ID3D11SamplerState> sampler;
    Ptr<ID3D11Buffer> params;
    struct Params {
        Grade grade;
        Crop rect;
        float dx, dy, hdr, white;
        float linear, artwork, shutter, unused;
    };
    void init(GPU& g) {
        static const char* code = R"(
        cbuffer Params : register(b0) {
            float exposure, contrast, saturation, hue;
            float warmth, tint, shadows, highlights;
            float vignette, grain, sharp, fade;
            float zoom, cx, cy, bloom;
            float fringe; float3 reserved;
            float strength, vibrance, gammaValue, blacks;
            float split, bleach, halation, streak;
            float4 crop;
            float2 stepPx;
            float hdr, white, linearOutput, artwork;
            float shutter, padding;
        };
        Texture2D tex : register(t0);
        Texture2D art : register(t1);
        Texture2D previous : register(t2);
        SamplerState samp : register(s0);
        struct V { float4 p : SV_POSITION; float2 uv : TEXCOORD0; };
        V vertex(uint id : SV_VertexID) {
            V v;
            v.uv = float2((id << 1) & 2, id & 2);
            v.p = float4(v.uv * float2(2, -2) + float2(-1, 1), 0, 1);
            return v;
        }
        float3 decode(float3 c) {
            if (hdr == 0)
                return pow(saturate(c), 2.2);
            if (hdr == 2) {
                float3 a = pow(saturate(c), 1 / 78.84375);
                c = 10000 * pow(max(a - .8359375, 0) / max(18.8515625 - 18.6875 * a, .00001), 1 / .1593017578);
                c = mul(float3x3(1.6605, -.5876, -.0728, -.1246, 1.1329, -.0083, -.0182, -.1006, 1.1187), c);
            } else {
                c *= 80;
            }
            return max(0, c) / max(white, 80);
        }
        float3 readColor(float2 uv) {
            float3 sampleColor = tex.SampleLevel(samp, uv, 0).rgb;
            if (!shutter && !hdr)
                return sampleColor;
            float3 c = decode(sampleColor);
            if (shutter)
                c = (c + decode(previous.SampleLevel(samp, uv, 0).rgb)) * .5;
            if (!hdr)
                return pow(c, 1 / 2.2);
            return pow(linearOutput ? c : c / (.32 + c), 1 / 2.2);
        }
        float4 pixel(V v) : SV_Target {
            float2 p = v.uv - .5, uv = crop.xy + v.uv * crop.zw;
            float3 original = readColor(uv);
            float3 c = original;
            if (fringe > 0) {
                c.r = readColor(uv + p * stepPx * fringe).r;
                c.b = readColor(uv - p * stepPx * fringe).b;
            }
            if (sharp != 0) {
                float2 s = stepPx * float2(1, 0);
                c += sharp * (c - .25 * (readColor(uv + s) + readColor(uv - s) +
                                          readColor(uv + s.yx) + readColor(uv - s.yx)));
            }
            if (bloom > .001 || halation > .001) {
                float3 sum = 0, glow = 0;
                for (int i = 0; i < 16; i++) {
                    float a = i * 2.39996;
                    float2 offset = stepPx * float2(cos(a), sin(a)) * sqrt((i + .5) / 16);
                    float3 tap = readColor(uv + offset * max(3 * bloom, 7 * halation));
                    sum += tap;
                    glow += max(0, tap - .68);
                }
                sum /= 16;
                c += bloom * max(0, sum - .6);
                c += halation * float3(1.7, .38, .09) * dot(glow / 16, float3(.3, .6, .1)) *
                     (1 - saturate(c.r));
            }
            if (streak > 0) {
                float3 flare = 0;
                for (int k = 1; k <= 12; k++) {
                    float2 d = float2(k * k * stepPx.x * .6, 0);
                    flare += max(0, max(readColor(uv - d), readColor(uv + d)) - .75) * (1 - k / 13.0);
                }
                c += streak * float3(.13, .23, .42) * flare;
            }
            c *= exp2(exposure) * float3(1 + warmth * .25, 1 + tint * .2, 1 - warmth * .25);
            float3 weights = float3(.2126, .7152, .0722);
            float l = saturate(dot(c, weights));
            c += shadows * (1 - l) * (1 - l) + highlights * l * l;
            float chroma = max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b));
            c = lerp(dot(c, weights).xxx, c, saturation * (1 + vibrance * (1 - saturate(chroma))));
            float h = radians(hue);
            float3 n = float3(.57735, .57735, .57735);
            c = c * cos(h) + cross(n, c) * sin(h) + n * dot(c, n) * (1 - cos(h));
            c = (c - .5) * contrast + .5;
            c += split * lerp(float3(-.13, .05, .09), float3(.16, .045, -.115), l) * saturate(l * 5);
            c = lerp(c, dot(c, weights).xxx * .35 + c * .65 + (l - .5) * .48, bleach);
            c = pow(max(c + blacks * (1 - l), 0), 1 / max(.1, gammaValue));
            c = lerp(c, .12 + .78 * c, fade) * (1 - vignette * smoothstep(.03, .49, dot(p, p)));
            c += grain * (frac(52.982 * frac(dot(v.p.xy, float2(.06711, .005837)))) - .5);
            c = lerp(original, c, strength);
            if (artwork) {
                float4 layer = art.SampleLevel(samp, v.uv, 0);
                c = c * (1 - layer.a) + layer.rgb;
            }
            if (linearOutput)
                return float4(pow(max(0, c), 2.2) * max(white, 80) / 80, 1);
            return float4(saturate(c), 1);
        })";
        auto compile = [&](const char* name, const char* target) {
            Ptr<ID3DBlob> blob, err;
            auto hr = D3DCompile(code, strlen(code), nullptr, nullptr, nullptr, name, target, 0, 0, &blob, &err);
            if (FAILED(hr) && err)
                throw std::runtime_error((char*)err->GetBufferPointer());
            check(hr);
            return blob;
        };
        auto v = compile("vertex", "vs_5_0"), p = compile("pixel", "ps_5_0");
        check(g.dev->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &vs));
        check(g.dev->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &ps));
        D3D11_SAMPLER_DESC s{};
        s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        s.MaxLOD = D3D11_FLOAT32_MAX;
        check(g.dev->CreateSamplerState(&s, &sampler));
        D3D11_BUFFER_DESC b{};
        b.ByteWidth = sizeof(Params);
        b.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        check(g.dev->CreateBuffer(&b, nullptr, &params));
    }
    void run(GPU& g, Bridge& b, StudioSurface& out, const Grade& grade, ID3D11ShaderResourceView* art = nullptr,
             ID3D11ShaderResourceView* previous = nullptr) {
        D3D11_TEXTURE2D_DESC d;
        b.raw->GetDesc(&d);
        Params data{grade,
                    crop(grade, float(d.Width) / d.Height, float(out.w) / out.h),
                    1.f / d.Width,
                    1.f / d.Height,
                    float(b.hdr),
                    b.white,
                    out.format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 1.f : 0.f,
                    art ? 1.f : 0.f,
                    previous ? 1.f : 0.f,
                    0.f};
        auto c = g.ctx.Get();
        c->UpdateSubresource(params.Get(), 0, nullptr, &data, 0, 0);
        D3D11_VIEWPORT vp{0, 0, float(out.w), float(out.h), 0, 1};
        c->RSSetViewports(1, &vp);
        c->RSSetState(nullptr);
        c->OMSetBlendState(nullptr, nullptr, ~0u);
        c->OMSetRenderTargets(1, out.rtv.GetAddressOf(), nullptr);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        c->VSSetShader(vs.Get(), nullptr, 0);
        c->PSSetShader(ps.Get(), nullptr, 0);
        c->PSSetSamplers(0, 1, sampler.GetAddressOf());
        c->PSSetConstantBuffers(0, 1, params.GetAddressOf());
        c->PSSetShaderResources(0, 1, b.input.GetAddressOf());
        c->PSSetShaderResources(1, 1, &art);
        c->PSSetShaderResources(2, 1, &previous);
        c->Draw(3, 0);
        ID3D11ShaderResourceView* empty = nullptr;
        c->PSSetShaderResources(0, 1, &empty);
        c->PSSetShaderResources(1, 1, &empty);
        c->PSSetShaderResources(2, 1, &empty);
        c->OMSetRenderTargets(0, nullptr, nullptr);
    }
};
// 仅用 64x36 缩略图与非阻塞回读计算预览亮度直方图，不阻塞渲染热路径。
// Sample a 64x36 thumbnail with non-blocking readback to compute the live preview histogram without stalling.
struct HistogramSampler {
    static constexpr UINT kW = 64, kH = 36;
    StudioSurface target;
    Tex stage;
    Ptr<ID3D11PixelShader> ps;
    void sample(GPU& g, ColorPass& pass, const StudioSurface& src, std::array<float, 32>& bins, bool fp16) {
        if (!src.srv)
            return;
        if (!ps) {
            const char* code = R"(
                Texture2D image;SamplerState samp;
                cbuffer Out{float hdr,white,fp16,cinema;float4 rect;};
                float4 main(float4 pos:SV_Position,float2 uv:TEXCOORD0):SV_Target {
                    float3 c = image.SampleLevel(samp, uv, 0).rgb;
                    if (fp16 > .5) c = saturate(c / max(1.0, white / 80.0));
                    return float4(saturate(c), 1);
                })";
            Ptr<ID3DBlob> blob;
            check(
                D3DCompile(code, strlen(code), nullptr, nullptr, nullptr, "main", "ps_5_0", 0, 0, &blob, nullptr));
            check(g.dev->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &ps));
        }
        target.resize(g, kW, kH, DXGI_FORMAT_R8G8B8A8_UNORM);
        if (!stage) {
            D3D11_TEXTURE2D_DESC d{};
            d.Width = kW;
            d.Height = kH;
            d.ArraySize = d.MipLevels = d.SampleDesc.Count = 1;
            d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            d.Usage = D3D11_USAGE_STAGING;
            d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            check(g.dev->CreateTexture2D(&d, nullptr, &stage));
        }
        auto c = g.ctx.Get();
        std::array<float, sizeof(ColorPass::Params) / sizeof(float)> constants{0, 80, fp16 ? 1.f : 0.f, 0};
        c->UpdateSubresource(pass.params.Get(), 0, nullptr, constants.data(), 0, 0);
        D3D11_VIEWPORT vp{0, 0, float(kW), float(kH), 0, 1};
        c->RSSetViewports(1, &vp);
        c->OMSetRenderTargets(1, target.rtv.GetAddressOf(), nullptr);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        c->VSSetShader(pass.vs.Get(), nullptr, 0);
        c->PSSetShader(ps.Get(), nullptr, 0);
        c->PSSetConstantBuffers(0, 1, pass.params.GetAddressOf());
        c->PSSetShaderResources(0, 1, src.srv.GetAddressOf());
        c->PSSetSamplers(0, 1, pass.sampler.GetAddressOf());
        c->Draw(3, 0);
        ID3D11ShaderResourceView* empty = nullptr;
        c->PSSetShaderResources(0, 1, &empty);
        c->OMSetRenderTargets(0, nullptr, nullptr);
        c->CopyResource(stage.Get(), target.tex.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        if (c->Map(stage.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &map) == S_OK) {
            std::array<int, 32> counts{};
            for (UINT y = 0; y < kH; ++y) {
                const uint8_t* row = static_cast<const uint8_t*>(map.pData) + y * map.RowPitch;
                for (UINT x = 0; x < kW; ++x) {
                    const float l =
                        (0.2126f * row[x * 4] + 0.7152f * row[x * 4 + 1] + 0.0722f * row[x * 4 + 2]) / 255.f;
                    counts[std::clamp(int(l * 31.99f), 0, 31)]++;
                }
            }
            c->Unmap(stage.Get(), 0);
            int peak = 1;
            for (int n : counts)
                peak = std::max(peak, n);
            for (size_t i = 0; i < 32; ++i)
                bins[i] = float(counts[i]) / peak;
        }
    }
};
static Ptr<IWICImagingFactory> imaging() {
    Ptr<IWICImagingFactory> w;
    check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&w)));
    return w;
}
struct Picture {
    UINT width = 0, height = 0;
    std::vector<BYTE> pixels;
    float aspect = 1;
    void load(GPU& g, const fs::path& path) {
        auto w = imaging();
        Ptr<IWICBitmapDecoder> dec;
        Ptr<IWICBitmapFrameDecode> frame;
        Ptr<IWICFormatConverter> cv;
        check(w->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                           &dec));
        check(dec->GetFrame(0, &frame));
        UINT x, y;
        check(frame->GetSize(&x, &y));
        if (!x || !y || x > 8192 || y > 8192)
            throw std::runtime_error("Image too large");
        check(w->CreateFormatConverter(&cv));
        check(cv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                             WICBitmapPaletteTypeCustom));
        pixels.resize(x * y * 4);
        check(cv->CopyPixels(nullptr, x * 4, (UINT)pixels.size(), pixels.data()));
        width = x;
        height = y;
        aspect = float(x) / y;
    }
};
#include "photos.h"
static void photo(GPU& g, Tex tex, fs::path path, Still format) {
    D3D11_TEXTURE2D_DESC d;
    tex->GetDesc(&d);
    path.replace_extension(stillExtension(format));
    if (format != Still::Dds && (format >= Still::UltraJpeg) != (d.Format == DXGI_FORMAT_R16G16B16A16_FLOAT))
        throw std::runtime_error("Incompatible photo texture");
    if (format == Still::Avif)
        return writeAvif(g, tex, path, d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    Tex read;
    check(g.dev->CreateTexture2D(&d, nullptr, &read));
    g.ctx->CopyResource(read.Get(), tex.Get());
    UINT stride = d.Width * (d.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 : 4);
    std::vector<BYTE> bytes(size_t(stride) * d.Height);
    D3D11_MAPPED_SUBRESOURCE map;
    check(g.ctx->Map(read.Get(), 0, D3D11_MAP_READ, 0, &map));
    for (unsigned i = 0; i < d.Height; i++)
        memcpy(bytes.data() + i * stride, (BYTE*)map.pData + i * map.RowPitch, stride);
    g.ctx->Unmap(read.Get(), 0);
    if (format == Still::UltraJpeg)
        return writeUltraHdr(path, bytes, d.Width, d.Height);
    if (format == Still::Dds) {
        uint32_t header[37] = {0x20534444, 124, 0x100f, d.Height, d.Width, stride};
        header[19] = 32;
        header[20] = 4;
        header[21] = 0x30315844;
        header[27] = 0x1000;
        header[32] = d.Format;
        header[33] = 3;
        header[35] = 1;
        std::ofstream f(path, std::ios::binary);
        f.exceptions(std::ios::badbit | std::ios::failbit);
        f.write((char*)header, sizeof header);
        f.write((char*)bytes.data(), bytes.size());
        f.close();
        return;
    }
    auto w = imaging();
    Ptr<IWICStream> stream;
    Ptr<IWICBitmapEncoder> enc;
    Ptr<IWICBitmapFrameEncode> frame;
    Ptr<IWICBitmap> bitmap;
    check(w->CreateStream(&stream));
    check(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE));
    check(w->CreateEncoder(format == Still::Jxr    ? GUID_ContainerFormatWmp
                           : format == Still::Jpeg ? GUID_ContainerFormatJpeg
                           : format == Still::Tiff ? GUID_ContainerFormatTiff
                                                   : GUID_ContainerFormatPng,
                           nullptr, &enc));
    check(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache));
    check(enc->CreateNewFrame(&frame, nullptr));
    check(frame->Initialize(nullptr));
    check(frame->SetSize(d.Width, d.Height));
    if (format == Still::Jxr) {
        // Windows 截图使用半浮点 scRGB。拒绝会丢失高光的像素格式协商。
        // Use half-float scRGB for Windows captures. Reject negotiation that would clip highlights.
        auto fmt = GUID_WICPixelFormat64bppRGBAHalf;
        check(frame->SetPixelFormat(&fmt));
        if (fmt != GUID_WICPixelFormat64bppRGBAHalf)
            throw std::runtime_error("JPEG XR scRGB unavailable");
        check(frame->WritePixels(d.Height, stride, UINT(bytes.size()), bytes.data()));
    } else {
        check(w->CreateBitmapFromMemory(d.Width, d.Height, GUID_WICPixelFormat32bppBGRA, stride,
                                        UINT(bytes.size()), bytes.data(), &bitmap));
        auto fmt = GUID_WICPixelFormat24bppBGR;
        check(frame->SetPixelFormat(&fmt));
        Ptr<IWICFormatConverter> cv;
        check(w->CreateFormatConverter(&cv));
        check(cv->Initialize(bitmap.Get(), fmt, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom));
        check(frame->WriteSource(cv.Get(), nullptr));
    }
    check(frame->Commit());
    check(enc->Commit());
}