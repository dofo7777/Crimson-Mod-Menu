#pragma once
#include "canvas.h"

// [GameCSS] cdcommon_font.css:5 使用宿主排版和原生阴影。只有作品图层进入编码目标，控件只在页面回调中提交。
// [GameCSS] cdcommon_font.css:5 use host shaping and shadows. Only artwork enters the encoder target. Controls stay in the page callback.
void Editor::layers(StudioSurface& target) {
    Canvas canvas;
    for (auto& l : p.layers) {
        if (time < l.start || time >= l.end || l.value.empty() || l.opacity <= 0)
            continue;
        auto byte = [](float n) { return uint8_t(std::clamp(n, 0.f, 1.f) * 255 + .5f); };
        Ink tint{byte(l.color[0]), byte(l.color[1]), byte(l.color[2]), byte(l.opacity)};
        float x = l.x * edited.w, y = l.y * edited.h, h = l.size * edited.h;
        if (!l.image) {
            canvas.text(l.value, x - edited.w, y - h, 2.f * edited.w, 2 * h, std::clamp(h, 1.f, 256.f), tint, 1);
            continue;
        }
        auto [it, load] = pictures.try_emplace(l.value);
        auto& pic = it->second;
        if (load) {
            try {
                pic.load(gpu, root / fs::u8path(l.value).filename());
            } catch (...) {
                status = "Image unavailable";
                continue;
            }
        }
        if (!pic.width)
            continue;
        float w = h * pic.aspect;
        canvas.box(x - w / 2, y - h / 2, w, h, tint, CRIMSON_DRAW_BGRA);
        auto& cmd = canvas.batch.back();
        cmd.pixels = pic.pixels.data();
        cmd.stride = pic.width * 4;
        cmd.tint = tint;
        cmd.pixel_width = pic.width;
        cmd.pixel_height = pic.height;
        cmd.byte_count = UINT(pic.pixels.size());
    }
    if (!canvas.batch.empty() &&
        !session.Api().draw_to_texture_d3d11(id, target.tex.Get(), canvas.batch.data(), UINT(canvas.batch.size())))
        status = "Artwork rejected";
}

