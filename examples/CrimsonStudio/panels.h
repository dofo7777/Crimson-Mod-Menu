#pragma once
#include "editor.h"
#include "language.h"
#include <string_view>

// [GameHTML] settingsview.html:5,8 引用 Selection 与 KeyGuide。每个按钮、开关和滑块占用独立的宿主设置行。
// [GameHTML] settingsview.html:5,8 includes Selection and KeyGuide. Each action, toggle and slider owns a host row.
static constexpr const char* panels[] = {"Camera", "Environment", "Framing", "Color",  "Layers",        "Motion",
                                         "Output", "Views",       "Effects", "Timing", "Audio & stream"};
static constexpr const char* sheet = "Studio";
static constexpr float ratios[] = {0, 16.f / 9, 2.39f, 21.f / 9, 4.f / 3, 1, 4.f / 5, 9.f / 16, 3.f / 2};
static constexpr int rates[] = {24, 30, 60, 120};
static std::atomic_bool menuLaunch;

// 只在回调有效期内读取宿主值，字符串随队列复制。
// Copy strings into the queue while the host's callback value is valid.
struct Change {
    std::string key, text;
    int number = 0;
    float value = 0;
    bool flag = false;
};
struct Rows {
    std::vector<CrimsonModSettingItem> items;
    std::vector<int> groups;
    int group = -1;
    Change input;
    studio::Locale tr;
    std::deque<std::vector<const char*>> localizedOptions;
    bool add(CrimsonModSettingItem item) {
        // 保持注册键不变，只在当前布局过滤不可用或互斥的项目。
        // Keep registration keys stable and filter unavailable or mutually exclusive controls in this layout.
        item.hidden = group != -1;
        item.title = tr(item.title);
        auto& c = item.constraints;
        c.button_text = tr(c.button_text);
        if (c.option_count && c.options) {
            auto& options = localizedOptions.emplace_back();
            for (UINT i = 0; i < c.option_count; i++)
                options.push_back(tr(c.options[i]));
            c.options = options.data();
        }
        items.push_back(item);
        groups.push_back(group);
        return group != -2 && input.key == item.key && !item.read_only;
    }
    bool action(const char* key, const char* title, const char* button) {
        return add(crimson::Button(key, title, button));
    }
    bool slider(const char* k, const char* label, float& n, float lo, float hi, float step = .01f) {
        if (!add(crimson::Slider(k, label, n, lo, hi, step, "%.2f")))
            return false;
        n = std::clamp(input.value, lo, hi);
        return true;
    }
    void toggleRow(const char* k, const char* label, bool& v) {
        if (add(crimson::Toggle(k, label, v)))
            v = input.flag;
    }
    template <size_t N> bool choice(const char* k, const char* label, int& index, const char* const (&labels)[N]) {
        if (!add(crimson::Dropdown(k, label, index, labels)))
            return false;
        index = std::clamp(input.number, 0, int(N) - 1);
        return true;
    }
    void textRow(const char* key, const char* name, std::string& value) {
        if (add(crimson::Text(key, name, value.c_str(), 256)))
            value = input.text;
    }
    void build(State& s) {
        auto& p = s.p;
        auto& a = p.current;
        auto& g = a.grade;
        action("Open", "Crimson Studio", "Open");
        group = 0;
        if (action("Home", "Camera", "Reset"))
            s.restore = true;
        if (action("CameraKey", "Keyframe", "Add"))
            s.addKey(false);
        // [GameHTML] photomodepanel.html:273,322 #CommonSliderContainer & #CheckBoxContainer 使用与游戏一致的独立开关和滑块。
        // [GameHTML] photomodepanel.html:273,322 #CommonSliderContainer & #CheckBoxContainer use separate switches and sliders like the game.
        group = s.fovReady ? 0 : -2;
        slider("Fov", "Field of view", a.fov, 0, 150, .1f);
        group = s.fovReady || focusReady ? 0 : -2;
        slider("Focal", "Focal mm", a.focalMm, 0, 400, 1);
        group = focusReady || optics.dofReady ? 0 : -2;
        toggleRow("DepthOfField", "Depth of field", a.nativeDof);
        group = focusReady && a.nativeDof ? 0 : -2;
        slider("FocusDistance", "Focus distance", a.focusDistance, .01f, 500, .01f);
        slider("Aperture", "Aperture", a.aperture, .1f, 32, .1f);
        slider("Bokeh", "Bokeh size", a.bokeh, 0, 16, .1f);
        group = simulation.ready ? 0 : -2;
        toggleRow("Freeze", "Pause world", p.pauseEditor);
        group = 0;
        toggleRow("PassClick", "Game clicks", p.gameClicks);
        slider("Fly", "Flight speed", s.fly, .1f, 60, .1f);
        s.apply |= slider("PosX", "Pos X", a.p.x, -200000, 200000, .1f);
        s.apply |= slider("PosY", "Pos Y", a.p.y, -200000, 200000, .1f);
        s.apply |= slider("PosZ", "Pos Z", a.p.z, -200000, 200000, .1f);
        s.apply |= slider("Roll", "Roll", a.p.roll, -180, 180, .1f);
        s.apply |= slider("Pitch", "Pitch", a.p.pitch, -89, 89, .1f);
        s.apply |= slider("Yaw", "Yaw", a.p.yaw, -180, 180, .1f);
        group = 1;
        toggleRow("Clock", "Daylight", p.clock);
        slider("Hour", "Hour", a.hour, 0, 23.99f);
        toggleRow("Weather", "Weather", p.weather);
        slider("Rain", "Rain", a.rain, 0, 1);
        slider("Snow", "Snow", a.snow, 0, 1);
        slider("Cloud", "Clouds", a.cloud, 0, 3);
        slider("Wind", "Wind", a.wind, 0, 3);
        if (action("Sky", "Environment", "Reset"))
            p.weather = p.clock = false;
        group = 2;
        static const char* sources[] = {"Scene", "Game UI", "All UI"};
        static const char* formats[] = {"Source", "16:9", "2.39:1", "21:9", "4:3",
                                        "1:1",    "4:5",  "9:16",   "3:2",  "Free"};
        int ratio = 9;
        for (int i = 0; i < 9; i++)
            if (fabsf(p.ratio - ratios[i]) < .001f)
                ratio = i;
        choice("Source", "Capture", p.source, sources);
        if (choice("Aspect", "Aspect ratio", ratio, formats))
            p.ratio = ratio < 9 ? ratios[ratio] : s.aspect;
        slider("Free", "Custom ratio", p.ratio, .25f, 4);
        slider("Zoom", "Zoom", g.zoom, 1, 8);
        slider("PanX", "Horizontal", g.cx, 0, 1);
        slider("PanY", "Vertical", g.cy, 0, 1);
        static const char* guideNames[] = {"Off", "Rule of thirds", "Golden ratio", "Center cross", "Cinema safe"};
        choice("Guides", "Guides", p.guide, guideNames);
        toggleRow("Histogram", "Histogram", p.histogram);
        toggleRow("Zebra", "Zebra", p.zebra);
        if (action("Center", "Framing", "Reset")) {
            g.cx = g.cy = .5f;
            g.zoom = 1;
            p.ratio = 0;
        }
        group = 3;
        static const char* looks[] = {"Custom",    "Neutral",       "Amber",         "Noir",      "Frost",
                                      "Print",     "Dusk",          "Teal & orange", "Silver",    "Day for night",
                                      "Desert",    "Jade",          "Neon",          "Porcelain", "Autumn",
                                      "Dust",      "Cross process", "Moonlight",     "Mist",      "Sepia",
                                      "Cyanotype", "Sunset",        "Chrome",        "Dream",     "Thriller"};
        if (choice("Look", "Preset", a.look, looks) && a.look)
            applyLook(g, a.look);
        if (!s.customLooks.empty()) {
            std::vector<const char*> lookLabels{"Custom"};
            for (const auto& cl : s.customLooks)
                lookLabels.push_back(cl.name.c_str());
            const char* dummy[1] = {"Custom"};
            auto lp = crimson::Dropdown("CustomLook", "Saved look", s.selectedLook, dummy);
            lp.constraints.options = lookLabels.data();
            lp.constraints.option_count = UINT(lookLabels.size());
            if (add(lp) && input.number >= 0 && input.number < int(lookLabels.size())) {
                s.selectedLook = input.number;
                if (s.selectedLook > 0) {
                    g = s.customLooks[s.selectedLook - 1].grade;
                    a.look = 0;
                }
            }
        }
        textRow("LookName", "Look name", s.customLookName);
        if (action("SaveLook", "Saved look", "Save"))
            s.saveLookReq = true;
        if (!s.customLooks.empty() && action("DeleteLook", "Saved look", "Delete"))
            s.deleteLookReq = true;
        slider("Strength", "Strength", g.strength, 0, 1);
        auto adjust = [&](const char* label, float& v, float lo, float hi) {
            if (slider(label, label, v, lo, hi))
                a.look = 0;
        };
        adjust("Exposure", g.exposure, -4, 4);
        adjust("Contrast", g.contrast, 0, 3);
        adjust("Saturation", g.saturation, 0, 3);
        adjust("Vibrance", g.vibrance, -1, 1);
        adjust("Gamma", g.gamma, .3f, 2.5f);
        adjust("Black level", g.blacks, -.4f, .4f);
        adjust("Hue", g.hue, -180, 180);
        adjust("Temperature", g.warmth, -1, 1);
        adjust("Tint", g.tint, -1, 1);
        adjust("Shadows", g.shadows, -1, 1);
        adjust("Highlights", g.highlights, -1, 1);
        adjust("Split tone", g.split, -1, 1);
        // 胶片与光晕特效并入色彩页，减少频繁切换面板。
        // Merge film and optical effects into the Color tab to avoid constant tab switching.
        adjust("Bleach", g.bleach, 0, 1);
        adjust("Halation", g.halation, 0, 1);
        adjust("Streaks", g.streak, 0, 1);
        adjust("Vignette", g.vignette, 0, 1);
        adjust("Film grain", g.grain, 0, .5f);
        adjust("Sharpness", g.sharp, 0, 2);
        adjust("Fade", g.fade, 0, 1);
        adjust("Bloom", g.bloom, 0, 1);
        adjust("Fringe", g.fringe, 0, 8);
        group = 4;
        bool caption = action("Title", "Subtitle", "Add");
        bool image = action("Image", "Image", "Add");
        if ((caption || image) && p.layers.size() < 128) {
            Layer l;
            l.image = image;
            l.start = s.time;
            l.end = s.time + 5;
            l.value = image ? "image.png" : "";
            s.currentLayer = int(p.layers.size());
            p.layers.push_back(l);
            s.showTracks = true;
        }
        int index = s.currentLayer + 1;
        if (add(crimson::IntSlider("Layer", "Layer", std::max(1, index), 1, std::max(2, int(p.layers.size())),
                                   1)) &&
            !p.layers.empty())
            s.currentLayer = std::clamp(input.number - 1, 0, int(p.layers.size()) - 1);
        auto& l = s.layer();
        textRow("Content", l.image ? "Image" : "Text", l.value);
        slider("Size", "Size", l.size, .01f, 1);
        slider("Opacity", "Opacity", l.opacity, 0, 1);
        slider("X", "Horizontal", l.x, 0, 1);
        slider("Y", "Vertical", l.y, 0, 1);
        slider("Red", "Red", l.color[0], 0, 1);
        slider("Green", "Green", l.color[1], 0, 1);
        slider("Blue", "Blue", l.color[2], 0, 1);
        slider("Begin", "Start time", l.start, 0, std::max(.01f, l.end - .01f));
        slider("End", "End time", l.end, l.start + .01f, std::max(600.f, l.start + 600));
        if (action("Remove", "Layer", "Delete") && &l != &s.empty) {
            p.layers.erase(p.layers.begin() + s.currentLayer);
            s.currentLayer = int(p.layers.size()) - 1;
        }
        group = 7;
        textRow("ViewName", "Camera name", a.name);
        if (action("StoreView", "Views", "Save") && p.views.size() < 1024) {
            unsigned suffix = unsigned(p.views.size()) + 1;
            while (a.name.empty() ||
                   std::any_of(p.views.begin(), p.views.end(), [&](const Shot& v) { return a.name == v.name; }))
                a.name = std::to_string(suffix++);
            s.selectedView = int(p.views.size());
            p.views.push_back(a);
        }
        bool validView = s.selectedView >= 0 && s.selectedView < int(p.views.size());
        if (action("ViewReplace", "Views", "Replace") && validView)
            p.views[s.selectedView] = a;
        if (action("ViewRemove", "Views", "Delete") && validView) {
            p.views.erase(p.views.begin() + s.selectedView);
            s.selectedView = -1;
        }
        if (action("ViewKey", "Keyframe", "Add"))
            s.addKey(false);
        group = 5;
        static const char* controls[] = {"Preset motion", "Manual motion"};
        int method = p.track ? 0 : 1;
        if (choice("Track", "Motion", method, controls)) {
            p.track = method == 0;
            s.showTracks = p.track;
            s.playing = s.resumePreview = false;
        }
        toggleRow("LookAt", "Target lock", p.lookAt);
        if (action("SetTarget", "Target", "Set"))
            s.setTargetAhead();
        static const char* tmplNames[] = {"Orbit 360", "Dolly in",  "Dolly out",
                                          "Arc left",  "Arc right", "Crane up"};
        choice("Template", "Template", s.motionTemplate, tmplNames);
        if (action("ApplyTemplate", "Template", "Apply"))
            s.applyMotionTemplate(s.motionTemplate);
        group = p.track ? 5 : -2;
        static const char* easing[] = {"Ease", "Linear",  "Ease in", "Ease out",
                                       "Sine", "Quintic", "Hold",    "Bézier"};
        bool selected = s.selection >= 0 && s.selection < int(p.shots.size());
        int frame = s.selection + 1;
        if (add(crimson::IntSlider("Key", "Keyframe", std::max(1, frame), 1, std::max(2, int(p.shots.size())),
                                   1)) &&
            !p.shots.empty()) {
            s.selectKey(std::clamp(input.number - 1, 0, int(p.shots.size()) - 1));
        }
        auto& segment = s.segment();
        choice("Curve", "Curve", segment.curve, easing);
        slider("Seconds", "Duration", segment.seconds, .05f, 60, .05f);
        if (s.fovReady && slider("KeyFocal", "Focal mm", segment.focalMm, 0, 400, 1) && selected)
            a.focalMm = segment.focalMm;
        toggleRow("Spline", "Spline", segment.spline);
        if (slider("Speed", "Travel speed", p.speed, .05f, 4, .05f))
            s.restart = s.playing;

        textRow("Name", "Camera name", a.name);
        if (action("Add", "Keyframe", "Add"))
            s.addKey(false);
        if (action("InsertKey", "Keyframe", "Insert") && selected)
            s.addKey(true);
        if (action("DupKey", "Keyframe", "Duplicate") && selected && p.shots.size() < 4096) {
            Shot copy = p.shots[s.selection];
            p.shots.insert(p.shots.begin() + s.selection + 1, std::move(copy));
            s.selectKey(s.selection + 1);
        }
        if (action("Replace", "Camera", "Replace") && selected)
            s.replaceKey();
        if (action("Earlier", "Camera", "Earlier") && selected && s.selection > 0) {
            std::swap(p.shots[s.selection], p.shots[s.selection - 1]);
            s.selectKey(s.selection - 1);
        }
        if (action("Later", "Camera", "Later") && selected && s.selection + 1 < int(p.shots.size())) {
            std::swap(p.shots[s.selection], p.shots[s.selection + 1]);
            s.selectKey(s.selection + 1);
        }
        if (action("Delete", "Camera", "Delete") && selected)
            s.deleteKey();
        if (action("ClearKeys", "Keyframe", "Clear") && !p.shots.empty()) {
            p.shots.clear();
            s.selection = -1;
            s.playing = false;
        }
        // 将帧率、快门、音频与推流合并入输出页，按格式、编码、帧率、音频与项目顺序排列。
        // Merge timing, shutter, audio, and streaming into Output, ordered by format, codec, timing, audio, and project.
        group = 6;
        static const char* outputs[] = {"Edited", "Original"};
        static const char* containers[] = {"MP4", "PNG sequence", "DDS sequence"};
        static const char* photos[] = {"Auto", "PNG", "JPEG", "TIFF", "Ultra HDR JPEG", "AVIF HDR", "JPEG XR"};
        static const char* sizes[] = {"Source", "HD 1080", "UHD 2160", "UHD 4320"};
        static const char* codecs[] = {"Auto", "H.264", "HEVC", "AV1"};
        static const char* fps[] = {"24", "30", "60", "120"};
        int rate = int(std::find(std::begin(rates), std::end(rates), p.rate) - rates);
        static const char* sampling[] = {"Real time", "30", "60", "90", "120"};
        int outSel = p.output == 1 ? 1 : 0;
        if (choice("Files", "Output", outSel, outputs))
            p.output = outSel ? 1 : 2;
        group = s.mode == Mode::Photo ? -2 : 6;
        choice("Container", "Container", p.container, containers);
        group = s.mode == Mode::Photo ? 6 : -2;
        choice("Photo", "Photo", p.format, photos);
        group = 6;
        choice("Pixels", "Edited size", p.resolution, sizes);
        group = optics.hdrReady ? 6 : -2;
        toggleRow("NativeHDR", "HDR", s.requestHdr);
        group = (s.caps.hdr10 || s.caps.directHdr[3]) && s.mode != Mode::Photo ? 6 : -2;
        toggleRow("HDRVideo", "HDR video", p.hdrMovie);
        group = s.mode != Mode::Photo && (s.caps.hdr10 || s.caps.directHdr[3]) ? 6 : -2;
        toggleRow("ForceHDRVideo", "Force HDR video", p.forceHdrVideo);
        group = s.mode == Mode::Photo ? -2 : 6;
        // 展示序号只在当前控件有效，回调先映射回项目的固定编码编号。
        // Picker positions are local to this control. Translate callbacks back to persistent codec IDs.
        const char* labels[4] = {codecs[0]};
        int ids[4]{};
        int count = 1, selectedCodec = 0;
        for (int i = 1; i <= 3; ++i) {
            if (!s.caps.sdr[i])
                continue;
            if (p.codec == i)
                selectedCodec = count;
            labels[count] = codecs[i];
            ids[count++] = i;
        }
        auto picker = crimson::Dropdown("Codec", "Codec", selectedCodec, labels);
        picker.constraints.option_count = count;
        picker.read_only = count == 1;
        if (add(picker) && input.number >= 0 && input.number < count)
            p.codec = ids[input.number];
        if (add(crimson::IntSlider("Mbps", "Bitrate Mbps", p.mbps, 1, 400, 1)))
            p.mbps = std::clamp(input.number, 1, 400);
        group = s.mode != Mode::Photo ? 6 : -2;
        toggleRow("Shutter", "Cinema shutter", p.shutter);
        group = (s.mode != Mode::Photo && p.shutter) ? 6 : -2;
        static const char* filmRates[] = {"30", "60"};
        int filmRate = p.cinema60;
        if (choice("CinemaRate", "Frame rate", filmRate, filmRates))
            p.cinema60 = filmRate != 0;
        group = s.mode != Mode::Photo && simulation.ready && p.shutter && !p.freezeTake ? 6 : -2;
        const char* filmSampling[] = {"Real time", p.cinema60 ? "120" : "60"};
        int lockRate = p.lockShutter;
        if (choice("LockShutter", "Simulation rate", lockRate, filmSampling))
            p.lockShutter = lockRate != 0;
        group = (s.mode != Mode::Photo && simulation.ready && !p.shutter) ? 6 : -2;
        choice("Sampling", "Simulation rate", p.sampling, sampling);
        group = (s.mode != Mode::Photo && simulation.ready) ? 6 : -2;
        toggleRow("FreezeTake", "Pause in video", p.freezeTake);
        group = (s.mode != Mode::Photo && !p.shutter) ? 6 : -2;
        if (choice("Rate", "Frame rate", rate, fps))
            p.rate = rates[rate];
        group = s.mode == Mode::Photo ? -2 : 6;
        slider("Limit", "Time limit", p.limit, 0, 3600, 1);
        group = (s.mode != Mode::Photo && !p.sampleRate()) ? 6 : -2;
        {
            slider("Lapse", "Interval", p.interval, 0, 60, .05f);
            slider("Slow", "Playback speed", p.playback, .125f, 1, .125f);
        }
        group = s.mode != Mode::Photo && (p.sampleRate() || !p.interval) ? 6 : -2;
        toggleRow("Sound", "Game audio", p.audio);
        group = 6;
        toggleRow("Share", "OBS & Spout", s.sharing);
        toggleRow("Raw", "Send original", s.shareRaw);
        {
            std::vector<const char*> projLabels;
            int projIdx = 0;
            for (size_t i = 0; i < s.projectList.size(); ++i) {
                if (s.projectList[i] == s.activeProject)
                    projIdx = int(i);
                projLabels.push_back(s.projectList[i].c_str());
            }
            const char* dummy[1] = {"default"};
            auto pp = crimson::Dropdown("ProjectPick", "Project", projIdx, dummy);
            pp.constraints.options = projLabels.data();
            pp.constraints.option_count = UINT(projLabels.size());
            if (add(pp) && input.number >= 0 && input.number < int(s.projectList.size())) {
                s.activeProject = s.projectList[input.number];
                s.switchProject = true;
            }
        }
        textRow("ProjectName", "Project name", s.newProjectName);
        if (action("NewProject", "Project", "Add"))
            s.createProject = true;
        if (action("DupProject", "Project", "Duplicate"))
            s.duplicateProject = true;
        if (s.activeProject != "default" && action("RenProject", "Project", "Rename"))
            s.renameProject = true;
        if (action("ExpProject", "Project", "Export"))
            s.exportProject = true;
        if (action("ImpProject", "Project", "Import"))
            s.importProject = true;
        if (s.activeProject != "default" && action("DelProject", "Project", "Delete"))
            s.removeProject = true;
        if (action("Folder", "Output folder", "Open"))
            s.folder = true;
    }
};

