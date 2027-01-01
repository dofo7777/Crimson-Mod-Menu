#pragma once
#include "preview.h"
#include <map>
#include <future>
#include <functional>
#include <deque>
#include <shellapi.h>

// 组合键由宿主监听，编辑页只读取物理按键，不接管游戏窗口。
// Let the host listen for the shortcut and read physical keys only while editing.
static std::atomic_bool clicked, backRequested;
static std::atomic<unsigned> toggleCount;
static void requestBack() {
    backRequested = true;
    studioWake().notify();
}
static void requestToggle() {
    toggleCount.fetch_add(1);
    studioWake().notify();
}
static bool takeToggle() {
    if (!toggleCount.load())
        return false;
    if (toggleCount.fetch_sub(1) > 1)
        studioWake().notify();
    return true;
}
static std::atomic<float> wheel;
static std::atomic<int> panelStep, rowStep;
static bool keys[256]{};
static fs::path uniqueName(fs::path root) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t n[100];
    swprintf_s(n, L"%04d%02d%02d_%02d%02d%02d_%03d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond,
               t.wMilliseconds);
    return root / n;
}

// [GameCSS] gamecommon.css:119,137 对齐居中逻辑视口。画面按比例居中，轨道收起时归还可用高度。
// [GameCSS] gamecommon.css:119,137 在逻辑视口中居中画面，缩减边距与侧栏宽度以扩大预览区，并在时间轴收起时回收高度。
// [GameCSS] gamecommon.css:119,137 center the image in the logical viewport, trim margins and side rail to enlarge preview, and reclaim hidden timeline height.
struct Layout {
    float w = 1920, h = 1080, side = 490, rail = 74, head = 72, foot = 78;
    Crop canvas{};
    void fit(float aspect, float t, bool tracks) {
        side = std::min(490.f, w * .30f);
        foot = tracks ? 242.f : 78.f;
        const float availW = std::max(160.f, w - rail - side - 24.f);
        const float availH = std::max(120.f, h - head - foot - 24.f);
        float cw = std::min(availW, availH * aspect), ch = cw / aspect;
        canvas = {t * (rail + (w - rail - side - cw) * .5f), t * (head + (h - head - foot - ch) * .5f),
                  mix(w, cw, t), mix(h, ch, t)};
    }
};
enum class Mode { Photo, Video, Motion };
// 录制提示只读取进度，避免在游戏渲染线程复制整个项目和所有关键帧。
// The in-game recording guide reads progress without copying the project and its keyframes on the render thread.
struct RecordingProgress {
    bool recording = false;
    uint64_t takeFrames = 0, takeTargetFrames = 0;
    float takeDuration = 0, elapsed = 0;
};
struct State : RecordingProgress {
    Mode mode = Mode::Photo;
    bool capturing = false;
    bool pad = false;
    float reveal = 0;
    float yawTrim = 0, pitchTrim = 0;
    bool inCharacter() const {
        return mode == Mode::Motion && p.track;
    }
    bool releaseControls() const {
        return mode == Mode::Video;
    }
    bool useTrack() const {
        return mode == Mode::Motion && p.track && p.duration() > 0;
    }
    void setMode(Mode next) {
        if (recording || capturing)
            return;
        mode = next;
        showTracks = mode == Mode::Motion && p.track;
        playing = resumePreview = cinema = false;
    }
    bool wantsHdr() const {
        return hdr || (mode != Mode::Photo && p.hdrMovie && p.forceHdrVideo);
    }
    bool hdrPhoto() const {
        return resolveStill(p.format, hdr) >= Still::UltraJpeg;
    }
    bool outputHdr() const {
        if (mode == Mode::Photo)
            return hdrPhoto();
        if (recording)
            return activeHdr;
        if (p.container)
            return p.container == 2 && wantsHdr();
        return wantsHdr() && p.hdrMovie && caps.encodesHdr(caps.select(p.codec, wantsHdr(), p.hdrMovie));
    }
    void shutterPressed() {
        if (recording) {
            record = true;
            return;
        }
        if (mode != Mode::Photo && p.container == 0 && !caps.select(p.codec, wantsHdr(), p.hdrMovie)) {
            status = "Encoder unavailable";
            return;
        }
        if (capturing || closing)
            return;
        cinema = false;
        if (inCharacter() && !useTrack()) {
            status = "Missing keyframes";
            showTracks = true;
            return;
        }
        capturing = true;
        playing = resumePreview = false;
        yawTrim = pitchTrim = 0;
    }
    Project p;
    bool sharing = false, shareRaw = false, showTracks = false, playing = false, compare = false, closing = false;
    bool snap = false, record = false, apply = false, save = false, restore = false, restart = false;
    int activeCodec = 0, activeBitrate = 0;
    bool activeHdr = false;
    bool hdr = false;
    fs::path takePath;
    EncoderCaps caps;
    float time = 0, fly = 6, anim = 0, dt = .016f;
    bool folder = false;
    bool requestHdr = false, fovReady = false;
    bool cinema = false, previewFocus = false;
    float savedRatio = 0;
    std::array<float, 32> hist{};
    std::string activeProject = "default", newProjectName = "scene_01", customLookName = "My look";
    std::vector<std::string> projectList{"default"};
    std::vector<CustomLook> customLooks;
    int selectedLook = 0, motionTemplate = 0;
    bool switchProject = false, createProject = false, removeProject = false;
    bool duplicateProject = false, exportProject = false, renameProject = false, importProject = false;
    bool saveLookReq = false, deleteLookReq = false;
    void toggleCinema() {
        if (recording)
            return;
        cinema = !cinema;
        if (cinema) {
            savedRatio = p.ratio;
            p.ratio = 2.39f;
        } else {
            p.ratio = savedRatio;
        }
    }
    void setTargetAhead() {
        const float y = p.current.p.yaw * .01745329f, t = p.current.p.pitch * .01745329f;
        p.targetX = p.current.p.x + cosf(t) * sinf(y) * 6.f;
        p.targetY = p.current.p.y + sinf(t) * 6.f;
        p.targetZ = p.current.p.z + cosf(t) * cosf(y) * 6.f;
        p.lookAt = true;
        apply = true;
    }
    void aimAtTarget(Pose& cam) const {
        if (!p.lookAt)
            return;
        const float dx = p.targetX - cam.x, dy = p.targetY - cam.y, dz = p.targetZ - cam.z;
        const float horiz = std::sqrt(dx * dx + dz * dz);
        if (horiz > 1e-4f || std::fabs(dy) > 1e-4f) {
            if (horiz > 1e-4f)
                cam.yaw = std::atan2(dx, dz) * 57.2957795f;
            cam.pitch = std::clamp(std::atan2(dy, std::max(horiz, 1e-4f)) * 57.2957795f, -89.f, 89.f);
        }
    }
    void applyMotionTemplate(int kind) {
        if (recording)
            return;
        p.shots.clear();
        const Shot base = p.current;
        const float y = base.p.yaw * .01745329f, t = base.p.pitch * .01745329f;
        const float fx = cosf(t) * sinf(y), fy = sinf(t), fz = cosf(t) * cosf(y);
        const float rx = cosf(y), rz = -sinf(y);
        auto pushShot = [&](Pose pose, const char* name, float sec = 2.5f) {
            Shot s = base;
            s.p = pose;
            s.seconds = sec;
            s.spline = true;
            s.name = name;
            aimAtTarget(s.p);
            p.shots.push_back(std::move(s));
        };
        if (kind == 0) {
            // 若未提前锁定目标点，则以镜头前方 6 米为环绕中心；若已锁定则保留用户目标并从当前位置起飞。
            // Use 6m ahead as the orbit center if no target is locked; otherwise keep the user target and start from the current camera position.
            if (!p.lookAt)
                setTargetAhead();
            const float dx = p.targetX - base.p.x, dz = p.targetZ - base.p.z;
            const float dist = std::max(1.5f, std::hypot(dx, dz));
            const float startAng = std::atan2(dx, dz);
            for (int i = 0; i <= 4; ++i) {
                const float ang = startAng + i * 1.5707963f;
                Pose pos = base.p;
                pos.x = p.targetX - sinf(ang) * dist;
                pos.z = p.targetZ - cosf(ang) * dist;
                char nm[16];
                sprintf_s(nm, "Orbit %d", i + 1);
                pushShot(pos, nm, 2.f);
            }
        } else {
            const float d = kind == 1 ? 4.f : kind == 2 ? -4.f : 3.5f;
            Pose end = base.p;
            if (kind == 1 || kind == 2) {
                end.x += fx * d;
                end.y += fy * d;
                end.z += fz * d;
            } else if (kind == 3 || kind == 4) {
                const float sgn = kind == 3 ? -1.f : 1.f;
                end.x += rx * d * sgn;
                end.z += rz * d * sgn;
            } else {
                end.y += 3.5f;
            }
            pushShot(base.p, "Start", 3.5f);
            pushShot(end, "End", 3.5f);
        }
        p.track = true;
        showTracks = true;
        selectKey(0);
        status = "Template ready";
    }
    int selectedView = -1;
    int selection = -1, currentLayer = -1;
    bool resumePreview = false;
    Shot& segment() {
        if (selection < 0 && !p.shots.empty())
            return p.shots.front();
        return selection >= 0 && selection < int(p.shots.size()) ? p.shots[selection] : p.current;
    }
    void recall(int index) {
        if (index < 0 || index >= int(p.views.size()))
            return;
        selectedView = index;
        resumePreview = false;
        playing = false;
        selection = -1;
        p.current = p.views[index];
        apply = true;
    }
    void previewTimeline() {
        if (recording || p.duration() <= 0)
            return;
        if (playing) {
            playing = false;
            resumePreview = true;
            return;
        }
        if (!resumePreview || time >= p.duration())
            time = 0;
        resumePreview = false;
        selectedView = -1;
        jump(time);
        playing = true;
        restart = true;
    }
    // 预览和录制共用墙钟时间，游戏暂停时依然可以逐帧更新相机。
    // Drive rehearsal and recording from wall time so the camera clock is independent of game time.
    bool advance(double now, double& origin) {
        if (!playing)
            return false;
        if (restart) {
            origin = now - time / p.speed;
            restart = false;
        }
        const float end = p.duration();
        jump(std::min(end, float(now - origin) * p.speed));
        playing = time < end;
        return !playing;
    }
    void selectKey(int index) {
        if (index < 0 || index >= int(p.shots.size()))
            return;
        playing = false;
        resumePreview = false;
        selection = index;
        selectedView = -1;
        time = 0;
        for (int i = 0; i < index; i++)
            time += p.shots[i].seconds;
        p.current = p.shots[index];
        apply = true;
    }
    void addKey(bool insertAfter = false) {
        if (recording || p.shots.size() >= 4096)
            return;
        Shot shot = p.current;
        if (shot.name.empty())
            shot.name = std::to_string(p.shots.size() + 1);
        int idx = int(p.shots.size());
        if (insertAfter && selection >= 0 && selection < int(p.shots.size())) {
            idx = selection + 1;
            p.shots.insert(p.shots.begin() + idx, shot);
        } else {
            p.shots.push_back(shot);
        }
        p.track = true;
        showTracks = true;
        selectKey(idx);
    }
    void replaceKey() {
        if (recording || selection < 0 || selection >= int(p.shots.size()))
            return;
        auto& key = p.shots[selection];
        auto old = key;
        key = p.current;
        key.seconds = old.seconds;
        key.curve = old.curve;
        key.handles = old.handles;
        key.spline = old.spline;
    }
    void deleteKey() {
        if (recording || selection < 0 || selection >= int(p.shots.size()))
            return;
        p.shots.erase(p.shots.begin() + selection);
        if (p.shots.empty())
            selection = -1;
        else
            selectKey(std::min(selection, int(p.shots.size()) - 1));
        playing = false;
    }
    float sourceAspect = 1, aspect = 1;
    UINT width = 0, height = 0, sourceWidth = 0, sourceHeight = 0, cropWidth = 0, cropHeight = 0;
    std::string status = "Ready";
    Layout layout;
    Layer empty;
    Layer& layer() {
        return currentLayer >= 0 && currentLayer < int(p.layers.size()) ? p.layers[currentLayer] : empty;
    }
    // 独立机位切换和选择关键帧不会改变下次完整预览的起点，只有暂停与拖动保留进度。
    // Only pause and scrub resume from the playhead. Selecting a camera or key starts a fresh run.
    void scrubTo(float t) {
        playing = false;
        resumePreview = true;
        selectedView = -1;
        jump(std::clamp(t, 0.f, p.duration()));
    }
    void syncLens() {
        const auto& a = p.current;
        const float degrees = a.fov > 0       ? a.fov
                              : a.focalMm > 0 ? 2.f * std::atan(12.f / std::max(1.f, a.focalMm)) * 57.2957795f
                                              : 0.f;
        std::lock_guard lock(poseLock);
        lens = {{a.focusDistance, a.focalMm > 0 ? a.focalMm : 45.f, a.aperture, a.bokeh}, degrees, a.nativeDof};
        optics.dof = entered && a.nativeDof;
    }
    void syncCamera() {
        syncLens();
        aimAtTarget(p.current.p);
        if (apply) {
            auto adjusted = p.current.p;
            adjusted.yaw += yawTrim;
            adjusted.pitch = std::clamp(adjusted.pitch + pitchTrim, -89.f, 89.f);
            if (pose(adjusted, true))
                apply = false;
        } else if (!recording || (!yawTrim && !pitchTrim))
            pose(p.current.p, false);
    }
    void jump(float t) {
        time = std::max(0.f, t);
        if (!p.shots.empty()) {
            p.current = p.at(time);
            apply = true;
        }
    }
};
// 宿主回调只读取最近完成的快照。磁盘、编码器和设备调用都留在工作线程。
// Host callbacks read the latest snapshot. Disk, encoder and device work stays on the worker.
struct Channel {
    std::mutex lock;
    State shown;
    std::deque<std::function<void(State&)>> pending;
    void post(std::function<void(State&)> change) {
        std::lock_guard guard(lock);
        pending.emplace_back(std::move(change));
    }
    State read() {
        std::lock_guard guard(lock);
        return shown;
    }
    RecordingProgress progress() {
        std::lock_guard guard(lock);
        return shown;
    }
    void publish(const State& value, bool changed = false) {
        if (gameplay && value.recording && !changed) {
            std::lock_guard guard(lock);
            if (shown.recording && shown.activeCodec == value.activeCodec &&
                shown.activeBitrate == value.activeBitrate && shown.p.codec == value.p.codec &&
                shown.p.mbps == value.p.mbps) {
                static_cast<RecordingProgress&>(shown) = value;
                return;
            }
        }
        State copy = value;
        std::lock_guard guard(lock);
        std::swap(copy, shown);
    }
    bool drain(State& state) {
        decltype(pending) tasks;
        {
            std::lock_guard guard(lock);
            if (pending.empty())
                return false;
            tasks.swap(pending);
        }
        for (auto& task : tasks)
            task(state);
        return true;
    }
};
static Channel channel;
struct Editor : State {
    GPU gpu;
    ColorPass color;
    HistogramSampler histSampler;
    StudioSurface clean, edited, linear, art, originalLinear;
    Shutter exposure;
    LONGLONG nextPreview = 0;
    double lastAnimFrame = 0;
    uint64_t coloredStamp = 0;
    LONGLONG exposureTime = -1;
    Preview preview;
    fs::path root;
    std::map<std::string, Picture> pictures;
    std::unique_ptr<Take> take;
    std::unique_ptr<spoutDX> sender;
    bool ready = false;

