#pragma once
#include "preview.h"
#include <iostream>
// 合成帧仅验证硬件交接和编码，测试不采集桌面或系统音频。
// Use a synthetic frame for GPU and encoder checks without capturing the desktop or system audio.
static void testHardware() {
    Ptr<IDXGIFactory6> factory;
    check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    Ptr<IDXGIAdapter1> adapter;
    check(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)));
    Ptr<ID3D12Device> d;
    check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&d)));
    DXGI_ADAPTER_DESC1 info;
    adapter->GetDesc1(&info);
    std::wcout << info.Description << std::endl;
    D3D12_COMMAND_QUEUE_DESC desc{};
    Ptr<ID3D12CommandQueue> queue;
    check(d->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)));
    D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC data{D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                             0,
                             1280,
                             720,
                             1,
                             1,
                             DXGI_FORMAT_B8G8R8A8_UNORM,
                             {1, 0},
                             D3D12_TEXTURE_LAYOUT_UNKNOWN,
                             D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    Ptr<ID3D12Resource> src;
    check(d->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &data, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                     nullptr, IID_PPV_ARGS(&src)));
    Ptr<ID3D12CommandAllocator> alloc;
    Ptr<ID3D12GraphicsCommandList> list;
    check(d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc)));
    check(d->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list)));
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1};
    Ptr<ID3D12DescriptorHeap> rt;
    check(d->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rt)));
    auto handle = rt->GetCPUDescriptorHandleForHeapStart();
    d->CreateRenderTargetView(src.Get(), nullptr, handle);
    float rgb[4] = {1, .25f, 0, 1};
    list->ClearRenderTargetView(handle, rgb, 0, nullptr);
    D3D12_RESOURCE_BARRIER bar{};
    bar.Transition = {src.Get(), 0, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON};
    list->ResourceBarrier(1, &bar);
    check(list->Close());
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    CrimsonGpuFrame f{};
    f.d3d12_device = d.Get();
    f.d3d12_command_queue = queue.Get();
    f.d3d12_resource = src.Get();
    f.width = 1280;
    f.height = 720;
    f.dxgi_format = data.Format;
    f.source = 1;
    f.timestamp_qpc = 10;
    Bridge b;
    GPU g;
    ResetEvent(studioWake().handle);
    Bridge::frame(&f, &b);
    b.receive(g);
    check(WaitForSingleObject(studioWake().handle, 0) == WAIT_OBJECT_0 ? S_OK : E_FAIL);
    f.frame_index = 650;
    b.earliest = 10;
    f.timestamp_qpc = 9;
    Bridge::frame(&f, &b);
    check(!b.counter ? S_OK : E_FAIL);
    f.timestamp_qpc = 10;
    Bridge::frame(&f, &b);
    check(b.counter == 1 ? S_OK : E_FAIL);
    std::cout << "PASS early GPU copy skipped, boundary frame submitted" << std::endl;
    check(WaitForSingleObject(studioWake().handle, 2000) == WAIT_OBJECT_0 ? S_OK : E_FAIL);
    check(b.receive(g) && b.stamp == 10 && b.frameIndex == 650 ? S_OK : E_FAIL);
    StudioSurface s;
    s.resize(g, 1280, 720);
    ColorPass pass;
    pass.init(g);
    pass.run(g, b, s, Grade{});
    photo(g, s.tex, "build/gpu", Still::Dds);
    std::ifstream file("build/gpu.dds", std::ios::binary);
    file.seekg(148);
    unsigned char px[4];
    file.read((char*)px, 4);
    check(px[0] == 0 && abs(px[1] - 64) <= 1 && px[2] == 255 ? S_OK : E_FAIL);
    std::cout << "PASS D3D12 to D3D11 pixel transfer" << std::endl;
    Preview preview;
    preview.send(g, s, b, pass);
    auto& p = preview.pool[0];
    while (g.ctx->GetData(p.ready.Get(), nullptr, 0, 0) == S_FALSE)
        Sleep(1);
    check(p.tex ? S_OK : E_FAIL);
    std::cout << "PASS D3D11 to D3D12 shared preview" << std::endl;
    spoutDX sender;
    check(sender.OpenDirectX11(g.dev.Get()) ? S_OK : E_FAIL);
    sender.SetSenderName("Crimson Studio Test");
    sender.SetSenderFormat(DXGI_FORMAT_B8G8R8A8_UNORM);
    check(sender.SendTexture(s.tex.Get()) ? S_OK : E_FAIL);
    unsigned int w = 0, h = 0;
    HANDLE shared = nullptr;
    DWORD format = 0;
    check(sender.GetSenderInfo(sender.GetSenderName(), w, h, shared, format) && w == 1280 && h == 720 && shared
              ? S_OK
              : E_FAIL);
    sender.ReleaseSender();
    sender.CloseDirectX11();
    std::cout << "PASS Spout shared sender 1280x720" << std::endl;
    Movie::detect(g);
    std::cout << "GPU MP4 H.264=" << g.caps.sdr[1] << " HEVC=" << g.caps.sdr[2] << " AV1=" << g.caps.sdr[3]
              << " HEVC Main10=" << g.caps.hdr10 << std::endl;
    std::cout << "Direct video " << (HardwareMovie::backend(g.vendor) ? HardwareMovie::backend(g.vendor) : "auto")
              << " " << g.caps.direct[1] << g.caps.direct[2] << g.caps.direct[3] << " HDR " << g.caps.directHdr[2]
              << g.caps.directHdr[3] << std::endl;
    // 计时包含颜色转换、编码和封装。实际游戏与双路录制另有 GPU 负载。
    // Time conversion, encoding and muxing. Gameplay and dual recording add separate GPU load.
    if (std::getenv("STUDIO_UHD_TEST") && g.caps.sdr[2]) {
        StudioSurface uhd;
        uhd.resize(g, 3840, 2160);
        Movie sample;
        sample.open(g, L"build/check-uhd.mp4", 3840, 2160, 2, 60, 64, false);
        auto begin = clock100();
        for (int i = 0; i < 120; ++i) {
            float color[]{i / 120.f, .25f, 1 - i / 120.f, 1};
            g.ctx->ClearRenderTargetView(uhd.rtv.Get(), color);
            sample.write(g, uhd, i * 10000000LL / 60, (i + 1) * 10000000LL / 60 - i * 10000000LL / 60);
        }
        // 正常收尾前保存落盘快照，用于回读中断录制的完整分片。
        // Snapshot the on-disk fragments before finalization for interrupted recording readback.
        if (sample.direct) {
            avio_flush(sample.direct->file->pb);
            fs::copy_file("build/check-uhd.mp4", "build/interrupted.mp4", fs::copy_options::overwrite_existing);
        }
        check(sample.finish());
        if (sample.direct) {
            AVFormatContext* snapshot = nullptr;
            HardwareMovie::require(avformat_open_input(&snapshot, "build/interrupted.mp4", nullptr, nullptr));
            auto pkt = av_packet_alloc();
            unsigned recovered = 0;
            while (pkt && av_read_frame(snapshot, pkt) >= 0) {
                ++recovered;
                av_packet_unref(pkt);
            }
            av_packet_free(&pkt);
            avformat_close_input(&snapshot);
            check(recovered >= 60 ? S_OK : E_FAIL);
            std::cout << "PASS interrupted HEVC recording " << recovered << " complete packets" << std::endl;
        }
        std::cout << "PASS 3840x2160 HEVC 60 fps, 120 frames in " << (clock100() - begin) * 1e-7 << " seconds"
                  << std::endl;
    }
    Movie rec;
    rec.open(g, L"build/check.mp4", 1280, 720, 1, 30, 5, false);
    for (int i = 0; i < 30; i++)
        rec.write(g, s, i * 10000000LL / 30, 333333);
    check(rec.finish());
    Ptr<IMFSourceReader> reader;
    check(MFCreateSourceReaderFromURL(L"build/check.mp4", nullptr, &reader));
    int frames = 0;
    for (;;) {
        DWORD flags = 0;
        Ptr<IMFSample> sample;
        check(reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, nullptr, &sample));
        if (sample)
            frames++;
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
            break;
    }
    check(frames == 30 ? S_OK : E_FAIL);
    std::cout << "PASS MP4 30 samples" << std::endl;
    // 实际分段写入并重新打开两个容器，校验输出编码和连续的采样时钟。
    // Write two real segments and reopen both containers to verify codecs and the continuous sample clock.
    {
        Project p;
        p.output = 1;
        p.codec = 1;
        p.mbps = 4;
        p.sampling = 1;
        auto segment = std::make_unique<Take>();
        segment->start(g, p, L"build/before", s, s, false);
        for (int n = 0; n < 14; ++n) {
            segment->push(g, s, s, n + 1);
            ++segment->samples;
        }
        {
            p.codec = 3;
            auto rejected = segment->split(g, p, L"build/before_original.mp4/rejected", s, s, false);
            check(!rejected && segment->matches(p) && segment->out[0]->started ? S_OK : E_FAIL);
            std::cout << "PASS rejected encoder leaves previous take active" << std::endl;
            segment->push(g, s, s, 15);
            ++segment->samples;
        }
        p.mbps = 16;
        check(!segment->matches(p) ? S_OK : E_FAIL);
        if (g.caps.sdr[2])
            p.codec = 2;
        segment = segment->split(g, p, L"build/after", s, s, false);
        check(segment && segment->matches(p) && segment->previousSamples == 15 &&
                      segment->previousDuration == .5 && segment->bitrate == 16
                  ? S_OK
                  : E_FAIL);
        for (int n = 0; n < 15; ++n)
            segment->push(g, s, s, n + 16);
        segment->close();
        for (bool after : {false, true}) {
            Ptr<IMFSourceReader> opened;
            check(MFCreateSourceReaderFromURL(after ? L"build/after_original.mp4" : L"build/before_original.mp4",
                                              nullptr, &opened));
            Ptr<IMFMediaType> type;
            check(opened->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &type));
            GUID subtype;
            check(type->GetGUID(MF_MT_SUBTYPE, &subtype));
            check(subtype == codecs[after ? p.codec : 1] ? S_OK : E_FAIL);
        }
        std::cout << "PASS MP4 segment switch 4 to 16 Mbps" << std::endl;
    }
    // 硬件枚举和容器支持分开验证，不把仅有编码器的环境视为可写入。
    // Probe MP4 support separately from hardware discovery. An encoder alone does not guarantee muxing.
    if (g.caps.sdr[3]) {
        Movie av1;
        av1.open(g, L"build/av1.mp4", s.w, s.h, 3, 30, 12, false);
        for (int n = 0; n < 30; ++n)
            av1.write(g, s, n * 10000000LL / 30, 333333);
        check(av1.finish());
        Ptr<IMFSourceReader> file;
        check(MFCreateSourceReaderFromURL(L"build/av1.mp4", nullptr, &file));
        Ptr<IMFMediaType> native;
        check(file->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &native));
        GUID type;
        check(native->GetGUID(MF_MT_SUBTYPE, &type));
        check(type == MFVideoFormat_AV1 ? S_OK : E_FAIL);
        std::cout << "PASS AV1 MP4" << std::endl;
    } else {
        std::cout << "AV1 unavailable on GPU writer, omitted from picker" << std::endl;
    }
    // 用合成的双声道主混音检查逐帧补偿，跳过两步之间的等待并回读文件。
    // Feed a synthetic stereo master through the stepped timeline, excluding render waits, then read the file.
    for (bool hdr : {false, true}) {
        if (hdr && !g.caps.hdr10)
            continue;
        Take test;
        test.audio.active = true;
        test.shutter = hdr;
        test.sampling = hdr ? 60 : 120;
        test.fps = 30;
        test.period = test.step = 333333;
        test.out[0] = std::make_unique<Movie>();
        StudioSurface source;
        source.resize(g, 1280, 720, hdr ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_B8G8R8A8_UNORM);
        float c[] = {4, .5f, .2f, 1};
        g.ctx->ClearRenderTargetView(source.rtv.Get(), c);
        auto path = hdr ? L"build/cinema.mp4" : L"build/slow.mp4";
        test.out[0]->open(g, path, 1280, 720, hdr ? 2 : 1, 30, 7, true, hdr);
        mixBus.rate = 48000;
        mixBus.samples.assign(192000, {});
        mixBus.head = 0;
        float signal[2048]{};
        for (int n = 0; n < 1024; ++n) {
            signal[n] = .18f * sinf(n * .081f);
            signal[n + 1024] = -.17f * sinf(n * .082f);
        }
        AudioBlock chunk{signal, 2, 0, 1024, 1024};
        for (int n = 0; n < 130; n++)
            mixBus.append(chunk, n * 1024);
        for (int n = 0; n < (hdr ? 60 : 30); ++n) {
            test.queueStep(1000000 + n * 333333LL);
            if (!hdr || n % 2)
                test.push(g, source, source, 1 + n);
            ++test.samples;
        }
        test.close();
        check(test.audio.written == 48000 && test.count == 30 ? S_OK : E_FAIL);
        Ptr<IMFSourceReader> soundReader;
        check(MFCreateSourceReaderFromURL(path, nullptr, &soundReader));
        Ptr<IMFMediaType> pcm;
        check(MFCreateMediaType(&pcm));
        check(pcm->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio));
        check(pcm->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM));
        check(soundReader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, pcm.Get()));
        DWORD bytes = 0;
        bool audible = false;
        for (;;) {
            DWORD flags = 0;
            Ptr<IMFSample> decoded;
            check(soundReader->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, nullptr, &flags, nullptr,
                                          &decoded));
            if (decoded) {
                Ptr<IMFMediaBuffer> block;
                check(decoded->ConvertToContiguousBuffer(&block));
                BYTE* data = nullptr;
                DWORD size = 0;
                check(block->Lock(&data, nullptr, &size));
                audible |= std::any_of(data, data + size, [](BYTE x) { return x != 0; });
                bytes += size;
                block->Unlock();
            }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
                break;
        }
        std::cout << "Decoded stereo samples " << bytes / 4 << std::endl;
        check(audible && bytes >= 46000 * 4 && bytes <= 51500 * 4 ? S_OK : E_FAIL);
        std::cout << (hdr ? "PASS HDR cinema audio" : "PASS 120 to 30 audio") << std::endl;
    }
}