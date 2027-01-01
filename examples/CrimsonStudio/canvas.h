#pragma once
#include "panels.h"

using Ink = CrimsonColorRGBA;

// [GameCSS] cdcommon_font.css:5 .font-title-main 使用游戏字体和 #181818 投影。文本引用存活到整批提交结束。
// [GameCSS] cdcommon_font.css:5 .font-title-main uses the game font and #181818 shadow. Keep text alive through submission.
struct Canvas {
    std::vector<CrimsonDrawCommand> batch;
    std::deque<std::string> labels;
    std::deque<CrimsonDrawTextParams> styles;
    std::deque<Ink> colors;
    void box(float x, float y, float w, float h, Ink color, CrimsonDrawKind kind = CRIMSON_DRAW_FILL_RECT,
             float pen = 1) {
        if (w <= 0 || h <= 0)
            return;
        auto& c = batch.emplace_back();
        c.kind = kind;
        c.left = x;
        c.top = y;
        c.right = x + w;
        c.bottom = y + h;
        c.stroke_width = pen;
        c.color = color;
    }
    void line(float x, float y, float a, float b, Ink color, float pen = 1) {
        auto& c = batch.emplace_back();
        c.kind = CRIMSON_DRAW_LINE;
        c.left = x;
        c.top = y;
        c.right = a;
        c.bottom = b;
        c.color = color;
        c.stroke_width = pen;
    }
    void text(std::string label, float x, float y, float w, float h, float size, Ink color, int align = 0) {
        if (label.empty() || w <= 0 || h <= 0)
            return;
        auto& style = styles.emplace_back();
        style.struct_size = sizeof style;
        style.font_size = size;
        style.color = &colors.emplace_back(color);
        style.shadowed = 1;
        style.no_wrap = 1;
        style.text_alignment = align;
        style.paragraph_alignment = 1;
        box(x, y, w, h, color, CRIMSON_DRAW_TEXT_UTF8);
        batch.back().text_style = &style;
        batch.back().utf8 = labels.emplace_back(std::move(label)).c_str();
    }
    // [GameCSS] templatecommon.css:357 .interaction-keyguide-group-icon 采用 27px 轮廓，焦点色取宿主主题。
    // [GameCSS] templatecommon.css:357 .interaction-keyguide-group-icon uses a 27px silhouette and host focus colors.
    void icon(int i, float x, float y, Ink ink) {
        auto stroke = [&](float a, float b, float c, float d) { line(x + a, y + b, x + c, y + d, ink, 1.8f); };
        auto ring = [&](float a, float b, float r) {
            box(x + a - r, y + b - r, 2 * r, 2 * r, ink, CRIMSON_DRAW_ELLIPSE, 1.8f);
        };
        switch (i) {
        case 0:
            box(x - 12, y - 8, 24, 17, ink, CRIMSON_DRAW_RECT, 1.8f);
            ring(0, 0, 5);
            stroke(-6, -11, 2, -11);
            break;
        case 1:
            ring(0, 0, 6);
            for (int k = 0; k < 8; k++) {
                float t = .7854f * k;
                stroke(9 * cosf(t), 9 * sinf(t), 13 * cosf(t), 13 * sinf(t));
            }
            break;
        case 2:
            stroke(-12, -7, 7, -7);
            stroke(7, -7, 7, 12);
            stroke(-7, -12, -7, 7);
            stroke(-7, 7, 12, 7);
            break;
        case 3:
            ring(-5, 4, 7);
            ring(5, 4, 7);
            ring(0, -5, 7);
            break;
        case 4:
            for (float k : {-6.f, 0.f, 6.f}) {
                stroke(-12, k, 0, k + 6);
                stroke(0, k + 6, 12, k);
            }
            stroke(-12, -6, 0, -12);
            stroke(0, -12, 12, -6);
            break;
        case 5:
            stroke(-9, 8, 9, -8);
            ring(-9, 8, 3);
            ring(9, -8, 3);
            ring(0, 0, 4);
            break;
        case 8:
            ring(0, 0, 11);
            for (int j = -2; j <= 2; ++j)
                stroke(4.f * j, -3.f - abs(j) * 2, 4.f * j, 3.f + abs(j) * 2);
            break;
        case 9:
            ring(0, 1, 10);
            stroke(-3, -12, 3, -12);
            stroke(0, 1, 5, -4);
            break;
        case 10:
            for (int j = -2; j <= 2; ++j) {
                float height[] = {7, 12, 4};
                float a = height[abs(j)];
                stroke(j * 5.f, -a, j * 5.f, a);
            }
            break;
        case 7:
            stroke(-9, -11, 9, -11);
            stroke(-9, -11, -9, 12);
            stroke(9, -11, 9, 12);
            stroke(-9, 12, 0, 5);
            stroke(0, 5, 9, 12);
            ring(0, -3, 3);
            break;
        case 6:
            stroke(-10, 5, -10, 11);
            stroke(-10, 11, 10, 11);
            stroke(10, 11, 10, 5);
            stroke(0, 4, 0, -11);
            stroke(-6, -5, 0, -11);
            stroke(6, -5, 0, -11);
            break;
        }
    }
    bool submit() {
        if (batch.empty())
            return true;
        bool ok = session.Api().submit_draw_commands(batch.data(), UINT(batch.size())) != 0;
        batch.clear();
        return ok;
    }
};

