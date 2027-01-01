#pragma once
#include "camera.h"
#include <bit>
#include "deps/json.hpp"
#include <filesystem>
#include <fstream>
namespace fs = std::filesystem;
using Json = nlohmann::json;
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Pose, x, y, z, yaw, pitch, roll)
struct Grade {
    float exposure = 0, contrast = 1, saturation = 1, hue = 0;
    float warmth = 0, tint = 0, shadows = 0, highlights = 0;
    float vignette = 0, grain = 0, sharp = 0, fade = 0;
    float zoom = 1, cx = .5f, cy = .5f, bloom = 0;
    float fringe = 0, reserved[3]{};
    float strength = 1, vibrance = 0, gamma = 1, blacks = 0;
    float split = 0, bleach = 0, halation = 0, streak = 0;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Grade, exposure, contrast, saturation, hue, warmth, tint, shadows,
                                                highlights, vignette, grain, sharp, fade, zoom, cx, cy, bloom,
                                                fringe, strength, vibrance, gamma, blacks, split, bleach, halation,
                                                streak)
// 预设只影响调色和镜头效果，保留构图以及用户选定的滤镜强度。
// Presets change color and lens effects while preserving framing and the requested mix.
static void applyLook(Grade& g, int index) {
    Grade f;
    f.zoom = g.zoom;
    f.cx = g.cx;
    f.cy = g.cy;
    f.strength = g.strength;
    switch (index) {
    case 1:
        break;
    case 2:
        f.warmth = .7f;
        f.contrast = 1.15f;
        f.vignette = .35f;
        break;
    case 3:
        f.saturation = 0;
        f.contrast = 1.35f;
        f.grain = .09f;
        break;
    case 4:
        f.warmth = -.55f;
        f.saturation = .72f;
        f.bloom = .35f;
        break;
    case 5:
        f.grain = .12f;
        f.fade = .64f;
        f.warmth = .28f;
        break;
    case 6:
        f.exposure = -.55f;
        f.tint = -.35f;
        f.vignette = .65f;
        f.highlights = .2f;
        break;
    case 7:
        f.split = .88f;
        f.vibrance = .28f;
        f.contrast = 1.12f;
        f.halation = .33f;
        f.blacks = .025f;
        break;
    case 8:
        f.bleach = .85f;
        f.saturation = .55f;
        f.grain = .045f;
        f.contrast = 1.08f;
        break;
    case 9:
        f.exposure = -1.35f;
        f.warmth = -.94f;
        f.tint = -.31f;
        f.saturation = .45f;
        f.gamma = .83f;
        break;
    case 10:
        f.warmth = .95f;
        f.highlights = -.12f;
        f.saturation = .76f;
        f.bleach = .28f;
        f.halation = .5f;
        break;
    case 11:
        f.tint = .38f;
        f.warmth = -.29f;
        f.vibrance = .45f;
        f.fade = .19f;
        f.gamma = .89f;
        break;
    case 12:
        f.tint = -.8f;
        f.vibrance = .63f;
        f.contrast = 1.26f;
        f.streak = .6f;
        f.bloom = .35f;
        break;
    case 13:
        f.gamma = 1.38f;
        f.saturation = .63f;
        f.highlights = -.1f;
        f.halation = .27f;
        break;
    case 14:
        f.hue = -22;
        f.warmth = .62f;
        f.vibrance = .37f;
        f.shadows = -.04f;
        break;
    case 15:
        f.blacks = .09f;
        f.saturation = .48f;
        f.warmth = .31f;
        f.grain = .07f;
        f.fade = .33f;
        break;
    case 16:
        f.split = -.91f;
        f.tint = .28f;
        f.contrast = 1.21f;
        f.grain = .06f;
        break;
    case 17:
        f.warmth = -.95f;
        f.exposure = -.62f;
        f.gamma = 1.12f;
        f.saturation = .42f;
        f.streak = .36f;
        break;
    case 18:
        f.blacks = .16f;
        f.contrast = .78f;
        f.bloom = .38f;
        f.saturation = .67f;
        f.warmth = -.16f;
        break;
    case 19:
        f.saturation = 0;
        f.split = .96f;
        f.warmth = .4f;
        f.fade = .4f;
        f.grain = .1f;
        break;
    case 20:
        f.saturation = 0;
        f.split = -.84f;
        f.contrast = 1.27f;
        f.warmth = -.78f;
        break;
    case 21:
        f.split = .64f;
        f.warmth = .71f;
        f.tint = -.39f;
        f.halation = .83f;
        f.streak = .28f;
        break;
    case 22:
        f.vibrance = .84f;
        f.sharp = .58f;
        f.gamma = .87f;
        f.contrast = 1.12f;
        break;
    case 23:
        f.bloom = .69f;
        f.halation = .43f;
        f.fringe = 1.35f;
        f.gamma = 1.18f;
        f.tint = -.18f;
        break;
    case 24:
        f.bleach = .4f;
        f.tint = .16f;
        f.warmth = -.52f;
        f.gamma = .8f;
        f.vignette = .52f;
        break;
    default:
        return;
    }
    g = f;
}
struct Shot {
    Pose p{};
    Grade grade{};
    float seconds = 3, hour = 12, rain = 0, snow = 0, cloud = 1, wind = 1, focalMm = 0;
    float fov = 0, focusDistance = 3, aperture = 8, bokeh = 3;
    bool nativeDof = false;
    int curve = 0, look = 0;
    bool spline = false;
    std::array<float, 4> handles{.25f, .1f, .25f, 1.f};
    std::string name = "01";
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Shot, p, grade, seconds, hour, rain, snow, cloud, wind, focalMm,
                                                curve, spline, handles, name, look, fov, focusDistance, aperture,
                                                bokeh, nativeDof)
