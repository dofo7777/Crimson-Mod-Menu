#pragma once
#include <ultrahdr_api.h>
#include <memory>
#include "media.h"
#include "pq.h"

enum class Still { Png = 1, Jpeg, Tiff, UltraJpeg, Avif, Jxr, Dds };

static Still resolveStill(int selected, bool hdr) {
    return selected ? Still(selected) : hdr ? Still::UltraJpeg : Still::Png;
}

static const wchar_t* stillExtension(Still format) {
    switch (format) {
    case Still::Png:
        return L".png";
    case Still::Jpeg:
    case Still::UltraJpeg:
        return L".jpg";
    case Still::Tiff:
        return L".tiff";
    case Still::Avif:
        return L".avif";
    case Still::Jxr:
        return L".jxr";
    case Still::Dds:
        return L".dds";
    }
    throw std::runtime_error("Invalid image format");
}
static void checkUltraHdr(uhdr_error_info_t status) {
    if (status.error_code != UHDR_CODEC_OK)
        throw std::runtime_error(status.has_detail ? status.detail : "Ultra HDR failed");
}

static void writeUltraHdr(const fs::path& path, std::vector<BYTE>& pixels, UINT w, UINT h) {
    using namespace DirectX::PackedVector;
    // scRGB 的单位是 80 尼特，增益图编码器以 203 尼特为参考白。只换算 RGB。
    // Scale scRGB's 80 nit unit to the encoder's 203 nit reference white, leaving alpha alone.
    for (size_t i = 0; i < pixels.size(); i += 8) {
        HALF rgb[3];
        memcpy(rgb, pixels.data() + i, sizeof rgb);
        for (auto& half : rgb) {
            float linear = XMConvertHalfToFloat(half);
            half = XMConvertFloatToHalf(std::isfinite(linear) ? std::clamp(linear, 0.f, 125.f) * (80.f / 203.f)
                                                              : 0.f);
        }
        memcpy(pixels.data() + i, rgb, sizeof rgb);
    }
    uhdr_raw_image_t input{};
    input.fmt = UHDR_IMG_FMT_64bppRGBAHalfFloat;
    input.cg = UHDR_CG_BT_709;
    input.ct = UHDR_CT_LINEAR;
    input.range = UHDR_CR_FULL_RANGE;
    input.w = w;
    input.h = h;
    input.planes[UHDR_PLANE_PACKED] = pixels.data();
    input.stride[UHDR_PLANE_PACKED] = w;
    std::unique_ptr<uhdr_codec_private_t, decltype(&uhdr_release_encoder)> enc(uhdr_create_encoder(),
                                                                               uhdr_release_encoder);
    if (!enc)
        throw std::bad_alloc();
    checkUltraHdr(uhdr_enc_set_raw_image(enc.get(), &input, UHDR_HDR_IMG));
    checkUltraHdr(uhdr_enc_set_quality(enc.get(), 95, UHDR_BASE_IMG));
    checkUltraHdr(uhdr_enc_set_quality(enc.get(), 95, UHDR_GAIN_MAP_IMG));
    checkUltraHdr(uhdr_enc_set_gainmap_scale_factor(enc.get(), 2));
    checkUltraHdr(uhdr_enc_set_using_multi_channel_gainmap(enc.get(), 1));
    checkUltraHdr(uhdr_encode(enc.get()));
    auto* data = uhdr_get_encoded_stream(enc.get());
    if (!data || !data->data_sz)
        throw std::runtime_error("Empty Ultra HDR image");
    std::ofstream file(path, std::ios::binary);
    file.exceptions(std::ios::badbit | std::ios::failbit);
    file.write(static_cast<const char*>(data->data), data->data_sz);
    file.close();
}

