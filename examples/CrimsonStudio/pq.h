#pragma once
// 从线性 scRGB 计算绝对亮度和 BT.2020 的 PQ 编码，再按有限范围分别输出 P010 两个平面。
// Convert linear scRGB to absolute luminance and BT.2020 PQ, then write the two limited-range P010 planes.
struct PQ {
    Ptr<ID3D11VertexShader> vertex;
    Ptr<ID3D11PixelShader> luma, chroma;
    void init(GPU& gpu) {
        static const char* code = R"(
        Texture2D scene;
        float4 vs(uint i : SV_VertexID) : SV_POSITION {
            return float4(float2((i << 1) & 2, i & 2) * float2(2, -2) + float2(-1, 1), 0, 1);
        }
        float3 pq(int2 pos) {
            float3 c = scene.Load(int3(pos, 0)).rgb * .008;
            c = mul(float3x3(.6274, .3293, .0433, .0691, .9195, .0114, .0164, .088, .8956), c);
            float3 v = pow(saturate(c), .1593017578);
            return pow((.8359375 + 18.8515625 * v) / (1 + 18.6875 * v), 78.84375);
        }
        float y(float3 c) { return dot(c, float3(.2627, .6780, .0593)); }
        float planeY(float4 p : SV_POSITION) : SV_Target {
            return round(64 + 876 * y(pq(int2(p.xy)))) * (64.0 / 65535);
        }
        float2 planeUV(float4 p : SV_POSITION) : SV_Target {
            int2 xy = int2(p.xy) * 2;
            float3 c = (pq(xy) + pq(xy + int2(0, 1)) + pq(xy + int2(1, 0)) + pq(xy + 1)) * .25;
            float2 uv = (c.br - y(c)) / float2(1.8814, 1.4746);
            return round(512 + 896 * uv) * (64.0 / 65535);
        }
        )";
        auto compile = [&](const char* name, const char* model) {
            Ptr<ID3DBlob> blob, error;
            auto hr = D3DCompile(code, strlen(code), nullptr, nullptr, nullptr, name, model, 0, 0, &blob, &error);
            if (FAILED(hr) && error)
                throw std::runtime_error((char*)error->GetBufferPointer());
            check(hr);
            return blob;
        };
        auto v = compile("vs", "vs_5_0"), y = compile("planeY", "ps_5_0"), uv = compile("planeUV", "ps_5_0");
        check(gpu.dev->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &vertex));
        check(gpu.dev->CreatePixelShader(y->GetBufferPointer(), y->GetBufferSize(), nullptr, &luma));
        check(gpu.dev->CreatePixelShader(uv->GetBufferPointer(), uv->GetBufferSize(), nullptr, &chroma));
    }
    void convert(GPU& g, StudioSurface& source, Tex& target) {
        if (source.format != DXGI_FORMAT_R16G16B16A16_FLOAT)
            throw std::runtime_error("HDR input changed");
        auto ctx = g.ctx.Get();
        ctx->ClearState();
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vertex.Get(), nullptr, 0);
        ctx->PSSetShaderResources(0, 1, source.srv.GetAddressOf());
        for (unsigned i = 0; i < 2; ++i) {
            D3D11_RENDER_TARGET_VIEW_DESC desc{};
            desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            desc.Format = i ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R16_UNORM;
            RTV plane;
            check(g.dev->CreateRenderTargetView(target.Get(), &desc, &plane));
            ctx->OMSetRenderTargets(1, plane.GetAddressOf(), nullptr);
            D3D11_VIEWPORT viewport{0, 0, float(source.w >> i), float(source.h >> i), 0, 1};
            ctx->RSSetViewports(1, &viewport);
            ctx->PSSetShader(i ? chroma.Get() : luma.Get(), nullptr, 0);
            ctx->Draw(3, 0);
        }
        ctx->ClearState();
    }
};
