#pragma once
#include "color.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <codecapi.h>
#include <mferror.h>
#include <memory>
// 视频帧和游戏音频都换算到同一性能计数器的百纳秒时间轴。
// Express video frames and game audio in 100 ns units on the same performance counter.
static LONGLONG clock100(uint64_t ticks = 0) {
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    if (ticks)
        t.QuadPart = ticks;
    return (t.QuadPart / f.QuadPart) * 10000000 + (t.QuadPart % f.QuadPart) * 10000000 / f.QuadPart;
}
static const GUID codecs[] = {MFVideoFormat_H264, MFVideoFormat_H264, MFVideoFormat_HEVC, MFVideoFormat_AV1};
// 使用游戏设备的 LUID 二进制值，双显卡机器上排除另一个适配器的编码器。
// Match the binary LUID of the game device to exclude encoders belonging to other adapters.
static bool encoder(const GPU& gpu, const GUID& type) {
    Ptr<IMFAttributes> filter;
    if (FAILED(MFCreateAttributes(&filter, 1)) ||
        FAILED(
            filter->SetBlob(MFT_ENUM_ADAPTER_LUID, reinterpret_cast<const BYTE*>(&gpu.adapterId), sizeof(LUID))))
        return false;
    MFT_REGISTER_TYPE_INFO out{MFMediaType_Video, type};
    IMFActivate** items = nullptr;
    UINT32 n = 0;
    if (FAILED(
            MFTEnum2(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE, nullptr, &out, filter.Get(), &items, &n)))
        return false;
    for (UINT32 i = 0; i < n; i++)
        items[i]->Release();
    CoTaskMemFree(items);
    return n > 0;
}
#include "sound.h"
#include "pq.h"
#include "media.h"
struct Movie {
    Ptr<IMFSinkWriter> sink;
    Ptr<IMFDXGIDeviceManager> manager;
    Ptr<ID3D11VideoDevice> vd;
    Ptr<ID3D11VideoContext> vc;
    Ptr<ID3D11VideoProcessorEnumerator> formats;
    Ptr<ID3D11VideoProcessor> processor;
    UINT w = 0, h = 0;
    DWORD video = 0, sound = 0;
    bool started = false, hdr10 = false;
    PQ pq;
    Ptr<ID3D11VideoProcessorInputView> inputView;
    Tex inputTexture;
    std::unique_ptr<HardwareMovie> direct;
    void open(GPU& gpu, fs::path file, UINT width, UINT height, int codec, int fps, int mbps, bool audio,
              bool hdr = false) {
        hdr10 = hdr;
        if (hdr10)
            pq.init(gpu);
        w = width;
        h = height;
        check(gpu.dev.As(&vd));
        check(gpu.ctx.As(&vc));
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC spec{};
        spec.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        spec.InputWidth = spec.OutputWidth = w;
        spec.InputHeight = spec.OutputHeight = h;
        spec.InputFrameRate = spec.OutputFrameRate = {UINT(fps), 1};
        check(vd->CreateVideoProcessorEnumerator(&spec, &formats));
        check(vd->CreateVideoProcessor(formats.Get(), 0, &processor));
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE srgb{}, bt709{};
        bt709.YCbCr_Matrix = 1;
        bt709.Nominal_Range = 1;
        srgb.Nominal_Range = 2;
        vc->VideoProcessorSetStreamColorSpace(processor.Get(), 0, &srgb);
        vc->VideoProcessorSetOutputColorSpace(processor.Get(), &bt709);
        if (!file.empty() && (hdr ? gpu.caps.directHdr[codec] : gpu.caps.direct[codec])) {
            direct = std::make_unique<HardwareMovie>();
            try {
                direct->open(gpu, file, w, h, codec, fps, mbps, audio, hdr);
                started = true;
                return;
            } catch (const std::exception&) {
                direct.reset();
                if (!supports(gpu, codec, hdr))
                    throw;
            }
        }
        Ptr<IMFAttributes> attr;
        check(MFCreateAttributes(&attr, 4));
        UINT token = 0;
        check(MFCreateDXGIDeviceManager(&token, &manager));
        check(manager->ResetDevice(gpu.dev.Get(), token));
        check(attr->SetBlob(MFT_ENUM_ADAPTER_LUID, reinterpret_cast<const BYTE*>(&gpu.adapterId), sizeof(LUID)));
        check(attr->SetUnknown(MF_SINK_WRITER_D3D_MANAGER, manager.Get()));
        check(attr->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE));
        // 在同一台显卡上协商输入格式。探测只使用内存流，不创建测试文件或开始录制。
        // Negotiate on this adapter. Probing uses an in-memory stream and never opens a file or starts recording.
        if (file.empty()) {
            Ptr<IStream> stream;
            Ptr<IMFByteStream> bytes;
            check(CreateStreamOnHGlobal(nullptr, TRUE, &stream));
            check(MFCreateMFByteStreamOnStream(stream.Get(), &bytes));
            check(attr->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4));
            check(MFCreateSinkWriterFromURL(nullptr, bytes.Get(), attr.Get(), &sink));
        } else {
            check(MFCreateSinkWriterFromURL(file.c_str(), nullptr, attr.Get(), &sink));
        }
        for (int input = 0; input < 2; input++) {
            Ptr<IMFMediaType> t;
            check(MFCreateMediaType(&t));
            check(t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
            check(t->SetGUID(MF_MT_SUBTYPE,
                             input ? (hdr10 ? MFVideoFormat_P010 : MFVideoFormat_NV12) : codecs[codec]));
            check(t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
            check(t->SetUINT32(MF_MT_YUV_MATRIX,
                               hdr10 ? MFVideoTransferMatrix_BT2020_10 : MFVideoTransferMatrix_BT709));
            if (hdr10) {
                check(t->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT2020));
                check(t->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_2084));
                check(t->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235));
                if (!input)
                    check(t->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH265VProfile_Main_420_10));
            }
            check(MFSetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, w, h));
            check(MFSetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, fps, 1));
            check(MFSetAttributeRatio(t.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1));
            if (input)
                check(sink->SetInputMediaType(video, t.Get(), nullptr));
            else {
                check(t->SetUINT32(MF_MT_AVG_BITRATE, mbps * 1000000));
                check(sink->AddStream(t.Get(), &video));
            }
        }
        // 枚举成功仍可能被写入器替换为软件编码。检查实际协商出的异步 GPU 编码器。
        // The writer can still substitute a software encoder. Inspect the negotiated asynchronous GPU transform.
        Ptr<IMFSinkWriterEx> writer;
        check(sink.As(&writer));
        bool hardware = false;
        for (DWORD index = 0;; ++index) {
            GUID category{};
            Ptr<IMFTransform> transform;
            if (FAILED(writer->GetTransformForStream(video, index, &category, &transform)))
                break;
            if (category != MFT_CATEGORY_VIDEO_ENCODER)
                continue;
            Ptr<IMFAttributes> attrs;
            hardware = SUCCEEDED(transform->GetAttributes(&attrs)) &&
                       MFGetAttributeUINT32(attrs.Get(), MF_SA_D3D11_AWARE, 0) &&
                       MFGetAttributeUINT32(attrs.Get(), MF_TRANSFORM_ASYNC, 0);
            break;
        }
        if (!hardware)
            throw std::runtime_error("Hardware encoder unavailable");
        if (audio)
            for (int input = 0; input < 2; input++) {
                Ptr<IMFMediaType> t;
                check(MFCreateMediaType(&t));
                check(t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio));
                check(t->SetGUID(MF_MT_SUBTYPE, input ? MFAudioFormat_PCM : MFAudioFormat_AAC));
                check(t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2));
                check(t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000));
                check(t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16));
                check(t->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, input ? 192000 : 24000));
                if (input) {
                    check(t->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4));
                    check(sink->SetInputMediaType(sound, t.Get(), nullptr));
                } else
                    check(sink->AddStream(t.Get(), &sound));
            }
        if (file.empty())
            return;
        check(sink->BeginWriting());
        started = true;
    }
    static bool supports(GPU& gpu, int codec, bool hdr = false) {
        if (!encoder(gpu, codecs[codec]))
            return false;
        try {
            Movie probe;
            probe.open(gpu, {}, 1280, 720, codec, 30, 12, false, hdr);
            return true;
        } catch (const std::exception&) {
            return false;
        }
    }
    static void detect(GPU& gpu) {
        auto test = [&](int codec, bool hdr) {
            try {
                HardwareMovie probe;
                probe.open(gpu, {}, 1280, 720, codec, 30, 12, false, hdr);
                return true;
            } catch (const std::exception& e) {
#ifdef STUDIO_OFFLINE
                printf("Direct codec=%d hdr=%d unavailable %s\n", codec, int(hdr), e.what());
#endif
                return false;
            }
        };
        for (int i = 1; i <= 3; ++i) {
            gpu.caps.direct[i] = test(i, false);
            gpu.caps.sdr[i] = gpu.caps.direct[i] || supports(gpu, i);
            if (i > 1 && gpu.caps.direct[i])
                gpu.caps.directHdr[i] = test(i, true);
        }
        gpu.caps.hdr10 = gpu.caps.sdr[2] && (gpu.caps.directHdr[2] || supports(gpu, 2, true));
    }
    void write(GPU& gpu, StudioSurface& src, LONGLONG time, LONGLONG duration) {
        if (w != src.w || h != src.h)
            throw std::runtime_error("Frame size changed. Recording stopped.");
        // 系统写入器可异步持有样本，不能重写上帧的表面。直接编码路径从编码器纹理池获取。
        // The system writer can retain a sample asynchronously. Never overwrite its surface. Direct codecs pool frames.
        auto surface = direct
                           ? direct->acquire()
                           : gpu.make(w, h, hdr10 ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12, D3D11_BIND_RENDER_TARGET);
        if (hdr10)
            pq.convert(gpu, src, surface);
        else {

            Ptr<ID3D11VideoProcessorOutputView> out;
            D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC iv{};
            iv.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
            D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ov{};
            ov.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
            if (inputTexture.Get() != src.tex.Get()) {
                inputView.Reset();
                check(vd->CreateVideoProcessorInputView(src.tex.Get(), formats.Get(), &iv, &inputView));
                inputTexture = src.tex;
            }
            check(vd->CreateVideoProcessorOutputView(surface.Get(), formats.Get(), &ov, &out));
            D3D11_VIDEO_PROCESSOR_STREAM stream{};
            stream.Enable = TRUE;
            stream.pInputSurface = inputView.Get();
            check(vc->VideoProcessorBlt(processor.Get(), out.Get(), 0, 1, &stream));
        }
        if (direct) {
            direct->write(time, duration);
            return;
        }
        Ptr<IMFMediaBuffer> buf;
        check(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), surface.Get(), 0, FALSE, &buf));
        check(buf->SetCurrentLength(w * h * 3 / (hdr10 ? 1 : 2)));
        Ptr<IMFSample> sample;
        check(MFCreateSample(&sample));
        check(sample->AddBuffer(buf.Get()));
        check(sample->SetSampleTime(time));
        check(sample->SetSampleDuration(duration));
        check(sink->WriteSample(video, sample.Get()));
    }
    HRESULT finish() {
        if (!started)
            return S_OK;
        started = false;
        if (direct) {
            try {
                direct->finish();
                return S_OK;
            } catch (...) {
                return E_FAIL;
            }
        }
        return sink->Finalize();
    }
    ~Movie() {
        finish();
    }
};
// 用同一组视频时间戳驱动原片和成片的游戏音轨。
// Use one video clock to align game audio in both original and edited files.
struct Take {
    std::unique_ptr<Movie> out[2];
    SoundTrack audio;
    LONGLONG origin = -1, next = 0, period = 0, step = 0;
    uint64_t count = 0;
    int fps = 0;
    int sampling = 0;
    int codec = 0, bitrate = 0, selection = 0, container = 0, outputMode = 0;
    fs::path seqDir;
    uint64_t previousSamples = 0, previousFrames = 0;
    double previousDuration = 0;
    bool matches(const Project& p) const {
        return container != 0 || (selection == p.codec && bitrate == p.mbps);
    }
    uint64_t samples = 0, budget = 0, seen = 0;
    uint64_t acceptedTick = 0, lastFrame = 0, requestedPose = 0;
    bool trackCamera = false;
    bool shutter = false, frozen = false, hdr10 = false;
    double armed = 0;
    bool accelerated = false;
    double interval = 0;
    bool controlled() const {
        return sampling > 0 || accelerated;
    }
    uint64_t frameCount() const {
        return previousFrames + count;
    }
    uint64_t targetFrames(double duration) const {
        if (budget)
            return shutter ? budget / 2 : budget;
        if (duration <= 0)
            return 0;
        return uint64_t(std::ceil(duration / (lapse ? interval : playback / fps) - 1.e-6));
    }
    bool due(LONGLONG now) const {
        return controlled() || origin < 0 || now - origin >= next;
    }
    uint64_t nextCaptureTick() const {
        if (controlled() || shutter || origin < 0)
            return 0;
        LARGE_INTEGER frequency;
        QueryPerformanceFrequency(&frequency);
        const uint64_t t = origin + next;
        return t / 10000000 * frequency.QuadPart + (t % 10000000 * frequency.QuadPart + 9999999) / 10000000;
    }
    double sampleTime(uint64_t n) const {
        return accelerated ? n * interval : double(n) / sampling;
    }
    void configure(const Project& p) {
        fps = p.outputRate();
        sampling = p.shutter && !p.lockShutter && !p.freezeTake ? 0 : p.sampleRate();
        shutter = p.shutter;
        frozen = p.freezeTake;
        trackCamera = p.track;
        lapse = !shutter && !sampling && p.interval > 0;
        interval = std::max(double(p.interval), 1. / fps);
        accelerated = lapse && !frozen && simulation.ready && interval * fps > 1.00001;
        const double duration = p.limit > 0 ? p.limit : p.track ? p.duration() / p.speed : 0;
        budget =
            uint64_t(std::ceil(std::max(0., (accelerated ? duration / interval : duration * sampling) - 1e-6)));
        if (!duration)
            budget = 0;
        if (shutter && (budget & 1))
            ++budget;
    }
    // 记录此次请求的机位，暂停拍摄时无需等待模拟时钟前进。
    // Record the requested pose. Frozen takes need no advance of the simulation clock.
    void request(double now) {
        armed = now;
        requestedPose = trackCamera ? currentPoseRevision() : 0;
        if (accelerated) {
            simulation.accelerate(interval, fps);
        } else if (frozen) {
            simulation.pause();
            LARGE_INTEGER t;
            QueryPerformanceCounter(&t);
            simulation.consumed.store(t.QuadPart);
            simulation.completed.store(t.QuadPart);
        } else
            simulation.arm(sampling);
    }
    bool timedOut(double now) const {
        return controlled() && now - armed > 5 + (accelerated ? interval : 0);
    }
    // 每次逻辑推进只收一张新图。捕获时间在游戏更新完成和预设机位生效之后才有效。
    // Accept one fresh frame per step after the update and the requested track pose have reached the renderer.
    bool accept(uint64_t stamp, uint64_t frameIndex) {
        const auto tick = simulation.consumed.load();
        const auto done = simulation.updateHook ? simulation.completed.load() : tick;
        if (!tick || tick <= acceptedTick || done < tick || stamp <= done || stamp <= seen ||
            (frameIndex && frameIndex <= lastFrame) || !poseCaptured(requestedPose, stamp))
            return false;
        acceptedTick = tick;
        lastFrame = frameIndex;
        seen = stamp;
        return true;
    }
    bool lapse = false;
    double playback = 1;
    LONGLONG elapsed = 0;
    void start(GPU& gpu, Project& p, const fs::path& base, StudioSurface& clean, StudioSurface& edited, bool hdr,
               bool inheritAudio = false) {
        configure(p);
        container = p.container;
        outputMode = p.output;
        playback = (shutter || lapse || sampling) ? 1 : p.playback;
        step = 10000000 / fps;
        period = lapse ? std::max<LONGLONG>(step, LONGLONG(10000000 * p.interval)) : LONGLONG(step * playback);
        if (container != 0) {
            seqDir = base;
            fs::create_directories(seqDir);
            hdr10 = hdr && container == 2;
            return;
        }
        if (p.audio && !lapse && !inheritAudio) {
            if (!mixBus.start())
                throw std::runtime_error("Game audio unavailable");
            audio.active = true;
        }
        codec = gpu.caps.select(p.codec, hdr, p.hdrMovie);
        if (!codec)
            throw std::runtime_error("Hardware encoder unavailable");
        hdr10 = hdr && p.hdrMovie && gpu.caps.encodesHdr(codec);
        selection = p.codec;
        bitrate = p.mbps;
        for (int i = 0; i < 2; i++)
            if (p.output == i + 1) {
                auto& s = i ? edited : clean;
                auto m = std::make_unique<Movie>();
                m->open(gpu, base.wstring() + (i ? L"_edit.mp4" : L"_original.mp4"), s.w, s.h, codec, fps, p.mbps,
                        audio.active || inheritAudio, hdr10);
                out[i] = std::move(m);
            }
    }
    // 只有完整曝光才能切段，承接尚未写入的模拟步，避免重复推动世界时间。
    // Split on a complete exposure and carry the pending simulation tick without advancing the world again.
    std::unique_ptr<Take> split(GPU& gpu, Project& p, const fs::path& base, StudioSurface& clean,
                                StudioSurface& edited, bool hdr) {
        // 先建立新编码器，失败时旧文件和游戏音频继续录制。
        // Prepare replacement encoders first. A rejected format leaves the old files and game mix active.
        auto segment = std::make_unique<Take>();
        try {
            Project settings = p;
            settings.track = trackCamera;
            segment->start(gpu, settings, base, clean, edited, hdr, audio.active);
        } catch (const std::exception&) {
            p.codec = selection;
            p.mbps = bitrate;
            return {};
        }
        flush(true);
        if (audio.active) {
            segment->audio.active = true;
            audio.active = false;
        }
        close();
        segment->previousSamples = previousSamples + samples;
        segment->previousFrames = frameCount();
        segment->previousDuration = previousDuration + elapsed * 1e-7;
        segment->armed = clock100() * 1e-7;
        segment->seen = seen;
        segment->lastFrame = lastFrame;
        segment->acceptedTick = acceptedTick;
        segment->requestedPose = requestedPose;
        return segment;
    }
    void push(GPU& gpu, StudioSurface& clean, StudioSurface& edited, uint64_t stamp) {
        auto now = clock100(stamp);
        if (origin < 0)
            origin = now;
        auto t = now - origin;
        if (due(now)) {
            LONGLONG pts = sampling || lapse ? LONGLONG(count) * 10000000 / fps : LONGLONG(t / playback);
            elapsed = sampling || lapse ? LONGLONG(count + 1) * 10000000 / fps : pts + step;
            if (container != 0) {
                wchar_t num[32];
                swprintf_s(num, L"%06llu", static_cast<unsigned long long>(count + 1));
                const Still fmt = container == 2 ? Still::Dds : Still::Png;
                if (outputMode != 2)
                    photo(gpu, clean.tex, (seqDir / (std::wstring(num) + L"_original")).wstring(), fmt);
                if (outputMode != 1)
                    photo(gpu, edited.tex, (seqDir / (std::wstring(num) + L"_edit")).wstring(), fmt);
            } else {
                for (int i = 0; i < 2; i++)
                    if (out[i])
                        out[i]->write(gpu, i ? edited : clean, pts, elapsed - pts);
            }
            count++;
            next = (t / period + 1) * period;
        }
        if (audio.active && !sampling) {
            const auto cursor = audio.pending.empty() ? audio.written : audio.pending.back().until;
            const auto end = elapsed * 48000 / 10000000;
            if (end > cursor) {
                auto source = [&](int64_t n) { return origin + int64_t(double(n) * 10000000 * playback / 48000); };
                audio.queue(source(cursor), source(end) - source(cursor), end);
            }
        }
        flush(false);
    }
    void queueStep(int64_t tick) {
        const int64_t outputRate = shutter ? fps * 2 : fps;
        audio.queue(tick, 10000000 / sampling, int64_t(samples + 1) * 48000 / outputRate);
    }
    void flush(bool final) {
        const int64_t deadline = clock100() + 1200000;
        while (!audio.pending.empty()) {
            auto slice = audio.pending.front();
            if (slice.until > (elapsed * 48000 + 5000000) / 10000000)
                break;
            // 等待实际混音数据就绪，留出波形匹配与滤波所需的采样余量。
            // Wait for actual mix samples including the waveform search and filter lookahead.
            const auto target = mixBus.sampleAt(slice.start + slice.span) + 320;
            if (mixBus.head.load() < target) {
                if (!final)
                    break;
                mixBus.waitForTail(target, deadline);
            }
            audio.pending.pop_front();
            const auto start = audio.written * 10000000 / 48000;
            auto pcm = audio.render(slice);
            if (pcm.empty())
                continue;
            bool needsMf = false;
            for (auto& m : out)
                if (m) {
                    if (m->direct)
                        m->direct->append(pcm);
                    else
                        needsMf = true;
                }
            if (!needsMf)
                continue;
            auto bytes = DWORD(pcm.size() * sizeof(int16_t));
            Ptr<IMFMediaBuffer> buf;
            check(MFCreateMemoryBuffer(bytes, &buf));
            BYTE* dst = nullptr;
            check(buf->Lock(&dst, nullptr, nullptr));
            memcpy(dst, pcm.data(), bytes);
            check(buf->Unlock());
            check(buf->SetCurrentLength(bytes));
            Ptr<IMFSample> sample;
            check(MFCreateSample(&sample));
            check(sample->AddBuffer(buf.Get()));
            check(sample->SetSampleTime(start));
            check(sample->SetSampleDuration(audio.written * 10000000 / 48000 - start));
            for (auto& m : out)
                if (m && !m->direct)
                    check(m->sink->WriteSample(m->sound, sample.Get()));
        }
    }
    void close() {
        flush(true);
        if (audio.active) {
            mixBus.stop();
            audio.active = false;
        }
        for (auto& m : out)
            if (m)
                check(m->finish());
    }
};