void Editor::frame(bool fresh) {
    const auto& api = session.Api();
    const double now = clock100() * .0000001;
    dt = last ? float(std::clamp(now - last, .001, .1)) : 0;
    last = now;
    auto prior = status;
    const bool gradeDirty = channel.drain(*this);
    optics.hdr = entered && requestHdr;
    const int source = p.source;
    if (subscribed != source) {
        if (subscribe(source))
            subscribed = source;
        else {
            cinema = false;
            if (subscribed >= 0)
                p.source = subscribed;
            status = "Source unavailable";
        }
        return;
    }
    if (save) {
        save = false;
        try {
            saveProject(project(), p);
            status = "Project saved";
        } catch (...) {
            status = "Save failed";
        }
    }
    if (createProject || switchProject || removeProject || duplicateProject || exportProject || renameProject ||
        importProject) {
        const bool mk = createProject, sw = switchProject, rm = removeProject;
        const bool dup = duplicateProject, exp = exportProject, ren = renameProject, imp = importProject;
        createProject = switchProject = removeProject = duplicateProject = exportProject = renameProject =
            importProject = false;
        auto uniqueProjectName = [&](std::string base) {
            if (base.empty())
                base = "scene_01";
            auto exists = [&](const std::string& n) {
                return std::find(projectList.begin(), projectList.end(), n) != projectList.end();
            };
            if (!exists(base))
                return base;
            for (int idx = 2; idx < 1000; ++idx) {
                std::string cand = base + "_" + std::to_string(idx);
                if (!exists(cand))
                    return cand;
            }
            return base;
        };
        try {
            if (mk) {
                saveProject(project(), p);
                fs::create_directories(root / L"projects");
                activeProject = uniqueProjectName(newProjectName);
                p = Project{};
                saveProject(project(), p);
                refreshLists();
                status = "Project saved";
            } else if (dup) {
                saveProject(project(), p);
                fs::create_directories(root / L"projects");
                activeProject = uniqueProjectName(activeProject + "_copy");
                saveProject(project(), p);
                refreshLists();
                status = "Project saved";
            } else if (exp) {
                fs::create_directories(root / L"exports");
                fs::path outFile = root / L"exports" / (fs::path(activeProject).filename().wstring() + L".json");
                saveProject(outFile, p);
                status = "Project saved";
                if (CRIMSON_API_HAS(api, show_toast)) {
                    const auto u8 = outFile.u8string();
                    CrimsonToast toast = CrimsonToastDefaults();
                    toast.style = CRIMSON_TOAST_PANEL;
                    toast.title = "Crimson Studio";
                    toast.subtitle = "Export";
                    toast.message = reinterpret_cast<const char*>(u8.c_str());
                    toast.duration_ms = 4000;
                    api.show_toast(id, &toast);
                }
            } else if (ren && activeProject != "default" && !newProjectName.empty()) {
                const fs::path oldPath = project();
                const std::string target = uniqueProjectName(newProjectName);
                activeProject = target;
                saveProject(project(), p);
                std::error_code ec;
                if (oldPath != project())
                    fs::remove(oldPath, ec);
                refreshLists();
                status = "Project saved";
            } else if (imp) {
                const fs::path expDir = root / L"exports";
                fs::path srcFile = expDir / (fs::path(newProjectName).filename().wstring() + L".json");
                if (!fs::exists(srcFile) && fs::exists(expDir)) {
                    for (const auto& entry : fs::directory_iterator(expDir)) {
                        if (entry.is_regular_file() && entry.path().extension() == L".json") {
                            srcFile = entry.path();
                            break;
                        }
                    }
                }
                if (fs::exists(srcFile)) {
                    saveProject(project(), p);
                    Project loaded = loadProject(srcFile);
                    fs::create_directories(root / L"projects");
                    activeProject = uniqueProjectName(srcFile.stem().string());
                    p = std::move(loaded);
                    saveProject(project(), p);
                    refreshLists();
                    status = "Project loaded";
                } else {
                    status = "Project failed";
                }
            } else if (sw) {
                if (fs::exists(project()))
                    p = loadProject(project());
                status = "Project loaded";
            } else if (rm && activeProject != "default") {
                std::error_code ec;
                fs::remove(project(), ec);
                activeProject = "default";
                if (fs::exists(project()))
                    p = loadProject(project());
                else
                    p = Project{};
                refreshLists();
                status = "Project deleted";
            }
        } catch (...) {
            status = "Project failed";
        }
    }
    if (saveLookReq || deleteLookReq) {
        const bool sv = saveLookReq, dl = deleteLookReq;
        saveLookReq = deleteLookReq = false;
        try {
            if (sv && !customLookName.empty()) {
                auto it = std::find_if(customLooks.begin(), customLooks.end(),
                                       [&](const CustomLook& l) { return l.name == customLookName; });
                if (it != customLooks.end())
                    it->grade = p.current.grade;
                else
                    customLooks.push_back({customLookName, p.current.grade});
                saveLooks(looksFile(), customLooks);
                status = "Look saved";
            } else if (dl && selectedLook > 0 && selectedLook <= int(customLooks.size())) {
                customLooks.erase(customLooks.begin() + selectedLook - 1);
                selectedLook = 0;
                saveLooks(looksFile(), customLooks);
                status = "Look deleted";
            }
        } catch (...) {
            status = "Save failed";
        }
    }
    if (folder) {
        folder = false;
        ShellExecuteW(nullptr, L"open", root.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    if (restore) {
        restore = false;
        p.current.fov = p.current.focalMm = 0;
        p.current.focusDistance = p.current.bokeh = 3;
        p.current.aperture = 8;
        p.current.nativeDof = false;
        p.lookAt = false;
        playing = resumePreview = false;
        apply = false;
        enableCamera(true);
    }
    for (int k : {VK_SHIFT, int('W'), int('S'), int('D'), int('A'), int('E'), int('Q')})
        keys[k] = api.read_key_down(k) != 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    // 首次移动与重置先读取游戏机位，避免把项目中的旧坐标写回新场景。
    // Seed movement from the live pose on entry and reset before applying any keyboard displacement.
    const bool manualPreview = previewFocus && !playing && !recording && !apply;
    if (pid == GetCurrentProcessId() && (!manualPreview || pose(p.current.p, false)))
        flyCamera();
    // [GameCSS] gamecommon.css:137 .ui-scale-center-mid 保持画面中心，入场和退出共用同一条缩放曲线。
    // [GameCSS] gamecommon.css:137 .ui-scale-center-mid keeps a common pivot for the requested reversible transition.
    anim = std::clamp(anim + (closing ? -1 : 1) * dt / .28f, 0.f, 1.f);
    D3D11_TEXTURE2D_DESC d{};
    bridge.raw->GetDesc(&d);
    sourceAspect = float(d.Width) / d.Height;
    const float ratio = p.ratio ? p.ratio : sourceAspect;
    // [GameCSS] gamecommon.css:137 .ui-scale-center-mid 快门过渡以画布中心为原点，不拉伸所选画幅。
    // [GameCSS] gamecommon.css:137 .ui-scale-center-mid expand the selected frame without changing its aspect.
    reveal = std::clamp(reveal + (capturing ? 1 : -1) * dt / .28f, 0.f, 1.f);
    hdr = bridge.hdr != 0;
    const bool hdrOut = wantsHdr();
    const bool photoLinear = hdrPhoto();
    if (capturing && mode != Mode::Photo && !take && !pendingTake.valid() && !closing && reveal < 1) {
        Project settings = p;
        settings.track = useTrack();
        auto base = uniqueName(root);
        pendingTakePath = settings.container != 0 ? base
                          : settings.output == 1  ? fs::path(base.wstring() + L"_original.mp4")
                                                  : fs::path(base.wstring() + L"_edit.mp4");
        pendingTakeDuration = settings.limit > 0 ? settings.limit
                              : settings.track   ? settings.duration() / settings.speed
                                                 : 0;
        const UINT cw = clean.w, ch = clean.h, ew = edited.w, eh = edited.h;
        pendingTake = std::async(std::launch::async, [this, settings, base, cw, ch, ew, eh, hdrOut]() mutable {
            check(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
            struct Cleanup {
                ~Cleanup() {
                    CoUninitialize();
                }
            } com;
            StudioSurface cTmp, eTmp;
            cTmp.w = cw;
            cTmp.h = ch;
            eTmp.w = ew;
            eTmp.h = eh;
            auto t = std::make_unique<Take>();
            t->start(gpu, settings, base, cTmp, eTmp, hdrOut);
            return t;
        });
    }
    if (fresh && capturing && reveal == 1 && !take && !closing &&
        (!pendingTake.valid() || pendingTake.wait_for(std::chrono::seconds(0)) == std::future_status::ready)) {
        if (mode == Mode::Photo)
            snap = true;
        else
            record = true;
    }
    auto even = [](float x) { return UINT(std::clamp(x, 2.f, 8192.f)) & ~1u; };
    UINT eh = even(p.resolution ? float(540 << p.resolution) : std::min(float(d.Height), d.Width / ratio));
    if (eh * ratio > 8192)
        eh = even(8192 / ratio);
    edited.resize(gpu, even(eh * ratio), eh);
    clean.resize(gpu, d.Width & ~1u, d.Height & ~1u);
    sourceWidth = clean.w;
    sourceHeight = clean.h;
    width = edited.w;
    height = edited.h;
    bool stepped = take && take->controlled();
    if (!take) {
        if (p.pauseEditor && entered)
            simulation.pause();
        else
            simulation.release();
    }
    bool accepted = stepped && fresh && take->accept(bridge.stamp, bridge.frameIndex);
    if (stepped && !accepted && take->timedOut(now)) {
        record = false;
        stop();
        stepped = false;
        status = "Simulation timeout";
    }
    if (!stepped && playing) {
        if (advance(now, start) && take && useTrack() && !p.limit)
            record = true;
    } else if (!stepped && take && !useTrack())
        time = float(now - recordStart);
    if (!gameplay)
        syncCamera();
    world();
    // 实时快门只混合当前曝光周期内的中间帧。低帧率下直接出片，不等待第二帧或阻塞模拟。
    // Blend an intermediate frame only within the current exposure. Never stall simulation for a second live sample.
    const bool previewFilm = cinema && p.shutter && !take && !closing && !capturing;
    const bool liveFilm = take && take->shutter && !stepped;
    // 自由游戏录制在拿到当前帧后即可推进下一步，与本帧调色和编码重叠。运镜仍先同步下一机位。
    // Overlap the next gameplay tick with grading and encoding. Tracks must apply their next pose first.
    const bool overlap = accepted && gameplay && !take->frozen && !take->accelerated && !record &&
                         take->matches(p) &&
                         (!take->budget || take->previousSamples + take->samples + 1 < take->budget);
    if (overlap)
        take->request(now);
    const bool pair = accepted && take->shutter;
    const bool first = pair && !(take->samples & 1);
    auto second = pair && !first ? exposure.input.Get() : nullptr;
    if (first)
        exposure.hold(gpu, bridge);
    if (!previewFilm)
        nextPreview = 0;
    if (!previewFilm && !liveFilm)
        exposureTime = -1;
    else if (fresh) {
        const auto timestamp = clock100(bridge.stamp);
        const auto period = liveFilm ? take->period : 10000000 / p.outputRate();
        const bool due = liveFilm ? take->due(timestamp) : timestamp >= nextPreview;
        if (!due) {
            exposure.hold(gpu, bridge);
            exposureTime = timestamp;
            if (previewFilm && !sharing)
                return;
        } else {
            if (exposureTime >= 0 && timestamp > exposureTime && timestamp - exposureTime < period)
                second = exposure.input.Get();
            exposureTime = -1;
            if (previewFilm)
                nextPreview = timestamp + period - (nextPreview ? (timestamp - nextPreview) % period : 0);
        }
    }
    const auto view = crop(p.current.grade, sourceAspect, float(width) / height);
    cropWidth = UINT(std::lround(view.w * d.Width));
    cropHeight = UINT(std::lround(view.h * d.Height));
    bool original = compare && !cinema && !capturing;
    // 录像交还控制后只转换编码器要用的帧。直播独立取帧，快门首帧仍然保留在曝光纹理中。
    // Grade only frames due for encoding during gameplay. Keep streaming independent and retain the first shutter sample.
    const bool encoding = take && fresh && (stepped ? accepted && !first : take->due(clock100(bridge.stamp)));
    const bool needColor = (!gameplay || sharing || encoding || snap) &&
                           (fresh || gradeDirty || coloredStamp != bridge.stamp || !edited.srv);
    if (needColor) {
        coloredStamp = bridge.stamp;
        const bool linearEdit = (hdr && !gameplay) || (photoLinear && snap && p.output != 1) ||
                                (encoding && take->hdr10 && take->outputMode != 1);
        const bool linearOriginal = (original && hdr) || (photoLinear && snap && p.output != 2) ||
                                    (encoding && take->hdr10 && take->outputMode != 2);
        if (!p.layers.empty() && (linearEdit || (hdr && (!gameplay || (sharing && !shareRaw) || p.output != 1)))) {
            art.resize(gpu, width, height);
            const float clear[4]{};
            gpu.ctx->ClearRenderTargetView(art.rtv.Get(), clear);
            layers(art);
        } else
            art = {};
        if (linearEdit) {
            linear.resize(gpu, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT);
            color.run(gpu, bridge, linear, p.current.grade, art.srv.Get(), second);
        } else if (!take)
            linear = {};
        if (linearOriginal) {
            originalLinear.resize(gpu, clean.w, clean.h, DXGI_FORMAT_R16G16B16A16_FLOAT);
            color.run(gpu, bridge, originalLinear, Grade{}, nullptr, second);
        } else if (!take)
            originalLinear = {};
        if ((original && !hdr) || (((encoding && !take->hdr10) || (snap && !photoLinear)) && p.output != 2) ||
            (sharing && shareRaw))
            color.run(gpu, bridge, clean, Grade{}, nullptr, second);
        if ((!hdr && !gameplay) || (((encoding && !take->hdr10) || (snap && !photoLinear)) && p.output != 1) ||
            (sharing && !shareRaw)) {
            color.run(gpu, bridge, edited, p.current.grade, art.srv.Get(), second);
            if (!art.srv && !p.layers.empty())
                layers(edited);
        }
    }
    auto& displayed = hdr ? (original ? originalLinear : linear) : original ? clean : edited;
    if (p.histogram && !gameplay && fresh)
        histSampler.sample(gpu, color, displayed, hist, displayed.format == DXGI_FORMAT_R16G16B16A16_FLOAT);
    aspect = float(displayed.w) / displayed.h;
    layout.fit(aspect, anim * anim * (3 - 2 * anim), showTracks);
    auto area = layout.canvas;
    const float scale = sourceAspect > 1.59f && sourceAspect < 2.40f
                            ? float(d.Height) / 1080
                            : std::min(d.Width / 1920.f, d.Height / 1080.f);
    float sw = scale / d.Width, sh = scale / d.Height;
    float t = anim * anim * (3 - 2 * anim);
    Crop bounds{area.x * sw + (1 - layout.w * sw) * t / 2, area.y * sh + (1 - layout.h * sh) * t / 2,
                area.w * sw + (1 - layout.w * sw) * (1 - t), area.h * sh + (1 - layout.h * sh) * (1 - t)};
    auto full = cinemaBounds(sourceAspect, aspect);
    float zoom = reveal * reveal * (3 - 2 * reveal);
    bounds = {mix(bounds.x, full.x, zoom), mix(bounds.y, full.y, zoom), mix(bounds.w, full.w, zoom),
              mix(bounds.h, full.h, zoom)};
    if (!gameplay)
        preview.send(gpu, displayed, bridge, color, bounds, zoom > 0, p.zebra);
    try {
        if (snap) {
            snap = capturing = false;
            auto base = uniqueName(root);
            auto name = base.wstring();
            fs::path outPath;
            const Still format = resolveStill(p.format, hdr);
            const wchar_t* ext = stillExtension(format);
            if (p.output != 2) {
                photo(gpu, photoLinear ? originalLinear.tex : clean.tex, name + L"_original", format);
                outPath = name + L"_original" + ext;
            }
            if (p.output != 1) {
                photo(gpu, photoLinear ? linear.tex : edited.tex, name + L"_edit", format);
                outPath = name + L"_edit" + ext;
            }
            status = "Photo saved";
            if (!outPath.empty() && CRIMSON_API_HAS(api, show_toast)) {
                const auto u8 = outPath.u8string();
                CrimsonToast toast = CrimsonToastDefaults();
                toast.style = CRIMSON_TOAST_PANEL;
                toast.title = "Crimson Studio";
                toast.subtitle = "Saved";
                toast.message = reinterpret_cast<const char*>(u8.c_str());
                toast.duration_ms = 4000;
                api.show_toast(id, &toast);
            }
        }
        if (!stepped && take && p.limit > 0 && now - recordStart >= p.limit)
            record = true;
        if (record) {
            record = false;
            if (take)
                stop();
            else {
                std::unique_ptr<Take> next;
                if (pendingTake.valid()) {
                    next = pendingTake.get();
                    takePath = std::move(pendingTakePath);
                    takeDuration = pendingTakeDuration;
                } else {
                    next = std::make_unique<Take>();
                    Project settings = p;
                    settings.track = useTrack();
                    auto base = uniqueName(root);
                    next->start(gpu, settings, base, clean, edited, hdrOut);
                    takePath = settings.container != 0 ? base
                               : settings.output == 1  ? fs::path(base.wstring() + L"_original.mp4")
                                                       : fs::path(base.wstring() + L"_edit.mp4");
                    takeDuration = settings.limit > 0 ? settings.limit
                                   : settings.track   ? settings.duration() / settings.speed
                                                      : 0;
                }
                // 普通录像完全释放输入，预设运镜在保留鼠标的页面上放行角色操作。
                // Release all input for video. Preset moves keep the mouse and let the player steer the character.
                if (releaseControls()) {
                    if (!installGuide())
                        throw std::runtime_error("Recording guide unavailable");
                    gameplay = true;
                    if (!api.close_custom_page(id)) {
                        gameplay = false;
                        api.set_draw_layer(id, "record", nullptr);
                        throw std::runtime_error("Cannot release controls");
                    }
                    pageLife.invalidate();
                    enableCamera(false);
                } else if (inCharacter()) {
                    characterPage = true;
                    if (!showPreview(true))
                        throw std::runtime_error("Cannot open camera controls");
                }
                take = std::move(next);
                start = recordStart = clock100() * .0000001;
                time = 0;
                restart = resumePreview = false;
                playing = useTrack();
                if (playing)
                    jump(0);
                if (!gameplay)
                    syncCamera();
                world();
                if (take->controlled())
                    take->request(start);
                else if (take->frozen)
                    simulation.pause();
                else
                    simulation.release();
                fresh = false;
            }
        }
        if (take && fresh && (!stepped || accepted)) {
            if (stepped && take->audio.active)
                take->queueStep(clock100(take->acceptedTick));
            if (!first)
                take->push(gpu, take->hdr10 ? originalLinear : clean, take->hdr10 ? linear : edited, bridge.stamp);
            if (stepped)
                ++take->samples;
            const auto totalSamples = take->previousSamples + take->samples;
            if (stepped && take->budget && totalSamples >= take->budget) {
                stop();
            } else {
                // 先写完本次曝光再切段，已确认的逻辑步不会被丢弃。拖动码率期间只保留最后的值。
                // Commit the whole exposure before switching segments. Coalesce bitrate edits until the drag ends.
                if (!first && !take->matches(p) &&
                    (p.codec != take->selection ||
                     (!api.read_key_down(VK_LBUTTON) && !api.read_key_down(VK_LEFT) &&
                      !api.read_key_down(VK_RIGHT)))) {
                    const auto base = uniqueName(root);
                    if (auto segment = take->split(gpu, p, base, clean, edited, hdrOut)) {
                        take = std::move(segment);
                        takePath = base.wstring() + (take->outputMode == 1 ? L"_original.mp4" : L"_edit.mp4");
                    } else {
                        status = "Encoder unavailable";
                    }
                }
                if (stepped) {
                    time = float(take->sampleTime(totalSamples));
                    if (playing)
                        jump(std::min(p.duration(), time * p.speed));
                    if (!gameplay)
                        syncCamera();
                    world();
                    if (!overlap)
                        take->request(clock100() * 1e-7);
                }
            }
        }
    } catch (const std::exception& e) {
        status = e.what();
        if (CRIMSON_API_HAS(api, show_toast)) {
            CrimsonToast toast = CrimsonToastDefaults();
            toast.style = CRIMSON_TOAST_PANEL;
            toast.title = "Crimson Studio";
            toast.subtitle = "Failed";
            toast.message = e.what();
            toast.duration_ms = 4000;
            api.show_toast(id, &toast);
        }
        bridge.earliest = 0;
        takePath.clear();
        take.reset();
        capturing = false;
        if (!quitRequested && !closing && (gameplay || characterPage)) {
            if (!returnToStudio())
                quitRequested = true;
        }
        if (!quitRequested && p.pauseEditor && entered)
            simulation.pause();
        else
            simulation.release();
        playing = false;
    }
    if (sharing && !sender) {
        sender = std::make_unique<spoutDX>();
        if (!sender->OpenDirectX11(gpu.dev.Get()) || !sender->SetSenderName("Crimson Studio")) {
            disconnect();
            status = "Spout unavailable";
        } else
            sender->SetSenderFormat(DXGI_FORMAT_B8G8R8A8_UNORM);
    }
    if (sharing && fresh && !sender->SendTexture((shareRaw ? clean : edited).tex.Get()))
        status = "Spout frame rejected";
    if (!sharing && sender)
        disconnect();
    bridge.earliest = gameplay && !sharing && take ? take->nextCaptureTick() : 0;
    recording = bool(take);
    if (take) {
        activeCodec = take->codec;
        activeBitrate = take->bitrate;
        activeHdr = take->hdr10;
        takeFrames = take->frameCount();
        takeTargetFrames = take->targetFrames(takeDuration);
    } else {
        takeFrames = 0;
        takeTargetFrames = 0;
        takeDuration = 0;
    }
    elapsed = take ? float(take->previousDuration + take->elapsed * .0000001) : 0;
    if (status != prior)
        statusUntil = now + 2;
    if (now > statusUntil)
        status = "Ready";
    channel.publish(*this, gradeDirty);
}
