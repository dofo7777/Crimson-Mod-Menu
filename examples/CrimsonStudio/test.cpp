#include "hardware.h"
#include "canvas.h"
#include <set>
#include <iostream>
#define VERIFY(e)                                                                                                 \
    if (!(e))                                                                                                     \
    throw std::runtime_error(#e)
static void verifyHdrPhotos(GPU& g, Tex tex) {
    using namespace DirectX::PackedVector;
    photo(g, tex, "build/highlights", resolveStill(0, true));
    Picture sdr;
    sdr.load(g, "build/highlights.jpg");
    VERIFY(sdr.width == 256 && sdr.height == 144 && sdr.pixels[2] > 0);
    std::ifstream file("build/highlights.jpg", std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(file)), {});
    VERIFY(is_uhdr_image(bytes.data(), int(bytes.size())));
    uhdr_compressed_image_t jpg{bytes.data(),        bytes.size(),        bytes.size(),
                                UHDR_CG_UNSPECIFIED, UHDR_CT_UNSPECIFIED, UHDR_CR_UNSPECIFIED};
    std::unique_ptr<uhdr_codec_private_t, decltype(&uhdr_release_decoder)> dec(uhdr_create_decoder(),
                                                                               uhdr_release_decoder);
    VERIFY(dec);
    checkUltraHdr(uhdr_dec_set_image(dec.get(), &jpg));
    checkUltraHdr(uhdr_dec_set_out_color_transfer(dec.get(), UHDR_CT_LINEAR));
    checkUltraHdr(uhdr_dec_set_out_img_format(dec.get(), UHDR_IMG_FMT_64bppRGBAHalfFloat));
    checkUltraHdr(uhdr_dec_probe(dec.get()));
    VERIFY(uhdr_dec_get_gainmap_width(dec.get()) == 128 && uhdr_dec_get_gainmap_metadata(dec.get()));
    checkUltraHdr(uhdr_decode(dec.get()));
    auto* img = uhdr_get_decoded_image(dec.get());
    VERIFY(img && img->w == 256 && img->h == 144);
    // 增益图还原后可能沿用底图的 Display P3 色域，先转回线性 BT.709 再比较红色通道。
    // The decoded image can retain the base image's Display P3 gamut. Compare red in linear BT.709.
    const auto* rgb = static_cast<HALF*>(img->planes[0]);
    const float red = XMConvertHalfToFloat(rgb[0]), green = XMConvertHalfToFloat(rgb[1]);
    VERIFY(img->cg == UHDR_CG_BT_709 || img->cg == UHDR_CG_DISPLAY_P3);
    const float nits = (img->cg == UHDR_CG_DISPLAY_P3 ? 1.22494f * red - .22494f * green : red) * 203.f;
    std::cout << "Ultra HDR JPEG red nits " << nits << std::endl;
    VERIFY(abs(nits - 400.f) < 24.f);
    photo(g, tex, "build/highlights", Still::Jxr);
    Ptr<IWICBitmapDecoder> decoder;
    Ptr<IWICBitmapFrameDecode> frame;
    check(imaging()->CreateDecoderFromFilename(L"build/highlights.jxr", nullptr, GENERIC_READ,
                                               WICDecodeMetadataCacheOnDemand, &decoder));
    check(decoder->GetFrame(0, &frame));
    WICPixelFormatGUID fmt{};
    check(frame->GetPixelFormat(&fmt));
    VERIFY(fmt == GUID_WICPixelFormat64bppRGBAHalf);
    HALF pixel[4]{};
    WICRect rect{0, 0, 1, 1};
    check(frame->CopyPixels(&rect, 8, 8, reinterpret_cast<BYTE*>(pixel)));
    VERIFY(abs(XMConvertHalfToFloat(pixel[0]) - 5.f) < .1f);
    VERIFY(resolveStill(0, false) == Still::Png);
    if (mediaAvailable()) {
        photo(g, tex, "build/highlights", Still::Avif);
        AVFormatContext* input = nullptr;
        HardwareMovie::require(avformat_open_input(&input, "build/highlights.avif", nullptr, nullptr));
        HardwareMovie::require(avformat_find_stream_info(input, nullptr));
        VERIFY(input->nb_streams == 1);
        const auto* v = input->streams[0]->codecpar;
        VERIFY(v->codec_id == AV_CODEC_ID_AV1 && v->width == 256 && v->height == 144 &&
               v->format == AV_PIX_FMT_YUV420P10LE && v->color_trc == AVCOL_TRC_SMPTE2084 &&
               v->color_primaries == AVCOL_PRI_BT2020 && v->color_space == AVCOL_SPC_BT2020_NCL);
        avformat_close_input(&input);
        std::cout << "PASS AVIF HDR BT.2020 PQ 10-bit" << std::endl;
    }
    std::cout << "PASS Ultra HDR JPEG gain map, SDR base and JPEG XR scRGB" << std::endl;
}
int main() try {
    check(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    check(MFStartup(MF_VERSION));
    requestToggle();
    requestToggle();
    VERIFY(WaitForSingleObject(studioWake().handle, 0) == WAIT_OBJECT_0 && takeToggle());
    VERIFY(WaitForSingleObject(studioWake().handle, 0) == WAIT_OBJECT_0 && takeToggle() && !takeToggle());
    requestBack();
    VERIFY(WaitForSingleObject(studioWake().handle, 0) == WAIT_OBJECT_0 && backRequested.exchange(false));
    std::cout << "PASS event-driven hotkeys and queued presses" << std::endl;
    // 验证全部语言下的控件标签、下拉项及稳定标识，并检查宽屏画布边界。
    // Verify translated rows, choices and stable keys across locales and check ultrawide canvas bounds.
    unsigned char native = 0;
    optics.dof = true;
    optics.depth(uintptr_t(&native));
    VERIFY(native == 1);
    optics.clear();
    optics.depth(uintptr_t(&native));
    VERIFY(native == 0);
    native = 1;
    optics.dof = true;
    optics.depth(uintptr_t(&native));
    optics.clear();
    optics.depth(uintptr_t(&native));
    VERIFY(native == 1);
    optics.dofReady = optics.hdrReady = true;
    simulation.ready = true;
    for (auto code : studio::languages) {
        State state;
        Rows rows;
        rows.tr = studio::Locale(code);
        rows.build(state);
        std::set<std::string> ids;
        for (auto& translation : studio::labels)
            VERIFY(translation[rows.tr.index] && *translation[rows.tr.index]);
        for (auto& item : rows.items) {
            VERIFY(ids.emplace(item.key).second && item.title && *item.title);
            if (!rows.tr.index) {
                auto valid = [](std::string_view text) {
                    for (auto& row : studio::labels)
                        if (text == row[0])
                            return true;
                    return text == "Crimson Studio" || text == "MP4" || text == "OBS & Spout" || text == "H.264" ||
                           text == "HEVC" || text == "AV1" || text == "HDR" || text == "PNG" || text == "JPEG" ||
                           text == "TIFF" || text == "Ultra HDR JPEG" || text == "AVIF HDR" || text == "JPEG XR" ||
                           text.starts_with("HD ") || text.starts_with("UHD ") ||
                           (!text.empty() && isdigit((unsigned char)text.front()));
                };
                VERIFY(valid(item.title));
                if (item.constraints.button_text)
                    VERIFY(valid(item.constraints.button_text));
                for (UINT j = 0; j < item.constraints.option_count; j++)
                    VERIFY(valid(item.constraints.options[j]));
            }
        }
    }
    {
        Editor flight;
        flight.previewFocus = true;
        keys['W'] = true;
        flight.dt = .1f;
        flight.fly = 10;
        flight.flyCamera();
        VERIFY(fabsf(flight.p.current.p.z - 1.f) < .0001f);
        keys[VK_SHIFT] = true;
        flight.flyCamera();
        VERIFY(fabsf(flight.p.current.p.z - 1.5f) < .0001f);
        keys['W'] = keys[VK_SHIFT] = false;
        // 在场景与渲染回调间移动，验证分块边界两侧的坐标和提交代次一致。
        // Move between scene and render callbacks and verify signed tile boundaries and revision consistency.
        float xf[12]{};
        xf[6] = 1;
        xf[7] = -999.75f;
        xf[8] = 43.f;
        xf[9] = 999.75f;
        ScenePose frame{};
        frame.capture(xf);
        g_on = true;
        Pose next{};
        VERIFY(pose(next, false));
        moveAlongCamera(next, 1, -1, 2);
        VERIFY(pose(next, true));
        float m[16]{}, pos[3]{-2040, 43, 2120}, local[3]{-40, 43, 120};
        frame.render(m, pos, local);
        VERIFY(pos[0] == -999.75f && pos[1] == 43 && pos[2] == 999.75f && frame.revision != poseRevision);
        frame.capture(xf);
        int16_t tile[2]{};
        memcpy(tile, xf + 10, sizeof tile);
        VERIFY(tile[0] == -1 && tile[1] == 1 && xf[7] == -.75f && xf[8] == 45 && xf[9] == .75f);
        frame.render(m, pos, local);
        VERIFY(local[0] == 999.25f && local[1] == 45 && local[2] == -999.25f && frame.revision == poseRevision);
        next.roll = 90;
        moveAlongCamera(next, 0, 1, 0);
        VERIFY(fabsf(next.y - 46.f) < .001f);
        // 锁定目标比一次移动更近，持续前进不能跨过它后反复转身。
        // Hold forward closer than one movement step and verify the camera never turns back across its target.
        flight.p.lookAt = true;
        flight.p.targetX = -9942.740234375f;
        flight.p.targetY = 616.12890625f;
        flight.p.targetZ = -4721.3818359375f;
        auto& eye = flight.p.current.p;
        eye = {flight.p.targetX, flight.p.targetY, flight.p.targetZ - .25f, 0, 0, 0};
        keys['W'] = true;
        for (int i = 0; i < 120; ++i) {
            flight.flyCamera();
            flight.syncCamera();
            VERIFY(eye.yaw == 0 && eye.z < flight.p.targetZ && fabsf(flight.p.targetZ - eye.z - .1f) < .001f);
        }
        keys['W'] = false;
        keys['S'] = true;
        flight.flyCamera();
        VERIFY(eye.z < flight.p.targetZ - 1.f);
        keys['S'] = false;
        g_on = g_init = false;
        poseRevision = 0;
        Shot a, b;
        a.nativeDof = b.nativeDof = true;
        a.fov = 40;
        b.fov = 90;
        b.focusDistance = 11;
        b.aperture = 4;
        b.bokeh = 7;
        auto midpoint = Json(blend(a, b, .5f)).get<Shot>();
        VERIFY(midpoint.nativeDof && midpoint.fov == 65 && midpoint.focusDistance == 7 && midpoint.aperture == 6 &&
               midpoint.bokeh == 5);
        std::cout << "PASS precision movement and lens keyframes" << std::endl;
    }
    // 电影帧率与控制权独立，视频不能误用预设关键帧。
    // Cinema cadence is independent of input ownership. Video must not play stored camera keys.
    {
        State scene;
        scene.p.shots.resize(2);
        scene.p.shutter = true;
        scene.setMode(Mode::Motion);
        VERIFY(scene.useTrack() && scene.inCharacter() && !scene.releaseControls());
        VERIFY(scene.p.sampleRate() == 60 && scene.p.outputRate() == 30);
        scene.p.cinema60 = true;
        scene.p.track = false;
        VERIFY(!scene.useTrack() && !scene.inCharacter() && !scene.releaseControls());
        VERIFY(scene.p.sampleRate() == 120 && scene.p.outputRate() == 60);
        scene.p.track = true;
        scene.setMode(Mode::Video);
        VERIFY(!scene.useTrack() && !scene.inCharacter() && scene.releaseControls());
        VERIFY(scene.p.sampleRate() == 120 && scene.p.outputRate() == 60);
    }
    // 从宿主回调派发录制中允许的两项变更，采样率在本段中保持锁定。
    // Exercise both live controls through the host callback. Sampling remains locked for the current take.
    {
        CrimsonModRegistration reg{};
        registerPanels(reg);
        State live;
        live.recording = true;
        live.mode = Mode::Video;
        live.caps.sdr[1] = live.caps.sdr[2] = true;
        CrimsonSettingValue value{};
        value.type = CRIMSON_VALUE_INT;
        value.int_val = 2;
        reg.on_setting_changed(id, "Codec", &value, nullptr);
        reg.on_setting_changed(id, "Sampling", &value, nullptr);
        value.int_val = 80;
        reg.on_setting_changed(id, "Mbps", &value, nullptr);
        channel.drain(live);
        VERIFY(live.p.codec == 2 && live.p.mbps == 80 && live.p.sampling == 0);
        live.caps.sdr[1] = false;
        live.caps.sdr[3] = true;
        VERIFY(live.caps.select(0, false, false) == 2);
        value.int_val = 2;
        reg.on_setting_changed(id, "Codec", &value, nullptr);
        channel.drain(live);
        VERIFY(live.p.codec == 3);
        for (int mask = 0; mask < 8; ++mask) {
            State candidate;
            candidate.mode = Mode::Video;
            for (int i = 1; i <= 3; ++i)
                candidate.caps.sdr[i] = (mask & (1 << (i - 1))) != 0;
            int pos = 0;
            for (int i = 1; i <= 3; ++i) {
                if (!candidate.caps.sdr[i])
                    continue;
                value.int_val = ++pos;
                reg.on_setting_changed(id, "Codec", &value, nullptr);
                channel.drain(candidate);
                VERIFY(candidate.p.codec == i);
            }
            Rows rows;
            rows.build(candidate);
            auto item = std::find_if(rows.items.begin(), rows.items.end(),
                                     [](const auto& item) { return std::string_view(item.key) == "Codec"; });
            VERIFY(item != rows.items.end() && item->constraints.option_count == pos + 1 &&
                   item->current_value.int_val == pos);
            VERIFY((candidate.caps.select(0, false, false) != 0) == (mask != 0));
        }
        live.recording = false;
        live.mode = Mode::Photo;
        live.hdr = true;
        VERIFY(live.outputHdr());
        live.p.format = 1;
        VERIFY(!live.outputHdr());
        live.p.format = 4;
        live.hdr = false;
        VERIFY(live.outputHdr());
        live.mode = Mode::Video;
        live.p.forceHdrVideo = true;
        live.p.codec = 3;
        live.caps.directHdr[3] = live.caps.sdr[3] = true;
        VERIFY(live.outputHdr());
        live.recording = true;
        live.activeHdr = false;
        VERIFY(!live.outputHdr());
        live.caps = {};
        live.caps.sdr[1] = true;
        VERIFY(live.caps.select(0, true, true) == 1);
        live.caps.hdr10 = true;
        VERIFY(live.caps.select(0, true, true) == 2 && live.caps.select(1, true, true) == 1);
        std::cout << "PASS all eight codec subsets and HDR selection" << std::endl;
        std::cout << "PASS live codec and bitrate callbacks" << std::endl;
    }
    // 在下一次打开后才派发旧退出事件，验证新页面不会被旧事件关闭。
    // Deliver an old exit after reopening and verify that the new page survives.
    auto firstPage = pageLife.begin();
    pageLife.enter(firstPage);
    pageLife.invalidate();
    auto nextPage = pageLife.begin();
    pageLife.exit(firstPage);
    pageLife.enter(nextPage);
    VERIFY(entered && !quitRequested);
    pageLife.exit(nextPage);
    VERIFY(!entered && quitRequested);
    quitRequested = false;
    std::cout << "PASS deferred preview exit after reopen" << std::endl;
    // 让回调时间跳动超过两个块，验证高频信号与声道顺序逐采样保持不变。
    // Jitter callback times by more than two blocks and check high frequencies and channel order sample by sample.
    {
        mixBus.rate = 48000;
        mixBus.samples.assign(48000, {});
        mixBus.head = 0;
        float data[1024]{};
        for (int i = 0; i < 512; ++i) {
            data[i] = (i % 4 == 1 ? .5f : i % 4 == 3 ? -.5f : 0.f);
            data[512 + i] = -data[i];
        }
        AudioBlock block{data, 2, 0, 512, 512};
        for (int i = 0; i < 24; ++i)
            mixBus.append(block, 4800 + i * 512 + (i % 2 ? 1600 : 0));
        SoundTrack track;
        auto pcm = track.render({1000000, 1000000, 4800});
        VERIFY(pcm.size() == 9600);
        for (int i = 0; i < 4800; ++i) {
            VERIFY(pcm[i * 2] == int16_t(data[i % 512] * 32767));
            VERIFY(pcm[i * 2 + 1] == -pcm[i * 2]);
        }
        SoundTrack slow;
        const auto quarter = slow.render({1100000, 83333, 1600});
        VERIFY(quarter.size() == 3200);
        for (int j = 0; j < 1600; ++j)
            VERIFY(std::abs(quarter[j * 2] - std::sin(j * 3.141592653589793 / 8) * 16383.5) < 32);
        SoundTrack stepped;
        for (int i = 0; i < 6; ++i) {
            auto piece = stepped.render({1000000 + i * 333540LL, 166666, (i + 1) * 800});
            VERIFY(piece.size() == 1600);
            for (int j = 0; j < 800; ++j)
                VERIFY(std::abs(piece[2 * j] - data[j % 512] * 32767) < 3);
        }
        VERIFY(stepped.written == 4800);
        SoundTrack drift;
        for (int i = 0; i < 12; ++i) {
            const int64_t t = 1000000 + i * 176667LL;
            drift.render({t, 166667, (i + 1) * 800});
            VERIFY(std::abs(drift.continuation - (mixBus.sampleAt(t) + 800)) <= 97);
        }
        const auto end = mixBus.head.load() + 512;
        mixBus.waitingFor = end;
        mixBus.append(block, 0);
        VERIFY(WaitForSingleObject(mixBus.tailReady().handle, 0) == WAIT_OBJECT_0);
        mixBus.waitingFor = 0;
        std::cout << "PASS cumulative audio drift and mix completion signal" << std::endl;
        std::cout << "PASS continuous stereo, 12 kHz preservation, jitter and stepped phase alignment"
                  << std::endl;
    }
    // 用模拟时钟分别验证单步、暂停和退出时的原样放行。
    // Exercise single step, pause and pass-through using an isolated clock.
    float delta = .038f;
    float* timer = &delta;
    simulation.arm(120);
    VERIFY(StudioStep(&timer) && delta == 1.f / 120);
    auto mark = simulation.consumed.load();
    VERIFY(mark && StudioStep(&timer) && delta == 0);
    simulation.release();
    delta = .034f;
    VERIFY(!StudioStep(&timer) && delta == .034f);
    Take take;
    Project options;
    options.sampling = 4;
    options.limit = 2;
    take.configure(options);
    VERIFY(take.budget == 240 && take.fps == 30 && !take.accept(mark, 8) && take.accept(mark + 1, 8));
    VERIFY(!take.accept(mark + 2, 9));
    // 在游戏更新返回前后检查同一时钟步，拒绝旧帧、重复帧以及尚未应用的机位。
    // Check both sides of one update return. Reject stale captures, repeated frames and pending poses.
    simulation.updateHook = true;
    simulation.arm(60);
    originalUpdate = [](void* ctx) -> uintptr_t {
        if (!StudioStep(ctx) || simulation.completed.load())
            return 0;
        return 42;
    };
    VERIFY(updateGame(&timer) == 42);
    const auto done = simulation.completed.load();
    VERIFY(done >= simulation.consumed.load() && done);
    VERIFY(!take.accept(done, 9) && !take.accept(done + 1, 8));
    take.requestedPose = 1;
    VERIFY(!take.accept(done + 2, 9));
    acknowledgePose(1);
    VERIFY(!take.accept(appliedAt, 9) && take.accept(appliedAt + 1, 9));
    VERIFY(!take.accept(appliedAt + 2, 10));
    simulation.release();
    simulation.updateHook = false;
    std::cout << "PASS update completion, renderer pose and unique frame per step" << std::endl;
    options.shutter = true;
    take.configure(options);
    VERIFY(!take.controlled() && take.shutter && !take.lapse && take.fps == 30);
    options.lockShutter = true;
    take.configure(options);
    VERIFY(take.budget == 120 && take.fps == 30 && take.targetFrames(2) == 60);
    {
        Take real;
        real.previousFrames = 12;
        real.count = 3;
        VERIFY(real.frameCount() == 15 && real.due(0));
        real.origin = 100;
        real.next = 333333;
        VERIFY(!real.due(333432) && real.due(333433));
        auto deadline = real.nextCaptureTick();
        VERIFY(deadline > 1 && !real.due(clock100(deadline - 1)) && real.due(clock100(deadline)));
        real.sampling = 60;
        VERIFY(!real.nextCaptureTick());
        State view;
        view.recording = true;
        view.takeFrames = 123;
        gameplay = true;
        channel.publish(view);
        VERIFY(channel.progress().recording && channel.progress().takeFrames == 123);
        gameplay = false;
        channel.publish(State{});
        VERIFY(!channel.progress().recording);
    }
    // 每秒取一帧，时限两秒，只应输出两帧。确认长间隔被拆分且录制结束后解除时钟控制。
    // One frame per simulated second yields two frames in two seconds. Check substeps and release.
    options.shutter = false;
    options.sampling = 0;
    options.interval = 1;
    take.configure(options);
    VERIFY(take.accelerated && take.budget == 2 && take.sampleTime(2) == 2);
    take.request(0);
    float total = 0;
    for (int i = 0; i < 10; ++i) {
        delta = 1.f / 30;
        VERIFY(StudioStep(&timer) && delta <= .10001f);
        total += delta;
        if (i < 9)
            VERIFY(!simulation.consumed);
    }
    VERIFY(simulation.consumed && std::abs(total - 1) < .00001f);
    VERIFY(StudioStep(&timer) && delta == 0);
    simulation.release();
    options.freezeTake = true;
    take.configure(options);
    VERIFY(!take.accelerated);
    options.freezeTake = false;
    options.sampling = 3;
    take.configure(options);
    VERIFY(!take.accelerated && !take.lapse);
    std::cout << "PASS accelerated lapse, bounded steps and freeze override" << std::endl;
    VERIFY(cinemaBounds(16.f / 9, 2.39f).y > 0);
    std::cout << "PASS single-step simulation, pause, release and shutter timing" << std::endl;
    Layout l;
    l.w = 2520;
    l.fit(21.f / 9, 0, false);
    VERIFY(l.canvas.w == 2520 && l.canvas.h == 1080);
    l.fit(21.f / 9, 1, true);
    VERIFY(l.canvas.x >= l.rail && l.canvas.y >= l.head && l.canvas.x + l.canvas.w <= l.w - l.side);
    std::cout << "PASS localized controls and canvas layout" << std::endl;
    Project p;
    Shot a, b;
    a.p.yaw = 179;
    b.p.yaw = -179;
    a.hour = 23;
    b.hour = 1;
    a.seconds = 4;
    p.shots = {a, b};
    // 验证独立机位、各曲线端点、相机预览和存档往返。
    // Check independent views, easing endpoints, camera rehearsal and project round trips.
    State rehearsal;
    rehearsal.p = p;
    rehearsal.p.current.p.x = 75;
    Rows save;
    save.input.key = "StoreView";
    save.build(rehearsal);
    VERIFY(rehearsal.p.views.size() == 1 && rehearsal.p.shots.size() == 2 && !rehearsal.showTracks);
    rehearsal.p.current.p.x = 0;
    rehearsal.recall(0);
    VERIFY(rehearsal.p.current.p.x == 75 && rehearsal.apply && !rehearsal.showTracks);
    rehearsal.previewTimeline();
    VERIFY(rehearsal.playing && !rehearsal.record && !rehearsal.recording && rehearsal.p.current.p.x == 0);
    double origin = 0;
    VERIFY(!rehearsal.advance(10, origin) && origin == 10);
    VERIFY(!rehearsal.advance(12, origin) && rehearsal.p.current.p.yaw == 180);

    rehearsal.previewTimeline();
    VERIFY(!rehearsal.playing && rehearsal.time == 2);
    rehearsal.previewTimeline();
    VERIFY(!rehearsal.advance(20, origin) && origin == 18);
    VERIFY(rehearsal.advance(22, origin) && !rehearsal.playing && rehearsal.time == 4);
    VERIFY(rehearsal.apply && rehearsal.p.current.p.yaw == -179 && !rehearsal.record);
    rehearsal.previewTimeline();
    VERIFY(rehearsal.time == 0 && rehearsal.playing);
    rehearsal.recall(0);
    VERIFY(!rehearsal.playing && rehearsal.p.current.p.x == 75);
    // 让本地姿态缓冲代替游戏相机，验证预览走完全程且不自动启动录制。
    // Exercise the hook pose buffer locally across the full rehearsal without starting a recording.
    g_on = g_init = true;
    rehearsal.p.layers.push_back(Layer{});
    rehearsal.selectKey(1);
    rehearsal.previewTimeline();
    VERIFY(!rehearsal.advance(30, origin) && rehearsal.time == 0);
    rehearsal.syncCamera();
    VERIFY(g_yaw == 179 && !rehearsal.apply);
    VERIFY(!rehearsal.advance(32, origin));
    rehearsal.syncCamera();
    VERIFY(g_yaw == 180);
    VERIFY(rehearsal.advance(35, origin));
    rehearsal.syncCamera();
    VERIFY(g_yaw == -179 && !rehearsal.playing && !rehearsal.recording);
    rehearsal.scrubTo(1);
    rehearsal.previewTimeline();
    VERIFY(!rehearsal.advance(50, origin) && rehearsal.time == 1);
    rehearsal.recall(0);
    rehearsal.syncCamera();
    VERIFY(g_pos[0] == 75 && !rehearsal.playing);
    g_on = g_init = false;
    rehearsal.p.views.clear();
    VERIFY(rehearsal.p.shots.size() == 2);
    for (int i = 0; i <= 7; i++) {
        Shot shot;
        shot.curve = i;
        VERIFY(tween(shot, 0) == 0 && tween(shot, 1) == 1);
        for (int j = 1; j <= 50; j++)
            VERIFY(tween(shot, j / 50.f) >= tween(shot, (j - 1) / 50.f));
    }
    p.views = {a, b};
    p.views[1].curve = 7;
    p.views[1].spline = true;
    auto curve = p;
    curve.shots.push_back(a);
    curve.shots[0].spline = true;
    curve.shots[1].p.x = 4;
    VERIFY(curve.at(0).p.x == 0 && curve.at(4).p.x == 4 && curve.at(2).p.x > 2);
    std::cout << "PASS views, preview, spline and eight easing curves" << std::endl;
    saveProject("build/check.json", p);
    auto read = loadProject("build/check.json");
    VERIFY(read.views.size() == 2 && read.views[1].curve == 7 && read.views[1].spline);
    VERIFY(read.at(2).p.yaw == 180 && read.at(2).hour == 0 && read.length() == 4);
    VERIFY(crop(a.grade, 2, 1).w == .5f);
    Ptr<IDXGIFactory4> factory;
    check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    Ptr<IDXGIAdapter> adapter;
    check(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
    GPU g;
    check(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                            &g.dev, nullptr, &g.ctx));
    ColorPass color;
    color.init(g);
    StudioSurface out;
    out.resize(g, 256, 144);
    bridge.raw = g.make(256, 144);
    bridge.input = g.view(bridge.raw);
    float green[] = {0, 1, 0, 1};
    g.ctx->ClearRenderTargetView(g.target(bridge.raw).Get(), green);
    color.run(g, bridge, out, Grade{});
    photo(g, out.tex, "build/check", Still::Png);
    photo(g, out.tex, "build/check", Still::Dds);
    Picture pic;
    pic.load(g, "build/check.png");
    VERIFY(pic.aspect > 1.77f);
    std::ifstream file("build/check.dds", std::ios::binary);
    file.seekg(148);
    char pixel[4];
    file.read(pixel, 4);
    VERIFY(pixel[0] == 0 && (unsigned char)pixel[1] == 255 && pixel[2] == 0);
    std::cout << "PASS path, crop, WARP color pass, PNG and DDS" << std::endl;
    // 红绿各曝光一次，线性光平均编码到八位后应接近 186，而非 128。
    // Averaging green and red in linear light should encode near 186 instead of 128.
    Shutter exposure;
    exposure.hold(g, bridge);
    float red[] = {1, 0, 0, 1};
    g.ctx->ClearRenderTargetView(g.target(bridge.raw).Get(), red);
    color.run(g, bridge, out, Grade{}, nullptr, exposure.input.Get());
    photo(g, out.tex, "build/blend", Still::Png);
    pic.load(g, "build/blend.png");
    VERIFY(abs(int(pic.pixels[1]) - 186) <= 1 && abs(int(pic.pixels[2]) - 186) <= 1);
    for (int i = 1; i <= 24; ++i) {
        Grade grade;
        applyLook(grade, i);
        color.run(g, bridge, out, grade);
    }
    bridge.hdr = 1;
    bridge.white = 200;
    bridge.raw = g.make(256, 144, DXGI_FORMAT_R16G16B16A16_FLOAT);
    bridge.input = g.view(bridge.raw);
    float high[] = {5, 2, 1, 1};
    g.ctx->ClearRenderTargetView(g.target(bridge.raw).Get(), high);
    out.resize(g, 256, 144, DXGI_FORMAT_R16G16B16A16_FLOAT);
    color.run(g, bridge, out, Grade{});
    verifyHdrPhotos(g, out.tex);
    photo(g, out.tex, "build/hdr", Still::Dds);
    std::ifstream linear("build/hdr.dds", std::ios::binary);
    linear.seekg(148);
    unsigned short half[4]{};
    linear.read(reinterpret_cast<char*>(half), sizeof half);
    VERIFY(abs(int(half[0]) - 0x4500) <= 2 && abs(int(half[1]) - 0x4000) <= 2);
    std::cout << "PASS GPU linear shutter, 24 grades and HDR highlights" << std::endl;
    if (std::getenv("STUDIO_GPU_TEST"))
        testHardware();
    // 映射本地文件仅校验签名、调用目标和环境布局，不运行游戏代码。
    // Map the local file only to check signatures, call targets and environment layouts without executing game code.
    if (auto path = _wgetenv(L"STUDIO_GAME_EXE")) {
        HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        VERIFY(file != INVALID_HANDLE_VALUE);
        HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY | SEC_IMAGE_NO_EXECUTE, 0, 0, nullptr);
        CloseHandle(file);
        VERIFY(mapping);
        auto image = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
        CloseHandle(mapping);
        VERIFY(image);
        g_base = reinterpret_cast<uintptr_t>(image);
        std::cout << "Offline resolver only. No hooks installed." << std::endl;
        VERIFY(mixBus.resolve(reinterpret_cast<HMODULE>(image)));
        std::cout << "PASS Wwise capture exports" << std::endl;
        bool camera = Resolve(false);
        VERIFY(camera);
        VERIFY(projectionSetter());
        VERIFY(photoCall.resolve());
        VERIFY(photoCall.data == photoCall.flag + 4);
        float matrix[16]{};
        matrix[0] = .75f;
        matrix[5] = 1.5f;
        matrix[11] = 1;
        matrix[14] = .25f;
        float radians = 0;
        VERIFY(projectLens(matrix, 90, radians) && fabsf(matrix[0] - .5f) < .0001f &&
               fabsf(matrix[5] - 1) < .0001f && matrix[14] == .25f);
        std::cout << "PASS game projection setter and native photo depth call" << std::endl;
        auto step = findStep();
        auto gameUpdate = findUpdate(step);
        VERIFY(step && gameUpdate);
        std::cout << "PASS clock and game update caller at RVA " << std::hex << uintptr_t(gameUpdate) - g_base
                  << std::dec << std::endl;
        auto update = resolveOptions();
        printf("Options entry %p DOF %d HDR %d fields %x %x %x %x %x %x %x %x %x %x %x %x\n", (void*)update,
               int(optics.dofReady.load()), int(optics.hdrReady.load()), optics.root, optics.renderer,
               optics.settings, optics.dofOffset, optics.config, optics.group, optics.option, optics.adjustment,
               optics.device, optics.video, optics.screen, optics.hdrOffset);
        printf("Step %p clock %x delta %x\n", step, simulation.objectOffset, simulation.deltaOffset);
        core::EnvironmentInstall();
        int matches = 0;
        FindPattern("48 8B C4 4C 89 48 ?? 48 89 50 ?? 55 41 56", &matches);
        printf("Offline camera=%d daylight=%d weather=%d pump=%d\n", camera, core::TimeControlAvailable(),
               core::WeatherControlAvailable(), matches);
        UnmapViewOfFile(image);
        g_base = 0;
        VERIFY(camera && step && update && optics.hdrReady && optics.dofReady && matches == 1 &&
               core::TimeControlAvailable() && core::WeatherControlAvailable());
    }
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << std::endl;
    return 1;
}