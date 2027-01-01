#include "output.h"
static void report(const char* message) {
    OutputDebugStringA(message);
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::ofstream(fs::path(path).parent_path() / L"CrimsonStudio.log", std::ios::app)
        << GetTickCount64() << " " << message << std::endl;
}
static bool isGameHost() {
    wchar_t path[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!len || len >= MAX_PATH)
        return false;
    const wchar_t* name = path;
    for (const wchar_t* p = path; *p; ++p)
        if (*p == L'\\' || *p == L'/')
            name = p + 1;
    return _wcsicmp(name, L"CrimsonDesert.exe") == 0;
}
static DWORD WINAPI worker(void*) {
    if (!isGameHost())
        return 0;
    try {
        check(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        check(MFStartup(MF_VERSION));
        CrimsonModRegistration reg{};
        reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
        reg.struct_size = sizeof reg;
        if (!studioWake().handle)
            throw std::runtime_error("Studio event unavailable");
        registerPanels(reg);
        reg.mod_id = id;
        reg.fallback_name = "Crimson Studio   [F12]";
        reg.mod_version = "0.1.0";
        while (!session.Register(reg))
            Sleep(500);
        const auto& api = session.Api();
        if (!CRIMSON_API_HAS(api, draw_tab_bar) || !CRIMSON_API_HAS(api, forward_preview_click) ||
            !CRIMSON_API_HAS(api, set_capture_exclusion) || !CRIMSON_API_HAS(api, set_page_texture) ||
            !CRIMSON_API_HAS(api, draw_to_texture_d3d11)) {
            report("Update Crimson Mod Menu for capture and display support");
            session.Unregister();
            return 0;
        }
        // 统一通过宿主热键监听与自定义页面输入事件响应 F12 与 Esc，不再自行轮询按键。
        // Handle F12 and Esc via host hotkey listener and custom-page input events without mod-side key polling.
        const char* bindings[] = {"Keyboard:F12"};
        CrimsonHotkeyListener listener{};
        listener.struct_size = sizeof listener;
        listener.enabled = 1;
        listener.flags = CRIMSON_HOTKEY_OWN_PREVIEW;
        listener.bindings = bindings;
        listener.binding_count = 1;
        listener.on_triggered = [](const CrimsonHotkeyEvent*, void*) { requestToggle(); };
        if (!api.set_hotkey_listener(id, "studio", &listener))
            report("F12 unavailable: update Crimson Mod Menu for preview hotkeys");
        else
            report("F12 listener registered for gameplay and preview");
        auto instance = std::make_unique<Editor>();
        auto& app = *instance;
        wchar_t dir[MAX_PATH];
        GetModuleFileNameW(nullptr, dir, MAX_PATH);
        app.root = fs::path(dir).parent_path() / L"CrimsonStudio";
        fs::create_directories(app.root);
        if (fs::exists(app.project()))
            try {
                app.p = loadProject(app.project());
            } catch (...) {
                report("Invalid saved project");
            }
        app.refreshLists();
        channel.publish(app);
        installGame();
        report(projectionReady ? "Projection setter available" : "Projection setter unavailable");
        report(focusReady ? "Photo depth submission available" : "Photo depth submission unavailable");
        report(optics.dofReady ? "Native depth of field available" : "Native depth of field unavailable");
        report(optics.hdrReady ? "Native HDR control available" : "Native HDR control unavailable");
        report(simulation.ready ? "Simulation clock ready" : "Simulation clock unavailable");
        if (simulation.ready)
            report(simulation.updateHook ? "Step sync: game update return" : "Step sync: clock only");
        if (!simulation.ready) {
            app.p.lockShutter = app.p.freezeTake = false;
            app.p.sampling = 0;
        }
        report(cameraReady ? "Studio ready with free camera" : "Studio ready in capture mode");
        bool active = false, retiring = false, wasRec = false;
        while (GetModuleHandleW(L"CrimsonModMenu.asi") == session.Host()) {
            bool fromMenu = menuLaunch.exchange(false);
            bool requested = takeToggle();
            if (requested || fromMenu) {
                if (active) {
                    if (!requested)
                        continue;
                    report(app.recording ? "F12: stop recording" : "F12: close preview");
                    backRequested = true;
                } else if ((fromMenu || !api.is_input_captured()) && api.is_mod_enabled(id) == 1) {
                    channel.drain(app);
                    app.reset();
                    wasRec = false;
                    active = openStudio(app.p.source, studioCallbacks());
                    report(active ? (fromMenu ? "Menu: opening Studio" : "F12: opening Studio")
                                  : "Cannot open preview");
                    if (active) {
                        if (app.p.pauseEditor)
                            simulation.pause();
                        app.world();
                    }
                }
            }
            if (!active) {
                if (retiring)
                    retiring = !bridge.retire(app.gpu);
                // 空闲超时只检查宿主卸载；按键、菜单和复制完成直接唤醒。
                // The idle timeout checks host lifetime only. Keys, menu requests and copy completions wake directly.
                studioWake().wait(retiring ? 16 : 1000);
                continue;
            }
            try {
                // 返回操作独立于帧流，即使正在切换分辨率或还没收到首帧也能停止录制。
                // Process Back outside the frame stream so a resize or missing first frame cannot trap the user.
                if (backRequested.exchange(false)) {
                    if (app.take) {
                        app.record = false;
                        app.stop();
                        wasRec = false;
                        channel.publish(app);
                    } else {
                        app.closing = true;
                    }
                }
                bool fresh = bridge.receive(app.gpu);
                if (fresh && !app.ready) {
                    app.init();
                }
                if (app.collectCaps()) {
                    std::string message = "GPU MP4";
                    if (app.caps.sdr[1])
                        message += " H.264";
                    if (app.caps.sdr[2])
                        message += " HEVC";
                    if (app.caps.hdr10)
                        message += " Main10";
                    if (app.caps.sdr[3])
                        message += " AV1";
                    report(message == "GPU MP4" ? "No GPU MP4 encoder available" : message.c_str());
                }
                const auto tick = GetTickCount64();
                const bool animTick = (app.closing || app.anim < 1) && (tick - app.lastAnimFrame >= 14);
                if (app.ready && entered && bridge.stamp && (fresh || animTick || app.record)) {
                    if (animTick || fresh)
                        app.lastAnimFrame = double(tick);

                    static uint64_t lastSlowLog = 0;
                    const uint64_t t0 = GetTickCount64();
                    app.frame(fresh);
                    const uint64_t dtMs = GetTickCount64() - t0;
                    if (!app.recording && wasRec)
                        report("Recording ended");
                    if (app.recording && !wasRec) {
                        char msg[160]{};
                        sprintf_s(
                            msg,
                            "rec start %ux%u fps=%d sample=%d shutter=%d codec=%d out=%d hdr=%d interval=%.3f "
                            "world=%.2fx",
                            app.p.output == 1 ? app.sourceWidth : app.width,
                            app.p.output == 1 ? app.sourceHeight : app.height, app.p.outputRate(),
                            app.take->sampling, int(app.p.shutter), app.activeCodec, app.p.output,
                            int(app.activeHdr), app.p.interval,
                            app.take->accelerated ? app.take->interval * app.take->fps : 1.);
                        report(msg);
                        if (app.take->container == 0) {
                            const auto& writer = app.take->out[app.take->outputMode == 1 ? 0 : 1];
                            report(writer && writer->direct ? "MP4: direct GPU encoder" : "MP4: system writer");
                        }
                    }
                    if (app.recording && dtMs > 150 && tick - lastSlowLog > 2000) {
                        lastSlowLog = tick;
                        char msg[128]{};
                        sprintf_s(msg, "rec slow frame %llu ms frames=%llu", static_cast<unsigned long long>(dtMs),
                                  static_cast<unsigned long long>(app.takeFrames));
                        report(msg);
                    }
                    wasRec = app.recording;
                }
                if (!fresh && app.take && app.take->timedOut(clock100() * 1e-7)) {
                    report("Simulation timeout: no new capture");
                    app.stop();
                    channel.publish(app);
                    wasRec = false;
                }
                if (api.is_mod_enabled(id) != 1) {
                    report("quit: mod disabled");
                    quitRequested = true;
                }
            } catch (const std::exception& e) {
                report(e.what());
                if (bridge.failed || app.closing)
                    quitRequested = true;
            }
            if (quitRequested || (app.closing && (app.anim <= 0 || !entered || !app.ready || !bridge.stamp))) {
                report(quitRequested ? "Exit: page dismissed or disabled" : "Exit: close animation finished");
                leave();
                active = false;
                app.disconnect();
                api.draw_to_texture_d3d11(id, nullptr, nullptr, 0);
                try {
                    app.stop();
                    saveProject(app.project(), app.p);
                } catch (const std::exception& e) {
                    report(e.what());
                }
                // 宿主保留仍在飞行的预览纹理，私有工作区可在下一次打开时重建。
                // The host retains in-flight previews. Rebuild the private workspace on the next open.
                app.preview = {};
                app.clean = {};
                app.edited = {};
                app.exposure = {};
                app.linear = {};
                app.art = {};
                app.originalLinear = {};
                app.pictures.clear();
                retiring = true;
                report("Studio closed");
            }
            // 动画在帧流暂时中断时仍可结束。其余超时仅检查模组停用和宿主卸载。
            // Let transitions finish even during a stream interruption. Other timeouts check disable and unload.
            if (active)
                studioWake().wait(app.closing || (entered && bridge.stamp && app.anim < 1) ? 14 : 250);
        }
        optics.clear();
        simulation.release();
        enableCamera(false);
        app.disconnect();
        app.stop();
    } catch (const std::exception& e) {
        optics.clear();
        simulation.release();
        report(e.what());
    }
    return 0;
}
BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        HANDLE handle = CreateThread(nullptr, 0, worker, module, 0, nullptr);
        if (handle)
            CloseHandle(handle);
    }
    return TRUE;
}