// [GameHTML] keyguide.thtml:52,56-57 与 [GameCSS] gauge.css:10 在录制画面外绘制紧凑状态条与导出进度。
// [GameHTML] keyguide.thtml:52,56-57 & [GameCSS] gauge.css:10 draw a compact status pill with export progress outside the capture.
static void recordingGuide(const RecordingProgress& s, float scale) {
    CrimsonThemePalette theme{sizeof theme};
    auto& api = session.Api();
    if (!api.get_theme_palette(&theme))
        return;
    char lang[32]{};
    api.copy_active_language(lang, sizeof lang);
    studio::Locale tr(lang);
    Canvas c;
    const float w = 408 * scale, h = 54 * scale;
    const float x = 24 * scale, y = 24 * scale;
    c.box(x, y, w, h, theme.panel_bg);
    c.box(x, y, 3 * scale, h, theme.status_error);
    c.box(x + 16 * scale, y + 22 * scale, 9 * scale, 9 * scale, theme.status_error, CRIMSON_DRAW_FILL_ELLIPSE);
    const int sec = int(s.elapsed);
    char info[96]{};
    if (s.takeTargetFrames > 0) {
        const float pct = std::clamp(float(s.takeFrames) / float(s.takeTargetFrames), 0.f, 1.f);
        sprintf_s(info, "%02d:%02d   %llu / %llu f   %d%%", sec / 60, sec % 60,
                  static_cast<unsigned long long>(s.takeFrames),
                  static_cast<unsigned long long>(s.takeTargetFrames), int(pct * 100 + .5f));
        c.box(x, y + h - 3 * scale, w, 3 * scale, theme.gauge_back);
        c.box(x, y + h - 3 * scale, w * pct, 3 * scale, theme.gold);
    } else if (s.takeDuration > 0) {
        const float pct = std::clamp(s.elapsed / s.takeDuration, 0.f, 1.f);
        sprintf_s(info, "%02d:%02d   %llu f   %d%%", sec / 60, sec % 60,
                  static_cast<unsigned long long>(s.takeFrames), int(pct * 100 + .5f));
        c.box(x, y + h - 3 * scale, w, 3 * scale, theme.gauge_back);
        c.box(x, y + h - 3 * scale, w * pct, 3 * scale, theme.gold);
    } else {
        sprintf_s(info, "%02d:%02d:%02d   %llu f", sec / 3600, sec / 60 % 60, sec % 60,
                  static_cast<unsigned long long>(s.takeFrames));
    }
    c.text(info, x + 34 * scale, y, 224 * scale, h - 4 * scale, 18 * scale, theme.white);
    c.text(std::string(tr("End take")) + "  F12", x + 240 * scale, y, w - 254 * scale, h - 4 * scale, 17 * scale,
           theme.gold, 2);
    c.submit();
}
static bool installGuide() {
    const auto& api = session.Api();
    CrimsonDrawLayer cfg{};
    cfg.struct_size = sizeof cfg;
    cfg.layer = {CRIMSON_OVERLAY_ALL,
                 "Crimson Studio",
                 [](const char*, const CrimsonOverlayRenderContext* ctx, void*) {
                     if (!ctx || !gameplay)
                         return;
                     try {
                         auto s = channel.progress();
                         if (s.recording)
                             recordingGuide(s, std::min(ctx->width / 1920.f, ctx->height / 1080.f));
                     } catch (...) {
                     }
                 },
                 nullptr,
                 2000,
                 1};
    if (!api.set_draw_layer(id, "record", &cfg))
        return false;
    if (api.set_capture_exclusion(id, "record", 1))
        return true;
    api.set_draw_layer(id, "record", nullptr);
    return false;
}