    bool priorSpace = false, priorMode = false;
    CrimsonGamepadState controller{};
    double statusUntil = 0, last = 0, start = 0, recordStart = 0;
    int subscribed = -1;
    fs::path project() {
        if (activeProject.empty() || activeProject == "default")
            return root / L"project.json";
        return root / L"projects" / (fs::u8path(activeProject).filename().wstring() + L".json");
    }
    fs::path looksFile() {
        return root / L"looks.json";
    }
    void refreshLists() {
        projectList = listProjects(root / L"projects");
        if (std::find(projectList.begin(), projectList.end(), activeProject) == projectList.end())
            activeProject = "default";
        try {
            customLooks = loadLooks(looksFile());
        } catch (...) {
            customLooks.clear();
        }
    }
    std::future<EncoderCaps> probe;
    std::future<std::unique_ptr<Take>> pendingTake;
    fs::path pendingTakePath;
    float pendingTakeDuration = 0;
    void init() {
        color.init(gpu);
        // 探测使用同一适配器的独立设备，不在首帧等待媒体驱动。
        // Probe a separate device on this adapter without blocking preview on media drivers.
        probe = std::async(std::launch::async, [adapter = gpu.adapterId] {
            check(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
            struct Cleanup {
                ~Cleanup() {
                    CoUninitialize();
                }
            } cleanup;
            GPU device;
            device.init(adapter);
            Movie::detect(device);
            return device.caps;
        });
        ready = true;
    }
    bool collectCaps() {
        if (!probe.valid() || probe.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return false;
        try {
            caps = gpu.caps = probe.get();
        } catch (...) {
            caps = gpu.caps = {};
        }
        if (p.codec && !caps.sdr[p.codec])
            p.codec = 0;
        return true;
    }
    void reset() {
        capturing = false;
        reveal = 0;
        exposureTime = -1;
        nextPreview = 0;
        requestHdr = false;
        fovReady = projectionReady.load();
        previewFocus = cinema = restart = resumePreview = false;
        savedRatio = p.ratio;
        hist.fill(0.f);
        time = anim = 0;
        width = height = 0;
        mode = Mode::Photo;
        panelStep = 0;
        rowStep = 0;
        yawTrim = pitchTrim = 0;
        priorSpace = priorMode = true;
        showTracks = false;
        status = "Ready";
        closing = playing = record = snap = apply = recording = false;
        last = 0;
        for (auto& k : keys)
            k = false;
        backRequested = false;
        clicked = false;
        wheel = 0;
        subscribed = p.source;
        channel.publish(*this);
    }
    void world() {
        auto& s = p.current;
        if (clockReady && p.clock) {
            if (!core::TimeFrozen())
                core::SetTimeFrozen(true);
            core::SetTimeHour(s.hour);
        } else
            core::ResetTimeControl();
        if (!p.weather) {
            core::ResetWeatherControl();
            return;
        }
        core::SetWeatherRainOverride(true, s.rain);
        core::SetWeatherSnowOverride(true, s.snow);
        core::SetWeatherCloudOverride(true, s.cloud);
        core::SetWeatherWindOverride(true, s.wind);
    }
    void layers(StudioSurface& target);
    void flyCamera() {
        if (playing || gameplay || (recording && inCharacter()))
            return;
        auto& a = p.current.p;
        auto axis = [](int16_t value) {
            return std::copysign(std::max(0.f, (std::abs(int(value)) - 8000) / 24768.f), float(value));
        };
        const float scale = keys[VK_SHIFT] ? .5f : 1.f;
        if (recording) {
            a.yaw = std::remainder(a.yaw + axis(controller.right_x) * 100 * dt * scale, 360.f);
            a.pitch = std::clamp(a.pitch + axis(controller.right_y) * 75 * dt * scale, -89.f, 89.f);
            apply = true;
        } else if (!previewFocus)
            return;
        float v = fly * dt * scale;
        float f = v * (keys['W'] - keys['S']), r = v * (keys['D'] - keys['A']);
        if (recording) {
            f += v * axis(controller.left_y);
            r += v * axis(controller.left_x);
            a.y += v * (float(controller.right_trigger) - controller.left_trigger) / 255.f;
        }
        if (f || r || keys['E'] || keys['Q']) {
            if (p.lookAt) {
                // 对准锁定点后推轨，最近保留一个坐标步长。越过目标会让视线逐帧反转。
                // Dolly toward the locked point, leaving one position increment. Overshoot reverses the view every frame.
                aimAtTarget(a);
                if (f > 0) {
                    const float dx = p.targetX - a.x, dy = p.targetY - a.y, dz = p.targetZ - a.z;
                    const float distance = std::hypot(dx, dy, dz);
                    if (distance > .1f) {
                        const float fraction = std::min(f, distance - .1f) / distance;
                        a.x += dx * fraction;
                        a.y += dy * fraction;
                        a.z += dz * fraction;
                    }
                    f = 0;
                }
            }
            moveAlongCamera(a, f, r, v * (keys['E'] - keys['Q']));
            apply = true;
        }
    }

    void frame(bool fresh);
    void stop() {
        bridge.earliest = 0;
        if (pendingTake.valid())
            try {
                pendingTake.get();
            } catch (...) {
            }
        auto saved = std::move(take);
        capturing = false;
        playing = recording = false;
        yawTrim = pitchTrim = 0;
        exposure.reset();
        if (!quitRequested && !closing && (gameplay || characterPage)) {
            if (!returnToStudio())
                quitRequested = true;
        }
        if (entered && !quitRequested && p.pauseEditor)
            simulation.pause();
        else
            simulation.release();
        if (saved) {
            try {
                saved->close();
                status = "Recording saved";
                if (!takePath.empty()) {
                    const auto u8 = takePath.u8string();
                    CrimsonToast toast = CrimsonToastDefaults();
                    toast.style = CRIMSON_TOAST_PANEL;
                    toast.title = "Crimson Studio";
                    toast.subtitle = "Saved";
                    toast.message = reinterpret_cast<const char*>(u8.c_str());
                    toast.duration_ms = 4000;
                    if (CRIMSON_API_HAS(session.Api(), show_toast))
                        session.Api().show_toast(id, &toast);
                }
            } catch (const std::exception& e) {
                status = e.what();
                CrimsonToast toast = CrimsonToastDefaults();
                toast.style = CRIMSON_TOAST_PANEL;
                toast.title = "Crimson Studio";
                toast.subtitle = "Failed";
                toast.message = e.what();
                toast.duration_ms = 4000;
                if (CRIMSON_API_HAS(session.Api(), show_toast))
                    session.Api().show_toast(id, &toast);
            }
            takePath.clear();
        }
    }
    void disconnect() {
        if (sender) {
            sender->ReleaseSender();
            sender->CloseDirectX11();
            sender.reset();
        }
        sharing = false;
    }
};