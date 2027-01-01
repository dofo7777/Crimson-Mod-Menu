#pragma once
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/opt.h>
}

// 仅从本模组的媒体目录加载固定版本。没有可用的运行库时仍可使用系统录制器。
// Load the pinned libraries only from the mod's media directory. Keep the system writer available without them.
static bool mediaAvailable() {
    static const bool ok = [] {
        wchar_t image[MAX_PATH]{};
        if (!GetModuleFileNameW(nullptr, image, MAX_PATH))
            return false;
        auto dir = fs::path(image).parent_path() / L"CrimsonStudio" / L"media";
        for (const wchar_t* name :
             {L"avutil-61.dll", L"swresample-7.dll", L"avcodec-63.dll", L"avformat-63.dll"}) {
            const auto path = dir / name;
            auto loaded = GetModuleHandleW(name);
            if (loaded) {
                wchar_t found[MAX_PATH]{};
                if (!GetModuleFileNameW(loaded, found, MAX_PATH) || _wcsicmp(found, path.c_str()))
                    return false;
            } else if (!LoadLibraryExW(path.c_str(), nullptr,
                                       LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32))
                return false;
        }
        return true;
    }();
    return ok;
}
struct HardwareMovie {
    AVFormatContext* file = nullptr;
    AVCodecContext *video = nullptr, *sound = nullptr;
    AVStream *videoStream = nullptr, *audioStream = nullptr;
    AVBufferRef *device = nullptr, *pool = nullptr, *intel = nullptr, *mapped = nullptr;
    AVFrame *picture = nullptr, *encoded = nullptr, *audio = nullptr;
    AVPacket* packet = nullptr;
    int64_t audioSamples = 0;
    int pending = 0;
    bool started = false;
    HardwareMovie() = default;
    HardwareMovie(const HardwareMovie&) = delete;
    ~HardwareMovie() {
        if (!device && !video && !file && !packet)
            return;
        av_packet_free(&packet);
        av_frame_free(&picture);
        av_frame_free(&encoded);
        av_frame_free(&audio);
        avcodec_free_context(&video);
        avcodec_free_context(&sound);
        av_buffer_unref(&mapped);
        av_buffer_unref(&intel);
        av_buffer_unref(&pool);
        av_buffer_unref(&device);
        if (file) {
            if (file->pb)
                avio_closep(&file->pb);
            avformat_free_context(file);
        }
    }
    static void require(int result) {
        if (result < 0) {
            char text[AV_ERROR_MAX_STRING_SIZE]{};
            av_strerror(result, text, sizeof text);
            throw std::runtime_error(text);
        }
    }
    static const char* backend(UINT vendor) {
        switch (vendor) {
        case 0x10de:
            return "nvenc";
        case 0x1002:
            return "amf";
        case 0x8086:
            return "qsv";
        default:
            return nullptr;
        }
    }
    static void allocate(AVCodecContext*& ctx, const AVCodec* codec) {
        if (!codec)
            throw std::runtime_error("Hardware encoder not installed");
        ctx = avcodec_alloc_context3(codec);
        if (!ctx)
            throw std::bad_alloc();
    }
    AVStream* add(AVCodecContext* codec) {
        auto stream = avformat_new_stream(file, nullptr);
        if (!stream)
            throw std::bad_alloc();
        stream->time_base = codec->time_base;
        require(avcodec_parameters_from_context(stream->codecpar, codec));
        return stream;
    }
    void open(GPU& gpu, const fs::path& path, UINT w, UINT h, int codec, int fps, int mbps, bool captureAudio,
              bool hdr) {
        auto suffix = backend(gpu.vendor);
        if (!suffix || !mediaAvailable())
            throw std::runtime_error("No media runtime");
        const std::string name = std::string(codec == 1 ? "h264_" : codec == 2 ? "hevc_" : "av1_") + suffix;
        allocate(video, avcodec_find_encoder_by_name(name.c_str()));
        packet = av_packet_alloc();
        picture = av_frame_alloc();
        encoded = av_frame_alloc();
        device = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
        if (!packet || !picture || !encoded || !device)
            throw std::bad_alloc();
        auto context = reinterpret_cast<AVHWDeviceContext*>(device->data);
        auto d3d = static_cast<AVD3D11VADeviceContext*>(context->hwctx);
        d3d->device = gpu.dev.Get();
        d3d->device->AddRef();
        require(av_hwdevice_ctx_init(device));
        pool = av_hwframe_ctx_alloc(device);
        if (!pool)
            throw std::bad_alloc();
        auto frames = reinterpret_cast<AVHWFramesContext*>(pool->data);
        frames->width = w;
        frames->height = h;
        frames->format = AV_PIX_FMT_D3D11;
        frames->sw_format = hdr ? AV_PIX_FMT_P010LE : AV_PIX_FMT_NV12;
        static_cast<AVD3D11VAFramesContext*>(frames->hwctx)->BindFlags = D3D11_BIND_RENDER_TARGET;
        require(av_hwframe_ctx_init(pool));
        // 从游戏使用的设备派生快速同步上下文，保留原纹理和所在显卡。
        // Derive Quick Sync from this device to retain the same textures and graphics adapter.
        if (gpu.vendor == 0x8086) {
            require(av_hwdevice_ctx_create_derived(&intel, AV_HWDEVICE_TYPE_QSV, device, 0));
            require(av_hwframe_ctx_create_derived(&mapped, AV_PIX_FMT_QSV, intel, pool, AV_HWFRAME_MAP_READ));
        }
        video->hw_frames_ctx = av_buffer_ref(mapped ? mapped : pool);
        if (!video->hw_frames_ctx)
            throw std::bad_alloc();
        video->pix_fmt = mapped ? AV_PIX_FMT_QSV : AV_PIX_FMT_D3D11;
        video->sw_pix_fmt = frames->sw_format;
        video->width = w;
        video->height = h;
        video->time_base = {1, 90000};
        video->framerate = {fps, 1};
        video->bit_rate = int64_t(mbps) * 1000000;
        video->gop_size = fps * 2;
        video->max_b_frames = 0;
        video->flags |= AV_CODEC_FLAG_GLOBAL_HEADER | AV_CODEC_FLAG_FRAME_DURATION;
        video->color_primaries = hdr ? AVCOL_PRI_BT2020 : AVCOL_PRI_BT709;
        video->color_trc = hdr ? AVCOL_TRC_SMPTE2084 : AVCOL_TRC_BT709;
        video->colorspace = hdr ? AVCOL_SPC_BT2020_NCL : AVCOL_SPC_BT709;
        video->color_range = AVCOL_RANGE_MPEG;
        if (gpu.vendor == 0x10de) {
            av_opt_set(video->priv_data, "preset", "p4", 0);
            av_opt_set(video->priv_data, "tune", "ll", 0);
            av_opt_set(video->priv_data, "zerolatency", "1", 0);
        }
        require(avcodec_open2(video, nullptr, nullptr));
        if (path.empty()) {
            auto surface = acquire();
            const float clear[4]{};
            D3D11_RENDER_TARGET_VIEW_DESC view{};
            view.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            for (int plane = 0; plane < 2; ++plane) {
                view.Format = hdr ? (plane ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R16_UNORM)
                                  : (plane ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8_UNORM);
                RTV target;
                check(gpu.dev->CreateRenderTargetView(surface.Get(), &view, &target));
                gpu.ctx->ClearRenderTargetView(target.Get(), clear);
            }
            gpu.ctx->Flush();
            write(0, 10000000 / fps);
            send(video, nullptr, nullptr);
            if (!packets)
                throw std::runtime_error("No encoded packet");
            return;
        }
        auto utf8 = path.u8string();
        auto url = reinterpret_cast<const char*>(utf8.c_str());
        require(avformat_alloc_output_context2(&file, nullptr, "mp4", url));
        videoStream = add(video);
        videoStream->avg_frame_rate = video->framerate;
        if (captureAudio) {
            allocate(sound, avcodec_find_encoder(AV_CODEC_ID_AAC));
            sound->sample_rate = 48000;
            sound->time_base = {1, 48000};
            sound->sample_fmt = AV_SAMPLE_FMT_FLTP;
            sound->bit_rate = 256000;
            av_channel_layout_default(&sound->ch_layout, 2);
            sound->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
            require(avcodec_open2(sound, nullptr, nullptr));
            audioStream = add(sound);
            audio = av_frame_alloc();
            if (!audio)
                throw std::bad_alloc();
            audio->format = sound->sample_fmt;
            audio->sample_rate = sound->sample_rate;
            require(av_channel_layout_copy(&audio->ch_layout, &sound->ch_layout));
            audio->nb_samples = sound->frame_size;
            require(av_frame_get_buffer(audio, 0));
        }
        // 录制时分片写盘，中断时保留完整分片，正常结束仍生成普通 MP4。
        // Preserve complete fragments on interruption and finalize a standard MP4 on normal close.
        // 用编辑列表表达 AAC 预卷，避免把首个视频帧延长 1024 个音频采样。
        // Represent AAC priming with an edit list instead of stretching the first frame by 1024 samples.
        file->avoid_negative_ts = AVFMT_AVOID_NEG_TS_DISABLED;
        require(av_opt_set_int(file->priv_data, "use_editlist", 1, 0));
        require(av_opt_set(file->priv_data, "movflags", "hybrid_fragmented+frag_keyframe+delay_moov", 0));
        require(av_opt_set_int(file->priv_data, "frag_duration", 1000000, 0));
        require(avio_open(&file->pb, url, AVIO_FLAG_READ_WRITE));
        require(avformat_write_header(file, nullptr));
        started = true;
    }
    // 视频处理器直接写编码器池中的纹理，编码器持有引用期间不会重用。
    // Render directly into the encoder pool. Retained frames cannot be overwritten by subsequent submissions.
    Tex acquire() {
        av_frame_unref(picture);
        require(av_hwframe_get_buffer(pool, picture, 0));
        return Tex(reinterpret_cast<ID3D11Texture2D*>(picture->data[0]));
    }
    unsigned packets = 0;
    void send(AVCodecContext* codec, AVStream* stream, AVFrame* frame) {
        require(avcodec_send_frame(codec, frame));
        for (;;) {
            int result = avcodec_receive_packet(codec, packet);
            if (result == AVERROR(EAGAIN) || result == AVERROR_EOF)
                break;
            require(result);
            ++packets;
            if (stream) {
                av_packet_rescale_ts(packet, codec->time_base, stream->time_base);
                packet->stream_index = stream->index;
                require(av_interleaved_write_frame(file, packet));
            }
            av_packet_unref(packet);
        }
    }
    void write(int64_t t, int64_t duration) {
        AVFrame* f = picture;
        if (mapped) {
            av_frame_unref(encoded);
            encoded->format = AV_PIX_FMT_QSV;
            encoded->hw_frames_ctx = av_buffer_ref(mapped);
            if (!encoded->hw_frames_ctx)
                throw std::bad_alloc();
            require(av_hwframe_map(encoded, picture, AV_HWFRAME_MAP_READ));
            f = encoded;
        }
        f->pts = av_rescale_q(t, {1, 10000000}, video->time_base);
        f->duration = av_rescale_q(t + duration, {1, 10000000}, video->time_base) - f->pts;
        send(video, videoStream, f);
    }
    void emitAudio() {
        audio->pts = audioSamples;
        audio->nb_samples = pending;
        send(sound, audioStream, audio);
        audioSamples += pending;
        pending = 0;
    }
    void append(const std::vector<int16_t>& pcm) {
        for (size_t i = 0; i < pcm.size(); i += 2) {
            if (!pending)
                require(av_frame_make_writable(audio));
            for (int ch = 0; ch < 2; ++ch)
                reinterpret_cast<float*>(audio->data[ch])[pending] = pcm[i + ch] / 32768.f;
            if (++pending == sound->frame_size)
                emitAudio();
        }
    }
    void finish() {
        if (!started)
            return;
        started = false;
        send(video, videoStream, nullptr);
        if (sound) {
            if (pending)
                emitAudio();
            send(sound, audioStream, nullptr);
        }
        require(av_write_trailer(file));
        require(avio_closep(&file->pb));
    }
};
