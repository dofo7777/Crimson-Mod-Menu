#pragma once
#include "movie.h"
#include <SpoutDX.h>
static constexpr char id[] = "crimson_studio", streamId[] = "view";
static crimson::v1::ModHostSession session;
static std::atomic_bool entered, quitRequested, gameplay, characterPage;
static CrimsonModCustomPageCallbacks g_studioCallbacks{};
// 宿主会延后到下次渲染才派发旧页面的退出。只有当前代次能结束会话。
// A previous page may exit on a later render. Only the current generation can end this session.
struct PreviewLifetime {
    std::mutex guard;
    uintptr_t generation = 0;
    void invalidate() {
        std::lock_guard lock(guard);
        ++generation;
    }
    void* begin() {
        std::lock_guard lock(guard);
        quitRequested = false;
        return reinterpret_cast<void*>(++generation);
    }
    void enter(void* token) {
        std::lock_guard lock(guard);
        if (uintptr_t(token) == generation) {
            entered = true;
            studioWake().notify();
        }
    }
    void exit(void* token) {
        std::lock_guard lock(guard);
        if (uintptr_t(token) != generation || gameplay)
            return;
        optics.clear();
        simulation.release();
        entered = false;
        quitRequested = true;
        studioWake().notify();
    }
};
static PreviewLifetime pageLife;
static bool showPreview(bool character) {
    CrimsonCustomPageOptions page{};
    page.struct_size = sizeof page;
    page.flags = CRIMSON_PAGE_PREVIEW | CRIMSON_PAGE_RETURN_TO_GAME;
    if (character)
        page.flags |= CRIMSON_PAGE_GAME_CONTROLS;
    page.callbacks = g_studioCallbacks;
    page.user_data = pageLife.begin();
    page.callbacks.on_enter = [](const char*, void* token) { pageLife.enter(token); };
    page.callbacks.on_exit = [](const char*, void* token) { pageLife.exit(token); };
    if (!session.Api().open_custom_page_ex(id, character ? "preset" : "view", &page))
        return false;
    return session.Api().set_capture_exclusion(id, nullptr, 1) != 0;
}
static Bridge bridge;
// 每张纹理使用独立的归还围栏，防止一张纹理的完成值提前解锁另一张。
// Use one release fence per texture so a later completion cannot unlock a different buffer.
struct Preview {
    struct Buffer {
        Ptr<ID3D12Resource> tex;
        Ptr<ID3D12Fence> release;
        Ptr<ID3D11Query> ready;
        Tex target;
        RTV rtv;
        uint64_t issued = 0, index = 0;
        bool pending = false;
        UINT w = 0, h = 0;
        DXGI_FORMAT fmt{};
    };
    Buffer pool[5]{};
    uint64_t serial = 0, posted = 0;
    Ptr<ID3D11PixelShader> ps;
    // [GameCSS] gamecommon.css:137 .ui-scale-center-mid 的居中画布与宿主面板共享显示坐标。
    // [GameCSS] gamecommon.css:137 align the centered .ui-scale-center-mid canvas with the host panel.
    void send(GPU& g, StudioSurface& screen, Bridge& b, ColorPass& pass, Crop area = {0, 0, 1, 1},
              bool cinema = false, bool zebra = false) {
        D3D11_TEXTURE2D_DESC src;
        b.raw->GetDesc(&src);
        auto fmt = src.Format;
        UINT width = src.Width, height = src.Height;
        if (fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)
            fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
        if (fmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)
            fmt = DXGI_FORMAT_B8G8R8A8_UNORM;
        Buffer *next = nullptr, *ready = nullptr;
        for (auto& p : pool) {
            if (p.pending) {
                auto hr = g.ctx->GetData(p.ready.Get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
                check(hr);
                if (hr != S_OK)
                    continue;
                p.pending = false;
                if (p.index > posted && p.fmt == fmt && p.w == width && p.h == height &&
                    (!ready || ready->index < p.index))
                    ready = &p;
            }
        }
        if (ready) {
            auto& p = *ready;
            if (session.Api().set_page_texture(id, p.tex.Get(), p.release.Get(), p.issued + 1)) {
                p.issued++;
                posted = p.index;
            }
        }
        for (auto& p : pool)
            if (!p.pending && (!p.release || p.release->GetCompletedValue() == p.issued)) {
                next = &p;
                break;
            }
        if (!next)
            return;
        auto& p = *next;
        if (!p.tex || p.w != width || p.h != height || p.fmt != fmt) {
            p = Buffer{};
            auto d = b.device.Get();
            D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
            D3D12_RESOURCE_DESC desc{D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                     0,
                                     width,
                                     height,
                                     1,
                                     1,
                                     fmt,
                                     {1, 0},
                                     D3D12_TEXTURE_LAYOUT_UNKNOWN,
                                     D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET |
                                         D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS};
            check(d->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &desc, D3D12_RESOURCE_STATE_COMMON,
                                             nullptr, IID_PPV_ARGS(&p.tex)));
            check(d->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&p.release)));
            Ptr<ID3D11Device1> dev;
            check(g.dev.As(&dev));
            HANDLE handle = nullptr;
            check(d->CreateSharedHandle(p.tex.Get(), nullptr, GENERIC_ALL, nullptr, &handle));
            auto hr = dev->OpenSharedResource1(handle, IID_PPV_ARGS(&p.target));
            CloseHandle(handle);
            check(hr);
            p.rtv = g.target(p.target);
            D3D11_QUERY_DESC query{D3D11_QUERY_EVENT};
            check(g.dev->CreateQuery(&query, &p.ready));
            p.w = width;
            p.h = height;
            p.fmt = fmt;
        }
        if (!ps) {
            const char* shader = R"(
                Texture2D image;SamplerState samp;
                cbuffer Out{float hdr,white,fp16,cinema;float4 rect;float4 extra;};
                float4 main(float4 pos:SV_Position,float2 uv:TEXCOORD0):SV_Target {
                    uv=(uv-rect.xy)/rect.zw;
                    bool outside = any(uv < 0) || any(uv > 1);
                    float3 c = image.SampleLevel(samp, uv, 0).rgb;
                    if (outside)
                        c = cinema ? float3(0,0,0) : float3(.086,.082,.075);
                    if (!outside && extra.x > .5) {
                        float lum = dot(c, float3(.2126, .7152, .0722));
                        float thr = hdr > .5 ? (fp16 ? max(80.0, white) / 80.0 * 1.02 : .98) : .98;
                        if (lum > thr && ((int(pos.x + pos.y) / 6) & 1) != 0)
                            c = fp16 ? float3(4, .6, .2) : float3(1, .25, .1);
                    }
                    if(hdr==0)return float4(c,1);
                    c = fp16 && !outside ? c * 80 : pow(c, 2.2) * max(80, white);
                    if(hdr==1)return float4(c/80,1);
                    float3 a=pow(mul(float3x3(.6274,.3293,.0433,.0691,.9195,.0114,.0164,.088,.8956),c)/10000,.1593017578);
                    return float4(pow((.8359375+18.8515625*a)/(1+18.6875*a),78.84375),1);
                })";
            Ptr<ID3DBlob> blob;
            check(D3DCompile(shader, strlen(shader), nullptr, nullptr, nullptr, "main", "ps_5_0", 0, 0, &blob,
                             nullptr));
            check(g.dev->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &ps));
        }
        auto ctx = g.ctx.Get();
        ctx->ClearState();
        D3D11_VIEWPORT vp{0, 0, float(p.w), float(p.h), 0, 1};
        ctx->RSSetViewports(1, &vp);
        std::array<float, sizeof(ColorPass::Params) / sizeof(float)> constants{
            float(b.hdr),
            b.white,
            screen.format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 1.f : 0.f,
            cinema ? 1.f : 0.f,
            area.x,
            area.y,
            area.w,
            area.h,
            zebra ? 1.f : 0.f};
        ctx->UpdateSubresource(pass.params.Get(), 0, nullptr, constants.data(), 0, 0);
        ctx->OMSetRenderTargets(1, p.rtv.GetAddressOf(), nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(pass.vs.Get(), nullptr, 0);
        ctx->PSSetShader(ps.Get(), nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, pass.params.GetAddressOf());
        ctx->PSSetShaderResources(0, 1, screen.srv.GetAddressOf());
        ctx->PSSetSamplers(0, 1, pass.sampler.GetAddressOf());
        ctx->Draw(3, 0);
        ctx->ClearState();
        ctx->End(p.ready.Get());
        ctx->Flush();
        p.pending = true;
        p.index = ++serial;
    }
};
static bool subscribe(UINT source) {
    CrimsonFrameStreamConfig cfg{};
    cfg.struct_size = sizeof cfg;
    cfg.source = source;
    cfg.on_frame = Bridge::frame;
    cfg.user_data = &bridge;
    if (!session.Api().set_frame_stream(id, streamId, &cfg))
        return false;
    bridge.select(source);
    return true;
}
static void leave() {
    pageLife.invalidate();
    optics.clear();
    simulation.release();
    session.Api().set_page_texture(id, nullptr, nullptr, 0);
    session.Api().set_frame_stream(id, streamId, nullptr);
    enableCamera(false);
    entered = false;
    if (!gameplay.exchange(false))
        session.Api().close_custom_page(id);
    characterPage = false;
    session.Api().set_draw_layer(id, "record", nullptr);
}
static bool openStudio(int source, CrimsonModCustomPageCallbacks callbacks) {
    g_studioCallbacks = callbacks;
    if (!subscribe(source))
        return false;
    if (!showPreview(false)) {
        leave();
        return false;
    }
    enableCamera(true);
    return true;
}
// 拍摄或录制结束后从游戏控制或预设运镜页返回编辑页，保留所有参数、机位与时间轴状态。
// Return to the studio editor page after shooting or recording finishes, preserving all settings, views, and timeline state.
static bool returnToStudio() {
    const bool wasGameplay = gameplay.exchange(false);
    const bool wasCharacter = characterPage.exchange(false);
    session.Api().set_draw_layer(id, "record", nullptr);
    if (!wasGameplay && !wasCharacter)
        return true;
    if (!showPreview(false))
        return false;
    enableCamera(true);
    return true;
}