struct Layer {
    bool image = false;
    std::string value = "Title";
    float start = 0, end = 5, x = .5f, y = .85f, size = .06f, opacity = 1;
    std::array<float, 3> color{1, 1, 1};
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Layer, image, value, start, end, x, y, size, opacity, color)
static float mix(float a, float b, float t) {
    return a + (b - a) * t;
}
// 姿态和光照跨越角度边界或午夜时使用较短方向。
// Follow the shorter arc for camera angles and time of day across midnight.
// 贝塞尔手柄控制时间与进度，先按横坐标反求参数，再对纵坐标取样。
// Bézier handles encode time and progress. Invert the horizontal coordinate before sampling the vertical one.
static float tween(const Shot& shot, float u) {
    if (u <= 0 || u >= 1)
        return std::clamp(u, 0.f, 1.f);
    switch (shot.curve) {
    case 1:
        return u;
    case 2:
        return u * u * u;
    case 3:
        return 1 - (1 - u) * (1 - u) * (1 - u);
    case 4:
        return .5f - .5f * cosf(3.14159265f * u);
    case 5:
        return u * u * u * (u * (6 * u - 15) + 10);
    case 6:
        return 0;
    case 7: {
        auto cubic = [](float t, float p, float q) {
            float a = 1 - t;
            return 3 * a * a * t * p + 3 * a * t * t * q + t * t * t;
        };
        auto& h = shot.handles;
        float lo = 0, hi = 1;
        for (int i = 0; i < 20; ++i) {
            float mid = (lo + hi) * .5f;
            if (cubic(mid, h[0], h[2]) < u)
                lo = mid;
            else
                hi = mid;
        }
        return cubic((lo + hi) * .5f, h[1], h[3]);
    }
    default:
        return u * u * (3 - 2 * u);
    }
}
static Shot blend(const Shot& a, const Shot& b, float t) {
    if (t >= 1)
        return b;
    t = tween(a, t);
    Shot r = a;
    if (a.look != b.look && t > 0)
        r.look = 0;
    auto lerp = [&](float x, float y) { return mix(x, y, t); };
    r.p = {lerp(a.p.x, b.p.x),         lerp(a.p.y, b.p.y),
           lerp(a.p.z, b.p.z),         a.p.yaw + std::remainder(b.p.yaw - a.p.yaw, 360.f) * t,
           lerp(a.p.pitch, b.p.pitch), a.p.roll + std::remainder(b.p.roll - a.p.roll, 360.f) * t};
    r.hour = fmodf(24 + a.hour + std::remainder(b.hour - a.hour, 24.f) * t, 24.f);
    r.rain = lerp(a.rain, b.rain);
    r.snow = lerp(a.snow, b.snow);
    r.wind = lerp(a.wind, b.wind);
    r.cloud = lerp(a.cloud, b.cloud);
    r.focalMm = (a.focalMm > 0 && b.focalMm > 0) ? lerp(a.focalMm, b.focalMm) : (t > 0 ? b.focalMm : a.focalMm);
    r.fov = a.fov && b.fov ? lerp(a.fov, b.fov) : a.fov;
    r.focusDistance = lerp(a.focusDistance, b.focusDistance);
    r.aperture = lerp(a.aperture, b.aperture);
    r.bokeh = lerp(a.bokeh, b.bokeh);
    static_assert(sizeof(Grade) == 28 * sizeof(float));
    auto av = std::bit_cast<std::array<float, sizeof(Grade) / sizeof(float)>>(a.grade);
    auto bv = std::bit_cast<std::array<float, sizeof(Grade) / sizeof(float)>>(b.grade);
    for (size_t i = 0; i < av.size(); i++)
        av[i] = lerp(av[i], bv[i]);
    r.grade = std::bit_cast<Grade>(av);
    return r;
}
struct Crop {
    float x, y, w, h;
};
// [GameCSS] gamecommon.css:137 .ui-scale-center-mid 按实际屏幕比例居中，保留完整画幅。
// [GameCSS] gamecommon.css:137 .ui-scale-center-mid center the complete frame on the physical display.
static Crop cinemaBounds(float display, float aspect) {
    float w = std::min(1.f, aspect / display);
    float h = std::min(1.f, display / aspect);
    return {(1 - w) * .5f, (1 - h) * .5f, w, h};
}
static Crop crop(const Grade& g, float source, float aspect) {
    float w = std::min(1.f, aspect / source) / g.zoom, h = std::min(1.f, source / aspect) / g.zoom;
    return {std::clamp(g.cx - w * .5f, 0.f, 1 - w), std::clamp(g.cy - h * .5f, 0.f, 1 - h), w, h};
}
struct Project {
    // 机位与关键帧按值独立保存，修改机位不会改写已经排好的镜头。
    // Copy saved views into independent keys so editing a view never rewrites a sequence.
    std::vector<Shot> views;
    std::vector<Shot> shots;
    std::vector<Layer> layers;
    Shot current;
    float speed = 1, playback = 1, ratio = 0, limit = 0, interval = 0;
    int source = 0, rate = 30, mbps = 32, codec = 0, format = 0, output = 2, resolution = 0;
    int guide = 0, container = 0;
    bool zebra = false, histogram = false, lookAt = false, hideCharacter = false, forceHdrVideo = false;
    float targetX = 0, targetY = 0, targetZ = 0;
    bool gameClicks = false;
    int sampling = 0;
    bool hdrMovie = true, shutter = false, lockShutter = false, cinema60 = false, freezeTake = false,
         pauseEditor = true;
    int sampleRate() const {
        constexpr int options[] = {0, 30, 60, 90, 120};
        return shutter ? outputRate() * 2 : options[std::clamp(sampling, 0, 4)];
    }
    int outputRate() const {
        return shutter ? (cinema60 ? 60 : 30) : rate;
    }
    bool audio = false, weather = false, clock = false, track = true;
    float length() const {
        float seconds = 0;
        for (size_t i = 1; i < shots.size(); i++)
            seconds += shots[i - 1].seconds;
        return seconds;
    }
    float duration() const {
        float t = length();
        for (const auto& layer : layers)
            t = std::max(t, layer.end);
        return t;
    }
    Shot at(float t) const {
        if (shots.empty())
            return current;
        for (size_t i = 1; i < shots.size(); i++) {
            auto& a = shots[i - 1];
            if (t < a.seconds) {
                float phase = std::max(0.f, t) / a.seconds;
                Shot out = blend(a, shots[i], phase);
                if (a.spline && shots.size() > 2) {
                    // Catmull-Rom 仅作用于相机位置。角度、光照与调色沿同一时间曲线插值。
                    // Apply Catmull-Rom to position only. Angles, lighting and grade use the same time curve.
                    float u = tween(a, phase);
                    auto component = [&](float Pose::* m) {
                        float p0 = shots[i > 1 ? i - 2 : 0].p.*m, p1 = a.p.*m, p2 = shots[i].p.*m,
                              p3 = shots[std::min(i + 1, shots.size() - 1)].p.*m;
                        return p1 + .5f * u *
                                        ((p2 - p0) +
                                         u * ((2 * p0 - 5 * p1 + 4 * p2 - p3) + u * (3 * (p1 - p2) + p3 - p0)));
                    };
                    out.p.x = component(&Pose::x);
                    out.p.y = component(&Pose::y);
                    out.p.z = component(&Pose::z);
                }
                return out;
            }
            t -= a.seconds;
        }
        return shots.back();
    }
    void validate() const {
        auto valid = [](const Shot& s) {
            for (auto v : std::bit_cast<std::array<float, 6>>(s.p))
                if (!std::isfinite(v) || fabsf(v) > 3000000)
                    return false;
            for (auto v : std::bit_cast<std::array<float, sizeof(Grade) / sizeof(float)>>(s.grade))
                if (!std::isfinite(v) || fabsf(v) > 360)
                    return false;
            if (s.look < 0 || s.look > 24 || s.grade.gamma <= 0 || s.grade.strength < 0 || s.grade.strength > 1 ||
                s.curve < 0 || s.curve > 7 || s.name.size() > 4096)
                return false;
            for (float v : s.handles)
                if (!std::isfinite(v) || v < 0 || v > 1)
                    return false;
            return s.seconds >= .05f && s.seconds <= 3600 && s.grade.zoom >= 1 && s.grade.zoom <= 16 &&
                   (s.focalMm >= 0 && s.focalMm <= 400) && s.fov >= 0 && s.fov <= 150 && s.focusDistance >= .01f &&
                   s.focusDistance <= 10000 && s.aperture >= .1f && s.aperture <= 64 && s.bokeh >= 0 &&
                   s.bokeh <= 32 && fabsf(s.p.pitch) <= 90 && s.hour >= 0 && s.hour <= 24;
        };
        if (sampling < 0 || sampling > 4 || guide < 0 || guide > 4 || container < 0 || container > 2 ||
            !std::isfinite(targetX) || !std::isfinite(targetY) || !std::isfinite(targetZ) || views.size() > 1024 ||
            shots.size() > 4096 || layers.size() > 128 || !valid(current) || speed < .05f || speed > 16 ||
            playback < .125f || playback > 1 || interval < 0 || interval > 3600 ||
            (ratio != 0 && (ratio < .1f || ratio > 10)) || resolution < 0 || resolution > 3 || output < 0 ||
            output > 2 || codec < 0 || codec > 3 || (rate != 24 && rate != 30 && rate != 60 && rate != 120) ||
            mbps < 1 || mbps > 400 || source < 0 || source > 2 || format < 0 || format > 6)
            throw std::runtime_error("Invalid project");
        for (auto& view : views)
            if (!valid(view))
                throw std::runtime_error("Invalid view");
        for (auto& s : shots)
            if (!valid(s))
                throw std::runtime_error("Invalid camera");
        for (auto& l : layers)
            if (l.size <= 0 || l.size > 2 || l.value.size() > 4096 || fabsf(l.x) > 2 || fabsf(l.y) > 2)
                throw std::runtime_error("Invalid layer");
    }
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Project, views, shots, layers, current, speed, playback, ratio,
                                                limit, interval, source, rate, mbps, codec, format, output,
                                                resolution, guide, container, zebra, histogram, lookAt,
                                                hideCharacter, forceHdrVideo, targetX, targetY, targetZ, audio,
                                                weather, clock, track, sampling, shutter, lockShutter, cinema60,
                                                freezeTake, pauseEditor, hdrMovie, gameClicks)