// 与 HDR 视频共用 GPU 的 BT.2020 和 PQ 换算。只读回一张 P010 并拆为 AV1 的十位平面。
// Reuse the video shader for BT.2020 and PQ. Read back one P010 image and split it into 10-bit AV1 planes.
static void writeAvif(GPU& g, Tex source, const fs::path& path, D3D11_TEXTURE2D_DESC desc) {
    if (!mediaAvailable())
        throw std::runtime_error("AVIF requires CrimsonStudio media");
    auto* codec = avcodec_find_encoder_by_name("libaom-av1");
    if (!codec)
        throw std::runtime_error("AVIF encoder unavailable");
    const UINT w = desc.Width, h = desc.Height;
    if ((w | h) & 1)
        throw std::runtime_error("AVIF requires even dimensions");
    StudioSurface linear{source, g.view(source), {}, w, h, desc.Format};
    PQ convert;
    convert.init(g);
    Tex pq = g.make(w, h, DXGI_FORMAT_P010, D3D11_BIND_RENDER_TARGET);
    convert.convert(g, linear, pq);
    pq->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    Tex staging;
    check(g.dev->CreateTexture2D(&desc, nullptr, &staging));
    g.ctx->CopyResource(staging.Get(), pq.Get());

    HardwareMovie image;
    HardwareMovie::allocate(image.video, codec);
    auto* v = image.video;
    v->width = w;
    v->height = h;
    v->pix_fmt = AV_PIX_FMT_YUV420P10LE;
    v->color_primaries = AVCOL_PRI_BT2020;
    v->color_trc = AVCOL_TRC_SMPTE2084;
    v->colorspace = AVCOL_SPC_BT2020_NCL;
    v->color_range = AVCOL_RANGE_MPEG;
    v->time_base = {1, 1};
    v->framerate = {1, 1};
    v->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    v->thread_count = 4;
    auto require = HardwareMovie::require;
    require(av_opt_set_int(v->priv_data, "still-picture", 1, 0));
    require(av_opt_set_int(v->priv_data, "cpu-used", 6, 0));
    require(av_opt_set_int(v->priv_data, "crf", 14, 0));
    require(avcodec_open2(v, codec, nullptr));
    auto* f = image.picture = av_frame_alloc();
    image.packet = av_packet_alloc();
    if (!f || !image.packet)
        throw std::bad_alloc();
    f->width = w;
    f->height = h;
    f->format = v->pix_fmt;
    f->color_primaries = v->color_primaries;
    f->color_trc = v->color_trc;
    f->colorspace = v->colorspace;
    f->color_range = v->color_range;
    f->pts = 0;
    f->duration = 1;
    require(av_frame_get_buffer(f, 0));
    D3D11_MAPPED_SUBRESOURCE map{};
    check(g.ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map));
    for (unsigned plane = 0; plane < 3; ++plane) {
        const UINT step = plane ? 2 : 1;
        for (UINT y = 0; y < h / step; ++y) {
            auto* row = reinterpret_cast<const uint16_t*>(static_cast<const BYTE*>(map.pData) +
                                                          size_t(y + (plane ? h : 0)) * map.RowPitch);
            auto* dst = reinterpret_cast<uint16_t*>(f->data[plane] + y * f->linesize[plane]);
            for (UINT x = 0; x < w / step; ++x)
                dst[x] = row[x * step + (plane == 2)] >> 6;
        }
    }
    g.ctx->Unmap(staging.Get(), 0);
    auto utf8 = path.u8string();
    auto url = reinterpret_cast<const char*>(utf8.c_str());
    require(avformat_alloc_output_context2(&image.file, nullptr, "avif", url));
    image.videoStream = image.add(v);
    require(avio_open(&image.file->pb, url, AVIO_FLAG_WRITE));
    require(avformat_write_header(image.file, nullptr));
    image.send(v, image.videoStream, f);
    image.send(v, image.videoStream, nullptr);
    if (image.packets != 1)
        throw std::runtime_error("Invalid AVIF picture count");
    require(av_write_trailer(image.file));
    require(avio_closep(&image.file->pb));
}