static void change(Change change) {
    if (change.key == "Open") {
        menuLaunch = true;
        studioWake().notify();
        return;
    }
    channel.post([change = std::move(change)](State& state) {
        Rows rows;
        rows.input = change;
        if (state.recording &&
            (change.key == "Files" || change.key == "Sound" || change.key == "Lapse" || change.key == "Slow" ||
             change.key == "HDRVideo" || change.key == "NativeHDR" || change.key == "Shutter" ||
             change.key == "CinemaRate" || change.key == "LockShutter" || change.key == "Sampling" ||
             change.key == "Rate" || change.key == "FreezeTake" || change.key == "Limit" ||
             change.key == "Speed" || change.key == "Track"))
            return;
        const int source = state.p.source, resolution = state.p.resolution;
        const float ratio = state.p.ratio;
        rows.build(state);
        if (state.recording) {
            state.p.source = source;
            state.p.ratio = ratio;
            state.p.resolution = resolution;
        }
    });
}
static void registerPanels(CrimsonModRegistration& reg) {
    reg.get_tabs = [](const char*, CrimsonModTabList* tabs, void*) {
        static CrimsonModTabDescriptor tab{};
        tab.key = sheet;
        tab.title = "Crimson Studio";
        tabs->tabs = &tab;
        tabs->tab_count = 1;
        return 1;
    };
    reg.get_tab_content = [](const char*, const char* lang, CrimsonModTabContent* out, void*) {
        static thread_local State state;
        static thread_local Rows rows;
        static thread_local CrimsonModSection section{};
        try {
            state = channel.read();
            rows = Rows();
            rows.tr = studio::Locale(lang);
            rows.build(state);
            section.key = sheet;
            section.title = "Crimson Studio";
            section.items = rows.items.data();
            section.item_count = UINT(rows.items.size());
            out->sections = &section;
            out->section_count = 1;
            return 1;
        } catch (...) {
            return 0;
        }
    };
    reg.on_button_clicked = [](const char*, const char* key, void*) {
        if (key)
            change(Change{key});
    };
    reg.on_setting_changed = [](const char*, const char* key, const CrimsonSettingValue* v, void*) {
        if (!key || !v || v->type == CRIMSON_VALUE_NONE)
            return;
        Change c{key};
        if (v->type == CRIMSON_VALUE_STRING && v->str_val)
            c.text = v->str_val;
        if (v->type == CRIMSON_VALUE_BOOL)
            c.flag = v->bool_val != 0;
        if (v->type == CRIMSON_VALUE_FLOAT)
            c.value = v->float_val;
        if (v->type == CRIMSON_VALUE_INT)
            c.number = v->int_val;
        change(std::move(c));
    };
}