// 先验证并写入临时文件，完整关闭后才替换上次保存的项目。
// Validate and close the temporary file before replacing the last saved project.
static void saveProject(fs::path file, const Project& p) {
    p.validate();
    auto tmp = file;
    tmp += L".tmp";
    std::ofstream f(tmp);
    f.exceptions(std::ios::badbit | std::ios::failbit);
    f << Json(p).dump(2);
    f.close();
    if (!MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error("Save failed");
}
static Project loadProject(fs::path file) {
    if (fs::file_size(file) > 8 * 1024 * 1024)
        throw std::runtime_error("Project too large");
    auto doc = Json::parse(std::ifstream(file));
    auto p = doc.get<Project>();
    // 第一次迁移旧项目时使用纯场景，之后保留用户显式选择。
    // Start legacy projects with a clean scene once, then preserve explicit source choices.
    if (!doc.contains("gameClicks"))
        p.source = 0;
    if (p.output == 0)
        p.output = 2;
    p.validate();
    return p;
}
struct CustomLook {
    std::string name;
    Grade grade{};
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(CustomLook, name, grade)
static std::vector<CustomLook> loadLooks(const fs::path& file) {
    if (!fs::exists(file) || fs::file_size(file) > 2 * 1024 * 1024)
        return {};
    return Json::parse(std::ifstream(file)).get<std::vector<CustomLook>>();
}
static void saveLooks(const fs::path& file, const std::vector<CustomLook>& looks) {
    auto tmp = file;
    tmp += L".tmp";
    std::ofstream f(tmp);
    f.exceptions(std::ios::badbit | std::ios::failbit);
    f << Json(looks).dump(2);
    f.close();
    if (!MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error("Save failed");
}
static std::vector<std::string> listProjects(const fs::path& dir) {
    std::vector<std::string> names{"default"};
    std::error_code ec;
    if (!fs::exists(dir, ec))
        return names;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (entry.is_regular_file() && entry.path().extension() == L".json") {
            const auto u8 = entry.path().stem().u8string();
            std::string stem(reinterpret_cast<const char*>(u8.data()), u8.size());
            if (!stem.empty() && stem != "default")
                names.push_back(std::move(stem));
        }
    }
    std::sort(names.begin() + 1, names.end());
    return names;
}