// [GameHTML] itemlist.thtml:4-5 ListItemFocusEffectBg 由宿主设置行绘制，侧栏复用原生滚动条。
// [GameHTML] itemlist.thtml:4-5 ListItemFocusEffectBg comes from the host row with its native scrollbar.
struct Inspector {
    Mode lastMode = Mode::Photo;
    int focus = -1;
    studio::Locale tr;
    int tab = 0, subFilter = 0, firstLayer = 0;
    int firstView = 0, handle = -1;
    float scroll = 0, px = 0, py = 0;
    bool drag = false, look = false, scrub = false, resize = false;
    std::map<std::string, std::string> previous;
    static bool matchSubFilter(int tabIndex, int filter, std::string_view key) {
        if (tabIndex == 0) {
            if (key == "Home" || key == "CameraKey")
                return true;
            const bool move = key.starts_with("Pos") || key == "Pitch" || key == "Yaw" || key == "Fly" ||
                              key == "Freeze" || key == "PassClick";
            return filter == int(move);
        }
        if (tabIndex == 5) {
            if (key == "Track")
                return true;
            const bool curve =
                key == "Curve" || key == "Seconds" || key == "Spline" || key == "Speed" || key == "KeyFocal";
            const bool preset =
                key == "Template" || key == "ApplyTemplate" || key == "LookAt" || key == "SetTarget";
            if (filter == 1)
                return curve || key == "Key";
            if (filter == 2)
                return preset;
            return !curve && !preset;
        }
        if (filter == 0)
            return true;
        if (tabIndex == 3) {
            const bool isPreset = key == "Look" || key == "CustomLook" || key == "LookName" || key == "SaveLook" ||
                                  key == "DeleteLook" || key == "Strength";
            const bool isEffect = key == "Bleach" || key == "Halation" || key == "Streaks" || key == "Vignette" ||
                                  key == "Film grain" || key == "Sharpness" || key == "Fade" || key == "Bloom" ||
                                  key == "Fringe";
            if (filter == 1)
                return isPreset;
            if (filter == 2)
                return !isPreset && !isEffect;
            return isEffect;
        }
        if (tabIndex == 6) {
            const bool isFormat = key == "Files" || key == "Container" || key == "Photo" || key == "Pixels" ||
                                  key == "NativeHDR" || key == "HDRVideo" || key == "ForceHDRVideo" ||
                                  key == "Codec" || key == "Mbps";
            const bool isProject = key == "ProjectPick" || key == "ProjectName" || key == "NewProject" ||
                                   key == "DupProject" || key == "RenProject" || key == "ExpProject" ||
                                   key == "ImpProject" || key == "DelProject" || key == "Folder";
            if (filter == 1)
                return isFormat;
            if (filter == 2)
                return !isFormat && !isProject;
            return isProject;
        }
        return true;
    }
    void rows(State& state, float x, float y, float w, float height, float delta, bool focusLocked = false) {
        auto& api = session.Api();
        Rows rows;
        rows.tr = tr;
        rows.build(state);
        const float step = 60;
        float visible = std::max(1.f, floorf(height / step)) * step;
        int matchCount = 0;
        for (size_t i = 0; i < rows.items.size(); i++) {
            if (rows.groups[i] == tab && matchSubFilter(tab, subFilter, rows.items[i].key))
                ++matchCount;
        }
        float total = float(matchCount) * step;
        scroll = std::clamp(scroll - delta * step, 0.f, std::max(0.f, total - visible));
        if (total > visible) {
            CrimsonScrollbarDrawOptions options{sizeof options, scroll, total, visible, 0};
            float next = scroll;
            api.draw_scrollbar(x + w - 12, y, x + w, y + visible, &options, &next);
            scroll = next;
        }
        const bool flying = focusLocked || look || drag || resize;
        if (flying && focus >= 0) {
            focus = -1;
            api.focus_control(id, sheet, nullptr);
        }
        int index = 0;
        const int move = flying ? 0 : rowStep.exchange(0);
        if (move && total > 0) {
            focus = std::clamp(focus < 0 ? 0 : focus + move, 0, int(total / step) - 1);
            scroll = std::clamp(scroll, std::max(0.f, (focus + 1) * step - visible), focus * step);
        }
        for (size_t i = 0; i < rows.items.size(); i++) {
            if (rows.groups[i] != tab || !matchSubFilter(tab, subFilter, rows.items[i].key))
                continue;
            auto& item = rows.items[i];
            float row = y + (index++ - roundf(scroll / step)) * step;
            if (row < y || row + step > y + visible)
                continue;
            const auto& v = item.current_value;
            std::string fingerprint = std::to_string(v.type) + item.title;
            for (UINT option = 0; option < item.constraints.option_count; ++option)
                fingerprint += item.constraints.options[option];
            if (item.constraints.button_text)
                fingerprint += item.constraints.button_text;
            if (v.type == CRIMSON_VALUE_STRING && v.str_val)
                fingerprint += v.str_val;
            if (v.type == CRIMSON_VALUE_FLOAT)
                fingerprint += std::to_string(v.float_val);
            if (v.type == CRIMSON_VALUE_INT)
                fingerprint += std::to_string(v.int_val) + ":" + std::to_string(state.p.shots.size());
            if (v.type == CRIMSON_VALUE_BOOL)
                fingerprint += std::to_string(v.bool_val);
            if (previous[item.key] != fingerprint && api.update_item(id, sheet, item.key, &item))
                previous[item.key] = fingerprint;
            const uint32_t drawFlags =
                CRIMSON_CONTROL_DRAW_NO_BACKGROUND | (flying ? CRIMSON_CONTROL_DRAW_VISUAL_ONLY : 0u);
            CrimsonControlDrawOptions options{sizeof options, drawFlags, .40f};
            const int target = index - 1;
            const auto flags = api.draw_control(id, sheet, item.key, x, row, x + w - 20, row + 54, &options);
            if (move && focus == target)
                api.focus_control(id, sheet, item.key);
            else if (!move && (flags & CRIMSON_CONTROL_STATE_FOCUSED))
                focus = target;
        }
    }
    void render(const CrimsonCustomRenderContext& ctx) {
        const auto& api = session.Api();
        studio::Locale next(ctx.lang_code);
        if (tr.index != next.index) {
            previous.clear();
            tr = next;
        }
        State s = channel.read();
        Layout l = s.layout;
        if (ctx.right != l.w || ctx.bottom != l.h) {
            l.w = ctx.right;
            l.h = ctx.bottom;
            channel.post([l](State& a) {
                a.layout.w = l.w;
                a.layout.h = l.h;
            });
        }
        if (!s.width || s.anim < .02f)
            return;
        float t = s.anim * s.anim * (3 - 2 * s.anim);
        l.fit(s.aspect, t, s.showTracks);
        auto area = l.canvas;
        float mx = ctx.mouse_x, my = ctx.mouse_y;
        bool hit = clicked.exchange(false), left = api.read_key_down(VK_LBUTTON) != 0;
        const float precision = api.read_key_down(VK_SHIFT) ? .5f : 1.f;
        float delta = wheel.exchange(0);
        auto over = [&](float x, float y, float w, float h) {
            return mx >= x && mx < x + w && my >= y && my < y + h;
        };
        CrimsonThemePalette theme{};
        theme.struct_size = sizeof theme;
        if (!api.get_theme_palette(&theme))
            return;
        Canvas c;
        // [GameCSS] cdcommon.css:9 #MainMenuDimmed 与 gamecommon.css:119 .ui-view-max-size-21-9 定义画布底色和边界。
        // [GameCSS] cdcommon.css:9 #MainMenuDimmed and gamecommon.css:119 .ui-view-max-size-21-9 define the backdrop and bounds.
        auto w = l.w, h = l.h, x = w - l.side, y = h - l.foot;
        // [GameHTML] keyguide.thtml:52,56 #KeyGuideButtonWrap 录制时仅保留停止提示，鼠标左键微调轨道角度。
        // [GameHTML] keyguide.thtml:52,56 #KeyGuideButtonWrap keep the stop guide and allow left drag to trim the track.
        if (s.capturing || s.reveal > 0) {
            if (s.recording) {
                recordingGuide(s, 1.f);
                if (hit && over(24, 24, 408, 54))
                    requestBack();
                if (left && look && !s.releaseControls())
                    channel.post([dx = (mx - px) * precision, dy = (my - py) * precision](State& a) {
                        if (!a.p.track) {
                            a.p.current.p.yaw = std::remainder(a.p.current.p.yaw + dx * .17f, 360.f);
                            a.p.current.p.pitch = std::clamp(a.p.current.p.pitch - dy * .17f, -89.f, 89.f);
                        } else {
                            a.yawTrim = std::remainder(a.yawTrim + dx * .17f, 360.f);
                            a.pitchTrim = std::clamp(a.pitchTrim - dy * .17f, -89.f, 89.f);
                        }
                        a.apply = true;
                    });
                look = left && !s.releaseControls();
            } else
                look = false;
            drag = scrub = resize = false;
            px = mx;
            py = my;
            return;
        }
        // [GameHTML] tabbar.thtml:6,13 #SubMenuTabbarWrap 相机、机位和运镜共用一个工具入口。
        // [GameHTML] tabbar.thtml:6,13 #SubMenuTabbarWrap group the lens, views and motion under one tool.
        const std::array tools{0, 1, 2, 3, 4, 6};
        auto cameraGroup = [&] { return tab == 0 || tab == 7 || tab == 5; };
        auto selectTab = [&](int i) {
            tab = i;
            subFilter = 0;
            scroll = 0;
            focus = -1;
            rowStep = 0;
            api.focus_control(id, sheet, nullptr);
        };
        if (s.mode != lastMode) {
            lastMode = s.mode;
            selectTab(s.mode == Mode::Motion ? 5 : s.mode == Mode::Video ? 6 : 0);
        }
        int shift = panelStep.exchange(0);
        if (shift) {
            int index = int(std::find(tools.begin(), tools.end(), cameraGroup() ? 0 : tab) - tools.begin()),
                n = int(tools.size());
            selectTab(tools[((index + shift) % n + n) % n]);
            rowStep = 1;
        }
        // [GameHTML] settingsview.html:171 #KeyMapKeyGuide 底栏独占区域，工具与悬停标签不下探到时间轴。
        // [GameHTML] settingsview.html:171 #KeyMapKeyGuide reserves the footer. Keep tools and labels above the timeline.
        const float railHeight = y - l.head;
        const float pitch = std::min(78.f, railHeight / tools.size());
        const float railY = l.head + (railHeight - tools.size() * pitch) * .5f;
        int hoveredTool = -1;
        float labelY = 0;
        if (s.anim < 1) {
            // [GameCSS] gamecommon.css:137 缩放时仅在画面让出的区域显露面板，退出时反向收回。
            // [GameCSS] gamecommon.css:137 reveal panels in the space vacated by the canvas and reverse on exit.
            const float top = std::min(l.head, area.y), bottom = std::min(l.foot, h - area.y - area.h);
            const float leftEdge = std::min(l.rail, area.x), rightEdge = std::min(l.side, w - area.x - area.w);
            c.box(0, 0, w, top, theme.panel_bg);
            c.box(0, top, leftEdge, h - top, theme.panel_bg);
            c.box(w - rightEdge, top, rightEdge, h - top, theme.panel_bg);
            c.box(leftEdge, h - bottom, w - leftEdge - rightEdge, bottom, theme.panel_bg);
            if (top > 50)
                c.text("Crimson Studio", 38, 0, 310, top, 32, theme.gold);
            c.submit();
            return;
        }
        c.box(0, 0, w, l.head, theme.panel_bg);
        c.box(0, l.head, l.rail, h - l.head, theme.panel_bg);
        c.box(x, l.head, l.side, h - l.head, theme.panel_bg);
        c.box(l.rail, y, x - l.rail, l.foot, theme.panel_bg);
        // [GameCSS] cdcommon_font.css:6,8 .font-title-main 与 .font-title-sub 以焦点色区分当前模式。
        // [GameCSS] cdcommon_font.css:6,8 .font-title-main and .font-title-sub use focus color for the current mode.
        const float brandW = x >= 1150 ? 204.f : 172.f;
        c.text("Crimson Studio", 20, 0, brandW, l.head, x >= 1150 ? 24.f : 21.f, theme.gold);
        // 顶栏左侧显示当前项目名称，点击快速跳转至项目与输出页（自适应窄屏宽度）。
        // Show the active project pill on the top-left bar; clicking jumps to Output & Project (responsive width).
        const float projX = 24 + brandW, projW = x >= 1200 ? 132.f : 94.f;
        if (over(projX, 17, projW, 38)) {
            c.box(projX, 17, projW, 38, theme.row_hover);
            if (hit) {
                selectTab(6);
                subFilter = 3;
            }
        } else {
            c.box(projX, 17, projW, 38, theme.gauge_back);
        }
        c.text(s.activeProject, projX + 6, 17, projW - 12, 38, 15, theme.white, 1);
        const float leftUsed = projX + projW + 12.f;
        const float qW = std::clamp((x - leftUsed - 290.f) / 3.4f, 68.f, 104.f);
        const float qGap = 4.f;
        const float rightUsed = x - (qW * 3.f + qGap * 3.f + 6.f);
        float center = (l.rail + x) * .5f;
        const char* modes[] = {"Photo", "Video", "Motion"};
        const float modeAvail = std::max(210.f, rightUsed - leftUsed - 16.f);
        float span = std::min(132.f, modeAvail / 3.f);
        float modeBase = std::clamp(center - 1.5f * span, leftUsed + 4.f,
                                    std::max(leftUsed + 4.f, rightUsed - span * 3.f - 4.f));
        // [GameHTML] tabbar.thtml:6,13 #SubMenuTabbarWrap 由宿主统一绘制、处理点击与手柄页签切换。
        // [GameHTML] tabbar.thtml:6,13 #SubMenuTabbarWrap delegate rendering and mouse and pad selection to the host.
        auto tabs = [&](float start, float top, float width, float height, const auto& titles, int selected) {
            c.submit();
            std::array<const char*, std::extent_v<std::remove_reference_t<decltype(titles)>>> localized{};
            for (size_t i = 0; i < localized.size(); ++i)
                localized[i] = tr(titles[i]);
            CrimsonTabBarDrawOptions options{sizeof options, localized.data(), UINT(localized.size()),
                                             UINT(selected), 0};
            UINT next = UINT(selected);
            api.draw_tab_bar(start, top, start + width, top + height, &options, &next);
            return next < localized.size() ? int(next) : selected;
        };
        int newMode = tabs(modeBase, 0, 3 * span, l.head, modes, int(s.mode));
        if (newMode != int(s.mode))
            channel.post([newMode](State& a) { a.setMode(Mode(newMode)); });
        auto button = [&](const char* name, float cx, float cy, float width, auto fn, bool active = false) {
            bool hot = over(cx, cy, width, 44);
            // 开启状态使用柔和悬停底配金色底边指示条，避免大面积亮白块遮挡视线。
            // Use subtle hover fill with a gold underline when active instead of a bright white block.
            if (active || hot)
                c.box(cx, cy, width, 44, theme.row_hover);
            if (active)
                c.box(cx + 8, cy + 41, std::max(8.f, width - 16), 3, theme.gold);
            c.text(tr(name), cx, cy, width, 44, width < 90 ? 15.f : 18.f,
                   active ? theme.gold
                   : hot  ? theme.gold
                          : theme.white,
                   1);
            if (hot && hit) {
                if constexpr (std::is_invocable_v<decltype(fn)>)
                    fn();
                else
                    channel.post(fn);
            }
        };
        // 顶栏右侧自适应布置构图辅助、直方图与原图对比快捷开关。
        // Place responsive Guides, Histogram, and Original compare toggles on the top bar.
        button("Guides", rightUsed, 14, qW, [](State& a) { a.p.guide = a.p.guide ? 0 : 1; }, s.p.guide > 0);
        button(
            "Histogram", rightUsed + qW + qGap, 14, qW, [](State& a) { a.p.histogram = !a.p.histogram; },
            s.p.histogram);
        button(
            "Original", rightUsed + (qW + qGap) * 2.f, 14, qW, [](State& a) { a.compare = !a.compare; },
            s.compare);
        button("Cinema", x, 14, l.side * .37f, [](State& a) { a.toggleCinema(); }, s.cinema);
        button("Save", x + l.side * .37f, 14, l.side * .33f, [](State& a) { a.save = true; });
        button("Exit", x + l.side * .70f, 14, l.side * .30f, [] { requestBack(); });
        // [GameHTML] tabbar.thtml:6 Tabbar 将图标垂直居中，当前工具在侧栏显示标题，并保留左侧高亮指示条。
        // [GameHTML] tabbar.thtml:6 Tabbar centers the icon column, names its active tool, and shows a left accent bar.
        for (size_t n = 0; n < tools.size(); ++n) {
            int i = tools[n];
            float top = railY + pitch * n;
            bool hot = over(0, top, l.rail, pitch);
            if (hot && hit)
                selectTab(i);
            const bool active = tab == i || (i == 0 && cameraGroup());
            if (hot || active)
                c.box(8, top + (pitch - 52) / 2, l.rail - 16, 52, theme.row_hover);
            if (active)
                c.box(8, top + (pitch - 52) / 2, 3, 52, theme.gold);
            c.icon(i, l.rail * .5f, top + pitch * .5f, active ? theme.gold : hot ? theme.white : theme.text_dim);
            if (hot) {
                hoveredTool = i;
                labelY = top + (pitch - 44) * .5f;
            }
        }
        // [GameHTML] tabbar.thtml:6,13 #SubMenuTabbarWrap 切换编辑工具不清除当前机位或关键帧。
        // [GameHTML] tabbar.thtml:6,13 #SubMenuTabbarWrap preserve the current view and key when changing tools.
        if (cameraGroup()) {
            const char* names[] = {"Camera", "Views", "Motion"};
            const int pages[] = {0, 7, 5};
            int next = pages[tabs(x + 12, l.head, l.side - 24, 72, names, tab == 7 ? 1 : tab == 5 ? 2 : 0)];
            if (next != tab) {
                selectTab(next);
                if (next == 5 && s.mode != Mode::Motion)
                    channel.post([](State& a) { a.setMode(Mode::Motion); });
            }
        } else
            c.text(tr(panels[tab]), x + 24, l.head + 12, l.side - 52, 58, 30, theme.gold);
        char note[240]{};
        const bool warning = tab == 1 && !clockReady;
        if (warning)
            c.text(tr("Unavailable"), x + l.side / 2, l.head + 12, l.side / 2 - 24, 58, 18, theme.status_warning,
                   2);
        if (tab == 6 && s.mode != Mode::Photo) {
            if (s.p.sampleRate() > 0 && (!s.p.shutter || s.p.lockShutter || s.p.freezeTake)) {
                const int sr = s.p.sampleRate(), outR = s.p.outputRate();
                const float slow = float(sr) / (s.p.shutter ? 2.f * outR : float(outR));
                sprintf_s(note, "%d Hz -> %d fps (%.1fx)   %s", sr, outR, slow, tr("Move camera slowly"));
                c.text(note, x + 24, l.head + 56, l.side - 48, 24, 15, theme.status_warning);
            }
            sprintf_s(note, "%s   %s   %s", s.caps.sdr[1] ? "H.264" : "", s.caps.sdr[2] ? "HEVC" : "",
                      s.caps.sdr[3] ? "AV1" : "");
            c.text(note, x + l.side / 2, l.head + 12, l.side / 2 - 24, 58, 17, theme.text_dim, 2);
        }
        // [GameHTML] keyguide.thtml:52,56-57 #KeyGuideButtonIcon 使用独立圆形快门，模式决定颜色。
        // [GameHTML] keyguide.thtml:52,56-57 #KeyGuideButtonIcon use a standalone shutter with mode colors.
        const float cy = y + 39;
        bool hot = over(center - 32, cy - 32, 64, 64);
        bool available =
            s.mode == Mode::Photo || s.p.container || s.caps.select(s.p.codec, s.wantsHdr(), s.p.hdrMovie);
        c.box(center - 28, cy - 28, 56, 56, hot ? theme.gold : theme.white, CRIMSON_DRAW_ELLIPSE, 2);
        c.box(center - 22, cy - 22, 44, 44,
              !available              ? theme.text_dim
              : s.mode == Mode::Photo ? theme.white
                                      : theme.status_error,
              CRIMSON_DRAW_FILL_ELLIPSE);
        if (hit && hot)
            channel.post([](State& a) { a.shutterPressed(); });
        // [GameCSS] cdcommon_font.css:8 .font-title-sub 分行显示裁切原像素和实际编码画幅。
        // [GameCSS] cdcommon_font.css:8 .font-title-sub show cropped source pixels and output separately.
        const float footBtnW = (x - l.rail) >= 1080 ? 154.f : 116.f;
        const float footGap = (x - l.rail) >= 1080 ? 48.f : 38.f;
        const float sizeRight = s.mode == Mode::Motion ? (center - footGap - footBtnW - 12.f) : (center - 48.f);
        auto sizeText = [](UINT w, UINT h) { return std::to_string(w) + " × " + std::to_string(h); };
        c.text(std::string(tr("Framing")) + "   " + sizeText(s.cropWidth, s.cropHeight), l.rail + 18, y + 10,
               std::max(100.f, sizeRight - l.rail - 18.f), 26, 16, theme.text_dim);
        c.text(std::string(tr("Output")) + "   " +
                   (s.p.output == 1 ? sizeText(s.sourceWidth, s.sourceHeight) : sizeText(s.width, s.height)) +
                   (s.outputHdr() ? "   HDR" : "   SDR"),
               l.rail + 18, y + 36, std::max(100.f, sizeRight - l.rail - 18.f), 28, 17, theme.white);
        if (s.mode == Mode::Motion) {
            button(
                "Timeline", center - footGap - footBtnW, y + 17, footBtnW,
                [](State& a) { a.showTracks = !a.showTracks; }, s.showTracks);
            if (s.p.track && s.p.duration() > 0)
                button(
                    s.playing ? "Pause" : "Preview", center + footGap, y + 17, footBtnW,
                    [](State& a) { a.previewTimeline(); }, s.playing);
            else
                button("Add", center + footGap, y + 17, std::min(130.f, footBtnW),
                       [](State& a) { a.addKey(false); });
        }
        const float infoLeft = s.mode == Mode::Motion ? (center + footGap + footBtnW + 14.f) : (center + 52.f);
        if (s.mode != Mode::Photo && x - infoLeft > 80.f) {
            float shoot = s.p.limit > 0 ? s.p.limit : s.useTrack() ? s.p.duration() / s.p.speed : 0;
            float file = s.p.sampleRate()
                             ? shoot * s.p.sampleRate() / (s.p.shutter ? 2.f * s.p.outputRate() : s.p.rate)
                         : s.p.interval > 0 ? shoot / std::max(1.f, s.p.interval * s.p.rate)
                                            : shoot / s.p.playback;
            if (s.p.sampleRate() > 0 && (!s.p.shutter || s.p.lockShutter || s.p.freezeTake)) {
                const int sr = s.p.sampleRate(), outR = s.p.outputRate();
                const float slow = float(sr) / (s.p.shutter ? 2.f * outR : float(outR));
                if (shoot > 0)
                    sprintf_s(note, "%d->%dfps (%.1fx)   %.1fs->%.1fs   %s", sr, outR, slow, shoot, file,
                              tr("Move camera slowly"));
                else
                    sprintf_s(note, "%d Hz -> %d fps (%.1fx)   %s", sr, outR, slow, tr("Move camera slowly"));
                c.text(available ? note : tr("Unavailable"), infoLeft, y + 16, x - infoLeft - 18.f, 52, 15,
                       theme.status_warning, 2);
            } else {
                sprintf_s(note, "%.1f s    →    %.1f s", shoot, file);
                if (shoot > 0 || !available)
                    c.text(available ? note : tr("Unavailable"), infoLeft, y + 16, x - infoLeft - 18.f, 52, 17,
                           theme.text_dim, 2);
            }
        }
        // [GameHTML] settingsview.html:47-48 #SettingOptionPerformance 使用检查器底部预留的两行，和时间轴分区。
        // [GameHTML] settingsview.html:47-48 #SettingOptionPerformance keeps both readout rows in the inspector footer, clear of the timeline.
        // [GameCSS] cdcommon_font.css:39-40 .font-text-caption-minor-white 与灰色说明文字沿用宿主色板。
        // [GameCSS] cdcommon_font.css:39-40 .font-text-caption-minor-white and gray captions use host palette colors.
        const float footerX = x + 24, footerY = h - 66, footerW = l.side - 48;
        const bool zoomed = s.p.current.grade.zoom > 1.01f;
        const float infoW = footerW - (zoomed ? 130.f : 0.f);
        if (s.status != "Ready") {
            const bool ok = s.status.find("saved") != std::string::npos;
            c.text(tr(ok                                ? "Saved"
                      : s.status == "Missing keyframes" ? "Keyframe"
                                                        : "Failed"),
                   footerX, footerY, infoW, 28, 15, ok ? theme.status_ok : theme.status_error);
        } else {
            if (s.previewFocus)
                c.text("WASD", footerX, footerY, 60, 28, 15, theme.gold);
            if (s.p.current.focalMm > 0) {
                const float offset = s.previewFocus ? 60.f : 0.f;
                sprintf_s(note, "%.0f mm", s.p.current.focalMm);
                c.text(note, footerX + offset, footerY, infoW - offset, 28, 15, theme.text_dim);
            }
        }
        const auto& cp = s.p.current.p;
        sprintf_s(note, "X  %.1f     Y  %.1f     Z  %.1f", cp.x, cp.y, cp.z);
        c.text(note, footerX, footerY + 28, footerW, 28, 15, s.previewFocus ? theme.gold : theme.text_dim);
        // [GameHTML] settingsview.html:171 #KeyMapKeyGuide 将缩放复位的绘制和点击范围一起移到侧栏。
        // [GameHTML] settingsview.html:171 #KeyMapKeyGuide moves the zoom reset label and hit area together into the sidebar.
        if (zoomed) {
            char zTxt[32]{};
            sprintf_s(zTxt, "%.1fx  %s", s.p.current.grade.zoom, tr("Reset"));
            const float zx = footerX + footerW - 122, zy = footerY;
            const bool zHot = over(zx, zy, 122, 28);
            c.box(zx, zy, 122, 28, zHot ? theme.row_hover : theme.panel_bg);
            c.text(zTxt, zx, zy, 122, 28, 14, zHot ? theme.gold : theme.white, 1);
            if (zHot && hit)
                channel.post([](State& a) {
                    a.p.current.grade.zoom = 1.f;
                    a.p.current.grade.cx = .5f;
                    a.p.current.grade.cy = .5f;
                });
        }
        if (!left)
            scrub = drag = resize = look = false;
        if (s.showTracks) {
            float total = std::max(1.f, s.p.length());
            for (auto& layer : s.p.layers)
                total = std::max(total, layer.end);
            // 时间轴顶部快捷工具栏：无需切回侧栏即可添加、插入、替换、删除关键帧与归零。
            // Timeline quick toolbar: add, insert, replace, delete keyframes, or rewind without switching tabs.
            float barY = y + 66;
            auto tBtn = [&](const char* label, float bx, float bw, auto fn) {
                bool h = over(bx, barY, bw, 28);
                c.box(bx, barY, bw, 28, h ? theme.row_hover : theme.gauge_back);
                c.text(tr(label), bx, barY, bw, 28, 14, h ? theme.gold : theme.white, 1);
                if (h && hit)
                    channel.post(fn);
            };
            tBtn("Add", l.rail + 26, 70, [](State& a) { a.addKey(false); });
            tBtn("Insert", l.rail + 102, 70, [](State& a) { a.addKey(true); });
            tBtn("Replace", l.rail + 178, 74, [](State& a) { a.replaceKey(); });
            tBtn("Delete", l.rail + 258, 70, [](State& a) { a.deleteKey(); });
            tBtn("|<", l.rail + 334, 38, [](State& a) { a.scrubTo(0); });
            tBtn("<", l.rail + 378, 34, [](State& a) {
                if (!a.p.shots.empty())
                    a.selectKey(std::max(0, a.selection - 1));
            });
            tBtn(">", l.rail + 416, 34, [](State& a) {
                if (!a.p.shots.empty())
                    a.selectKey(std::min(int(a.p.shots.size()) - 1, a.selection + 1));
            });
            if (s.selection >= 0 && s.selection < int(s.p.shots.size()) && x - (l.rail + 462) > 120) {
                const auto& sk = s.p.shots[s.selection];
                char keyInfo[64]{};
                sprintf_s(keyInfo, "#%d  %s  (%.1fs)", s.selection + 1, sk.name.c_str(), sk.seconds);
                c.text(keyInfo, l.rail + 462, barY, x - (l.rail + 482), 28, 14, theme.gold, 2);
            }

            float begin = l.rail + 26, len = x - begin - 126;
            auto at = [&](float u) { return begin + len * std::clamp(u / total, 0.f, 1.f); };
            // 绘制时间轴底轨、进度条与当前时间读数，提升拖动与关键帧点选精度。
            // Draw timeline track, progress fill, and time readout for clearer scrubbing and keyframe picking.
            c.box(begin, y + 106, len, 4, theme.gauge_back);
            c.box(begin, y + 106, std::max(0.f, at(s.time) - begin), 4, theme.gold);
            char timeLabel[48]{};
            sprintf_s(timeLabel, "%.1fs / %.1fs", s.time, total);
            c.text(timeLabel, begin + len + 10, y + 92, 108, 28, 15, theme.text_dim, 2);

            float pos = 0;
            // [GameHTML] itemlist.thtml:4-5 ListItemFocusEffectBg 只突出当前选中的关键帧。相邻点取离鼠标最近的一个。
            // [GameHTML] itemlist.thtml:4-5 ListItemFocusEffectBg highlight one key and pick the closest overlapping marker.
            int picked = -1, hoveredKey = -1;
            float nearest = 16;
            for (int i = 0; i < int(s.p.shots.size()); ++i) {
                auto& k = s.p.shots[i];
                const float px = at(pos), distance = fabsf(mx - px);
                if (fabsf(my - (y + 108)) < 16 && distance < nearest) {
                    hoveredKey = i;
                    nearest = distance;
                    if (hit)
                        picked = i;
                }
                const float r = i == s.selection ? 8.5f : (i == hoveredKey ? 7.5f : 6.f);
                c.box(px - r, y + 108 - r, r * 2, r * 2,
                      (i == s.selection || i == hoveredKey) ? theme.white : theme.gold, CRIMSON_DRAW_FILL_ELLIPSE);
                const float space =
                    std::min(130.f, (i + 1 == int(s.p.shots.size()) ? x - 110 : at(pos + k.seconds)) - px - 8);
                if (space >= 16)
                    c.text(k.name, px + 4, y + 116, space, 20, 14, theme.white);
                pos += k.seconds;
            }
            if (picked >= 0) {
                scrub = false;
                channel.post([picked](State& a) { a.selectKey(picked); });
            } else if (over(begin, y + 94, len, 36) && hit)
                scrub = true;
            if (scrub)
                channel.post(
                    [atTime = total * std::clamp((mx - begin) / len, 0.f, 1.f)](State& a) { a.scrubTo(atTime); });
            if (over(begin, y + 138, len + 100, 100))
                firstLayer = std::clamp(firstLayer - int(delta), 0, std::max(0, int(s.p.layers.size()) - 3));
            for (int n = firstLayer; n < std::min(firstLayer + 3, int(s.p.layers.size())); n++) {
                auto& layer = s.p.layers[n];
                float row = y + 140 + (n - firstLayer) * 30;
                float xx = at(layer.start), ww = std::max(28.f, at(layer.end) - xx);
                c.box(xx, row, ww, 24, theme.row_hover);
                if (n == s.currentLayer)
                    c.box(xx, row, 3, 24, theme.gold);
                c.text(layer.value, xx + 6, row, ww - 8, 24, 14, theme.white);
                if (hit && over(xx, row, ww, 24)) {
                    tab = 4;
                    scroll = 0;
                    channel.post([n](State& a) { a.currentLayer = n; });
                }
            }
            c.line(at(s.time), y + 96, at(s.time), h - 8, theme.gold);
        }
        bool inside = over(area.x, area.y, area.w, area.h);
        if (inside && delta && !s.p.gameClicks && !s.recording)
            channel.post([amount = delta * precision](State& a) {
                auto& g = a.p.current.grade;
                g.zoom = std::clamp(g.zoom + .1f * amount, 1.f, 8.f);
            });
        if (!s.recording && s.p.guide > 0 && area.w > 40 && area.h > 40) {
            Ink guideColor{theme.white.r, theme.white.g, theme.white.b, 110};
            if (s.p.guide == 1 || s.p.guide == 2) {
                const float r1 = s.p.guide == 1 ? 1.f / 3.f : 0.381966f;
                const float r2 = 1.f - r1;
                c.line(area.x + area.w * r1, area.y, area.x + area.w * r1, area.y + area.h, guideColor, 1);
                c.line(area.x + area.w * r2, area.y, area.x + area.w * r2, area.y + area.h, guideColor, 1);
                c.line(area.x, area.y + area.h * r1, area.x + area.w, area.y + area.h * r1, guideColor, 1);
                c.line(area.x, area.y + area.h * r2, area.x + area.w, area.y + area.h * r2, guideColor, 1);
            } else if (s.p.guide == 3) {
                const float cx = area.x + area.w * .5f, cy = area.y + area.h * .5f;
                c.line(cx - 24, cy, cx + 24, cy, guideColor, 1.5f);
                c.line(cx, cy - 24, cx, cy + 24, guideColor, 1.5f);
                c.line(area.x, area.y, area.x + area.w, area.y + area.h,
                       Ink{theme.white.r, theme.white.g, theme.white.b, 55}, 1);
                c.line(area.x + area.w, area.y, area.x, area.y + area.h,
                       Ink{theme.white.r, theme.white.g, theme.white.b, 55}, 1);
            } else if (s.p.guide == 4) {
                for (float insetRatio : {0.05f, 0.10f}) {
                    const float ix = area.w * insetRatio, iy = area.h * insetRatio;
                    c.box(area.x + ix, area.y + iy, area.w - ix * 2, area.h - iy * 2, guideColor,
                          CRIMSON_DRAW_RECT, 1);
                }
            }
        }
        if (!s.recording && s.p.histogram && area.w > 220 && area.h > 100) {
            const float hw = 196, hh = 76;
            const float hx = area.x + area.w - hw - 14, hy = area.y + 14;
            c.box(hx, hy, hw, hh, theme.panel_bg);
            for (int i = 0; i < 32; ++i) {
                const float bh = std::max(1.f, s.hist[i] * (hh - 12));
                const Ink barColor = i >= 30 ? theme.status_warning : theme.white;
                c.box(hx + 4 + i * 5.9f, hy + hh - 4 - bh, 4.5f, bh, barColor);
            }
        }
        if (tab == 2 && !s.recording) {
            float a = area.x + area.w, b = area.y + area.h;
            c.line(a - 28, b, a, b, theme.gold, 3);
            c.line(a, b - 28, a, b, theme.gold, 3);
            if (hit && over(a - 30, b - 30, 42, 42))
                resize = true;
        }
        if (inside && hit && !resize) {
            // 点击预览画布即获得键盘聚焦，直接用 WASD/QE 移动，无需按住右键；点击画布外取消聚焦。
            // Clicking the preview canvas grants WASD/QE camera focus without holding RMB; clicking outside clears it.
            drag = true;
            if (!s.previewFocus)
                channel.post([](State& a) { a.previewFocus = true; });
            focus = -1;
            api.focus_control(id, sheet, nullptr);
        } else if (!inside && hit && s.previewFocus) {
            channel.post([](State& a) { a.previewFocus = false; });
        }
        if (resize && !hit && !s.recording) {
            float ratio = std::clamp(
                (area.w + (mx - px) * precision) / std::max(20.f, area.h + (my - py) * precision), .25f, 4.f);
            channel.post([ratio](State& a) { a.p.ratio = ratio; });
        }
        if (drag && !hit && (px != mx || py != my)) {
            channel.post(
                [dx = (mx - px) * precision, dy = (my - py) * precision, forceLook = tab != 2, area](State& a) {
                    auto& k = a.p.current;
                    auto cropBox = crop(k.grade, a.sourceAspect, a.aspect);
                    const bool cropped = cropBox.w < 0.999f || cropBox.h < 0.999f;
                    // 仅在构图页平移裁切区域，其他页面始终用左键旋转镜头。
                    // Pan the crop only on the framing page. Left drag rotates the camera elsewhere.
                    if (forceLook || !cropped) {
                        a.p.lookAt = false;
                        a.playing = a.resumePreview = false;
                        k.p.yaw = std::remainder(k.p.yaw + dx * .17f, 360.f);
                        k.p.pitch = std::clamp(k.p.pitch - dy * .17f, -89.f, 89.f);
                        a.apply = true;
                    } else {
                        k.grade.cx = std::clamp(cropBox.x + cropBox.w * .5f - dx / area.w * cropBox.w,
                                                cropBox.w * .5f, 1 - cropBox.w * .5f);
                        k.grade.cy = std::clamp(cropBox.y + cropBox.h * .5f - dy / area.h * cropBox.h,
                                                cropBox.h * .5f, 1 - cropBox.h * .5f);
                    }
                });
        }
        px = mx;
        py = my;
        // [GameHTML] itemlist.thtml:4-5 机位列表与轨道分开，选中行使用宿主焦点颜色。
        // [GameHTML] itemlist.thtml:4-5 keep saved views separate from tracks and use the host focus color.
        float inset = 0;
        if (tab == 7) {
            float top = l.head + 84 + 310;
            int visible = std::max(1, int((footerY - top) / 52));
            if (over(x, top, l.side, footerY - top))
                firstView -= int(delta);
            firstView = std::clamp(firstView, 0, std::max(0, int(s.p.views.size()) - visible));

            for (int i = firstView; i < std::min(int(s.p.views.size()), firstView + visible); i++) {
                float yy = top + (i - firstView) * 52;
                bool hot = over(x + 18, yy, l.side - 48, 48);
                bool chosen = i == s.selectedView;
                if (chosen || hot)
                    c.box(x + 18, yy, l.side - 48, 48, theme.row_hover);
                if (chosen)
                    c.box(x + 18, yy, 3, 48, theme.gold);
                c.text(s.p.views[i].name, x + 38, yy, l.side - 90, 48, 21, chosen ? theme.gold : theme.white);
                if (hit && hot)
                    channel.post([i](State& a) { a.recall(i); });
            }
            if (int(s.p.views.size()) > visible) {
                CrimsonScrollbarDrawOptions o{sizeof o, float(firstView * 52), float(s.p.views.size() * 52),
                                              float(visible * 52), 0};
                float next = o.offset;
                api.draw_scrollbar(w - 22, top, w - 10, top + o.viewport_height, &o, &next);
                firstView = int(roundf(next / 52));
            }
        }
        // [GameCSS] templatecommon.css:357,359 使用主题图标色和游戏文字，曲线直接采样实际补间函数。
        // [GameCSS] templatecommon.css:357,359 use the host palette and sample the actual easing function.
        // [GameHTML] tabbar.thtml:6,13 #SubMenuTabbarWrap 曲线仅在调整补间时占用空间。
        // [GameHTML] tabbar.thtml:6,13 #SubMenuTabbarWrap show the graph only while editing interpolation.
        if (tab == 0 || tab == 5 || tab == 3 || tab == 6) {
            const char* cameraSections[] = {"Lens", "Position"};
            const char* sections[] = {"Keyframe", "Curve", "Template"};
            const char* groups[] = {"All", tab == 3 ? "Preset" : "Format", tab == 3 ? "Tone" : "Timing",
                                    tab == 3 ? "Effects" : "Project"};
            const float top = l.head + 84;
            const int next = tab == 0   ? tabs(x + 12, top, l.side - 24, 64, cameraSections, subFilter)
                             : tab == 5 ? tabs(x + 12, top, l.side - 24, 64, sections, subFilter)
                                        : tabs(x + 12, top, l.side - 24, 64, groups, subFilter);
            if (next != subFilter) {
                scroll = 0;
                focus = -1;
                rowStep = 0;
                api.focus_control(id, sheet, nullptr);
                subFilter = next;
            }
            inset = 72;
        }
        if (tab == 5 && s.p.track && subFilter == 1) {
            inset += 174;
            const float x0 = x + 36, y0 = l.head + 165, cw = l.side - 76, ch = 138;
            auto& seg = s.segment();
            c.box(x0, y0, cw, ch, theme.gauge_back);

            for (int n = 0; n < 80; n++) {
                float a = n / 80.f, b = (n + 1) / 80.f;
                c.line(x0 + a * cw, y0 + ch * (1 - tween(seg, a)), x0 + b * cw, y0 + ch * (1 - tween(seg, b)),
                       theme.gold, 2);
            }
            if (!left)
                handle = -1;
            if (seg.curve == 7) {
                for (int i : {0, 2}) {
                    float cx = x0 + seg.handles[i] * cw, cy = y0 + (1 - seg.handles[i + 1]) * ch;
                    c.line(i ? x0 + cw : x0, i ? y0 : y0 + ch, cx, cy, theme.white);
                    c.box(cx - 6, cy - 6, 12, 12, theme.white, CRIMSON_DRAW_FILL_ELLIPSE);
                    if (hit && over(cx - 16, cy - 16, 32, 32))
                        handle = i;
                }
                if (handle >= 0 && left) {
                    channel.post([i = handle, u = std::clamp((mx - x0) / cw, 0.f, 1.f),
                                  v = std::clamp(1 - (my - y0) / ch, 0.f, 1.f)](State& a) {
                        auto& h = a.segment().handles;
                        h[i] = u;
                        h[i + 1] = v;
                    });
                }
            }
        } else
            handle = -1;
        // [GameHTML] itemlist.thtml:13 ListItemHoverEffect 最后绘制悬停内容，避开时间轴。
        // [GameHTML] itemlist.thtml:13 ListItemHoverEffect paints hover content last, clear of the timeline.
        if (hoveredTool >= 0) {
            const float top = std::clamp(labelY, l.head, std::max(l.head, y - 48));
            c.box(l.rail, top, 224, 44, theme.panel_bg);
            c.text(tr(panels[hoveredTool]), l.rail + 12, top, 208, 44, 20, theme.gold);
        }
        c.submit();
        rows(s, x + 18, l.head + 84 + inset, l.side - 28, tab == 7 ? 300 : footerY - l.head - 84 - inset,
             mx >= x ? delta : 0, s.previewFocus && !(hit && !inside));
    }
};
static CrimsonModCustomPageCallbacks studioCallbacks() {
    CrimsonModCustomPageCallbacks callbacks{};
    callbacks.on_render = [](const char*, const CrimsonCustomRenderContext* ctx, void*) {
        static Inspector inspector;
        if (ctx)
            try {
                inspector.render(*ctx);
            } catch (...) {
            }
    };
    callbacks.on_input = [](const char*, const CrimsonCustomInputEvent* ev, void*) -> int {
        if (!ev)
            return 0;
        try {
            if (ev->kind == CRIMSON_INPUT_ACTION) {
                if (ev->action == CRIMSON_NAV_BACK) {
                    // 按下 Esc 或返回键时停止录制或平滑关闭摄影工坊。
                    // Stop recording or smoothly close Crimson Studio on Esc or Back.
                    requestBack();
                    return 1;
                }
                const auto s = channel.read();
                if (s.previewFocus || s.recording)
                    return 1;
                if (ev->action == CRIMSON_NAV_NEXT_TAB)
                    ++panelStep;
                if (ev->action == CRIMSON_NAV_PREV_TAB)
                    --panelStep;
                if (ev->action == CRIMSON_NAV_DOWN)
                    ++rowStep;
                if (ev->action == CRIMSON_NAV_UP)
                    --rowStep;
            }
            if (ev->kind == CRIMSON_INPUT_MOUSE_DOWN && ev->mouse_button == 1) {
                const auto s = channel.read();
                const auto rect = s.layout.canvas;
                if (s.p.gameClicks && !s.cinema && !s.capturing && s.anim >= 1 && !s.reveal && rect.w > 0 &&
                    rect.h > 0) {
                    float u = (ev->mouse_x - rect.x) / rect.w, v = (ev->mouse_y - rect.y) / rect.h;
                    if (u >= 0 && v >= 0 && u <= 1 && v <= 1) {
                        const Crop source =
                            s.compare ? Crop{0, 0, 1, 1} : crop(s.p.current.grade, s.sourceAspect, s.aspect);
                        return session.Api().forward_preview_click(id, source.x + u * source.w,
                                                                   source.y + v * source.h);
                    }
                }
                clicked = true;
            }
            if (ev->kind == CRIMSON_INPUT_MOUSE_WHEEL)
                wheel += fabsf(ev->wheel_delta) > 10 ? ev->wheel_delta / 120 : ev->wheel_delta;
            return 0;
        } catch (...) {
            return 0;
        }
    };
    return callbacks;
}
