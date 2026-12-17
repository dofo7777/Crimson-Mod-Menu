#include "test_surface.h"
#include "test_api_access.h"
#include "crimson_mod_menu.hpp"
#include "rendering/cmm_native_text.h"
#include <fstream>
#include <iterator>
// 图表扩展：环形缓冲、自动缩放、非有限值处理、导出校验、推送不增加注册表版本，以及真实菜单帧绘制
// Chart extension: ring buffers, auto-scaling, non-finite handling, export validation, pushes leaving the registry revision unchanged, and real menu-frame rendering
#include "crimson_mod_menu_api.h"
#include "mod_discovery/cmm_charts.h"
#include "mod_discovery/cmm_registry.h"
#include "overlay/cmm_overlay_renderer.h"
#include "overlay/cmm_overlay_input.h"
#include "overlay/cmm_overlay_assets.h"
#include "bridge/cmm_i18n.h"

#include <wincodec.h>
#include <wrl/client.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <thread>
#include <vector>

namespace {

#define CHART_CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "Chart check failed at %d: %s\n", __LINE__, #condition); return 1; } } while (false)

constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
constexpr float kInf = std::numeric_limits<float>::infinity();

int TestChartLogic() {
    // 仅在测试中使用已安装字体的字节，覆盖双向顺序与非空 FreeType 字形。
    // Read installed font bytes only in the test to verify bidi ordering and nonempty FreeType coverage.
    wchar_t windowsPath[MAX_PATH]{};
    const UINT pathLength = GetWindowsDirectoryW(windowsPath, MAX_PATH);
    CHART_CHECK(pathLength && pathLength < MAX_PATH);
    std::ifstream fontFile(std::filesystem::path(windowsPath) / "Fonts" / "segoeui.ttf", std::ios::binary);
    CHART_CHECK(fontFile.is_open());
    std::vector<std::uint8_t> fontBytes((std::istreambuf_iterator<char>(fontFile)), {});
    auto font = cmm::rendering::NativeFont::Open(std::move(fontBytes));
    CHART_CHECK(font);
    std::vector<cmm::rendering::PositionedGlyph> glyphs;
    CHART_CHECK(font->ShapeLine("A \xd7\x90\xd7\x91 B", 18.f, glyphs));
    CHART_CHECK(glyphs.size() == 6 && glyphs[2].cluster == 4 && glyphs[3].cluster == 2);
    CHART_CHECK(glyphs[2].index != 0 && glyphs[3].index != 0 && glyphs[2].x < glyphs[3].x);
    cmm::rendering::GlyphMask maskGlyph;
    CHART_CHECK(font->Rasterize(glyphs[0].index, 18.f, maskGlyph));
    CHART_CHECK(maskGlyph.width && maskGlyph.height &&
        std::any_of(maskGlyph.coverage.begin(), maskGlyph.coverage.end(), [](auto coverage) { return coverage > 100; }));
    CHART_CHECK(!font->Rasterize(glyphs[0].index, kNaN, maskGlyph));
    CHART_CHECK(!font->ShapeLine("first\nsecond", 18.f, glyphs));
    crimson::Surface canvas(8,8), mask(2,2);
    const crimson::Vertex quad[]{{{0,0},{255,255,255,128},{0,0}},{{8,0},{255,255,255,128},{1,0}},
                                 {{8,8},{255,255,255,128},{1,1}},{{0,8},{255,255,255,128},{0,1}}};
    uint32_t triangles[]{0,1,2,3,2,0};
    mask.Clear({0,255,0,255});
    CHART_CHECK(canvas.Mesh(quad,4,triangles,6,&mask));
    for (int i=0;i<64;++i) CHART_CHECK(canvas.Data()[4*i+1]==128 && canvas.Data()[4*i+3]==128);
    triangles[5]=4;
    CHART_CHECK(!canvas.Mesh(quad,4,triangles,6) && canvas.Data()[3]==128);
    crimson::DrawList curves;
    const crimson::Paint pen{{255,255,255,255},1};
    curves.Arc({4,4},3,0,3.14f,pen,8);
    curves.Bezier({0,0},{2,4},{4,0},pen,4);
    curves.Bezier({0,0},{2,4},{4,4},{6,0},pen,6);
    CHART_CHECK(curves.Size()==18);
    const crimson::Client disconnected;
    CHART_CHECK(!disconnected.Submit(curves) && curves.Size()==18);
    canvas.Clear({255,0,0,255});
    mask.Clear({0,0,255,255});
    canvas.Layer(mask, 1, 1, crimson::Blend::DstOut);
    CHART_CHECK(canvas.Data()[3] == 255 && canvas.Data()[39] == 0);
    canvas.Layer(mask, 1, 1, crimson::Blend::SrcIn);
    CHART_CHECK(canvas.Data()[39] == 0);
    canvas.Layer(mask, 0, 0, crimson::Blend::Screen);
    CHART_CHECK(canvas.Data()[0] == 255 && canvas.Data()[2] == 255);
    canvas.Layer(mask, 0, 0, crimson::Blend::Multiply);
    CHART_CHECK(canvas.Data()[0] == 255 && canvas.Data()[2] == 0);
    canvas.Pattern(mask);
    CHART_CHECK(canvas.Data()[252] == 255);
    canvas.Clear();
    canvas.GradientRect(crimson::Gradient::Linear, {255,0,0,255}, {0,0,255,255}, 0,0,8,0);
    CHART_CHECK(canvas.Data()[2] > canvas.Data()[0] && canvas.Data()[28] > canvas.Data()[30]);
    canvas.ColorMatrix({0,0,1,0,0, 0,1,0,0,0, 1,0,0,0,0, 0,0,0,1,0});
    CHART_CHECK(canvas.Data()[0] > canvas.Data()[2]);
    mask.Clear();
    mask.BackdropBlur(canvas, 0, 0, 1);
    CHART_CHECK(mask.Data()[3] == 255);
    canvas.Clear();
    canvas.Layer(mask, 3, 3);
    canvas.DropShadow(1,1,1,{0,0,0,255});
    CHART_CHECK(canvas.Data()[183] > 0 && canvas.Image(0,0,8,8).byte_count == 256);
    using namespace cmm;
    // 环形缓冲：写满后覆盖最旧值，非有限值保存为缺口，容量夹紧到 1..512。
    // Ring buffer: overwrite the oldest once full, store non-finite values as gaps, clamp capacity to 1..512.
    ChartRing ring(3);
    for (const float v : {1.0f, 2.0f, 3.0f, 4.0f}) ring.Push(v);
    std::vector<float> out;
    ring.CopyTo(out);
    CHART_CHECK(out.size() == 3 && out[0] == 2.0f && out[1] == 3.0f && out[2] == 4.0f);
    ring.Push(kInf);
    ring.CopyTo(out);
    CHART_CHECK(out.size() == 3 && out[0] == 3.0f && out[1] == 4.0f && std::isnan(out[2]));
    CHART_CHECK(ChartRing(0).Capacity() == 1 && ChartRing(100000).Capacity() == CRIMSON_CHART_MAX_POINTS);
    ChartRing partial(8);
    partial.Push(7.0f);
    partial.CopyTo(out);
    CHART_CHECK(partial.Count() == 1 && out.size() == 1 && out[0] == 7.0f);

    // 自动缩放跳过 NaN/inf，并留出余量。
    // Auto-scaling skips NaN/inf and adds padding.
    auto range = ComputeChartRange({{1.0f, kNaN, 3.0f, kInf, -kInf}}, 0, 0, 0, false);
    CHART_CHECK(range.valid && range.lo < 1.0 && range.lo > 0.5 && range.hi > 3.0 && range.hi < 3.5);
    range = ComputeChartRange({{27.3f, kNaN, 28.7f}}, CRIMSON_CHART_SPLIT_SERIES, 0, 0, false);
    CHART_CHECK(range.valid && range.lo == 27 && range.hi == 29);
    range = ComputeChartRange({{27.3f, 28.7f}}, CRIMSON_CHART_SPLIT_SERIES |
        CRIMSON_CHART_FIXED_Y_MIN | CRIMSON_CHART_FIXED_Y_MAX, 0, 100, false);
    CHART_CHECK(range.valid && range.lo == 0 && range.hi == 100);
    ChartSnapshot narrow;
    narrow.flags = CRIMSON_CHART_SPLIT_SERIES;
    narrow.value_format = "%.1f GiB";
    narrow.series.resize(1);
    narrow.series[0].values = {27.011f, 27.012f};
    range = ComputeChartRange(narrow);
    CHART_CHECK(range.valid && FormatChartValue(range.lo, narrow.value_format) == "27.0 GiB");
    CHART_CHECK(FormatChartValue(range.hi, narrow.value_format) == "27.1 GiB");
    // 常量序列居中。
    // A constant series is centered.
    range = ComputeChartRange({{5.0f, 5.0f, 5.0f}}, 0, 0, 0, false);
    CHART_CHECK(range.valid && range.lo < 5.0 && range.hi > 5.0 && std::fabs((range.lo + range.hi) * 0.5 - 5.0) < 1e-9);
    range = ComputeChartRange({{0.0f}}, 0, 0, 0, false);
    CHART_CHECK(range.valid && range.lo == -1.0 && range.hi == 1.0);
    // 无数据：未完全固定的范围无效；完全固定时使用固定值。
    // No data: an incompletely fixed range is invalid; a fully fixed one uses the fixed bounds.
    CHART_CHECK(!ComputeChartRange({{}, {kNaN, kInf}}, 0, 0, 0, false).valid);
    CHART_CHECK(!ComputeChartRange({{}}, CRIMSON_CHART_FIXED_Y_MIN, 0, 0, false).valid);
    range = ComputeChartRange({{}}, CRIMSON_CHART_FIXED_Y_MIN | CRIMSON_CHART_FIXED_Y_MAX, 0, 100, false);
    CHART_CHECK(range.valid && range.lo == 0 && range.hi == 100);
    // 单侧固定边界，另一侧自动。
    // One fixed bound with the other automatic.
    range = ComputeChartRange({{10.0f, 20.0f}}, CRIMSON_CHART_FIXED_Y_MIN, 0, 0, false);
    CHART_CHECK(range.valid && range.lo == 0 && range.hi > 20.0);
    range = ComputeChartRange({{50.0f}}, CRIMSON_CHART_FIXED_Y_MIN, 100, 0, false);
    CHART_CHECK(range.valid && range.lo == 100 && range.hi > 100);
    range = ComputeChartRange({{50.0f}}, CRIMSON_CHART_FIXED_Y_MAX, 0, 10, false);
    CHART_CHECK(range.valid && range.hi == 10 && range.lo < 10);
    // 超大值以双精度计算，不溢出为无穷。
    // Huge values are computed in double precision and never overflow to infinity.
    range = ComputeChartRange({{-3.0e38f, 3.0e38f}, {3.4e38f}}, 0, 0, 0, false);
    CHART_CHECK(range.valid && std::isfinite(range.lo) && std::isfinite(range.hi) && range.lo < -3.0e38 && range.hi > 3.4e38);
    // 柱状图包含零基线。
    // Bar charts include the zero baseline.
    range = ComputeChartRange({{10.0f, 20.0f}}, 0, 0, 0, true);
    CHART_CHECK(range.valid && range.lo == 0 && range.hi > 20.0);
    range = ComputeChartRange({{-10.0f, -20.0f}}, 0, 0, 0, true);
    CHART_CHECK(range.valid && range.hi == 0 && range.lo < -20.0);

    CHART_CHECK(FormatChartValue(12.34, "%.1f ms") == "12.3 ms");
    CHART_CHECK(FormatChartValue(50, "%.0f%%") == "50%");
    CHART_CHECK(FormatChartValue(std::numeric_limits<double>::quiet_NaN(), "") == "--");
    CHART_CHECK(FormatChartValue(1234.5, "") == "1234" || FormatChartValue(1234.5, "") == "1235");
    CHART_CHECK(FormatChartValue(3.14159, "") == "3.14");
    CHART_CHECK(FormatChartValue(1e30, "") == "1e+30");
    CHART_CHECK(FormatChartValue(3.4e38, "%.1f").size() < 96);
    CHART_CHECK(FormatChartValue(3.5, "%n") == "3.50");

    // 描述校验。
    // Descriptor validation.
    const float values[]{1, 2, 3};
    CrimsonChartSeries series{"a", values, 3, 0, {0, 0, 0, 0}, 0};
    CrimsonChart chart{};
    chart.struct_size = sizeof(chart);
    chart.series = &series;
    chart.series_count = 1;
    CHART_CHECK(ChartStore::Validate(chart));
    CrimsonChartSeries panels[]{series, series, series, series};
    CrimsonChart split = chart;
    split.series = panels;
    split.series_count = 4;
    split.flags = CRIMSON_CHART_SPLIT_SERIES;
    CHART_CHECK(ChartStore::Validate(split));
    const auto rejects = [&](auto mutate) { CrimsonChart copy = chart; CrimsonChartSeries s = series; copy.series = &s; mutate(copy, s); return !ChartStore::Validate(copy); };
    CHART_CHECK(rejects([](CrimsonChart& c, CrimsonChartSeries&) { c.struct_size -= 4; }));
    CHART_CHECK(rejects([](CrimsonChart& c, CrimsonChartSeries&) { c.reserved=1; }));
    CHART_CHECK(rejects([](CrimsonChart&, CrimsonChartSeries& s) { s.reserved=1; }));
    CHART_CHECK(rejects([](CrimsonChart&, CrimsonChartSeries& s) { s.label="\xC3\x28"; }));
    CHART_CHECK(rejects([](CrimsonChart& c, CrimsonChartSeries&) { c.kind = 3; }));
    CHART_CHECK(rejects([](CrimsonChart& c, CrimsonChartSeries&) { c.flags = 8; }));
    CHART_CHECK(rejects([](CrimsonChart& c, CrimsonChartSeries&) { c.series_count = 0; }));
    CHART_CHECK(rejects([](CrimsonChart& c, CrimsonChartSeries&) { c.series_count = CRIMSON_CHART_MAX_SERIES + 1; }));
    CHART_CHECK(rejects([](CrimsonChart& c, CrimsonChartSeries&) { c.series = nullptr; }));
    CHART_CHECK(rejects([](CrimsonChart& c, CrimsonChartSeries&) { c.height_rows = CRIMSON_CHART_MAX_HEIGHT_ROWS + 1; }));
    CHART_CHECK(rejects([](CrimsonChart& c, CrimsonChartSeries&) { c.value_format = "%d"; }));
    CHART_CHECK(rejects([](CrimsonChart& c, CrimsonChartSeries&) { c.value_format = "%s"; }));
    CHART_CHECK(rejects([](CrimsonChart& c, CrimsonChartSeries&) { c.value_format = "%.1f / %.1f"; }));
    CHART_CHECK(rejects([](CrimsonChart& c, CrimsonChartSeries&) { c.flags = CRIMSON_CHART_FIXED_Y_MIN; c.y_min = kNaN; }));
    CHART_CHECK(rejects([](CrimsonChart& c, CrimsonChartSeries&) { c.flags = CRIMSON_CHART_FIXED_Y_MAX; c.y_max = kInf; }));
    CHART_CHECK(rejects([](CrimsonChart& c, CrimsonChartSeries&) { c.flags = CRIMSON_CHART_FIXED_Y_MIN | CRIMSON_CHART_FIXED_Y_MAX; c.y_min = 5; c.y_max = 5; }));
    CHART_CHECK(rejects([](CrimsonChart&, CrimsonChartSeries& s) { s.capacity = CRIMSON_CHART_MAX_POINTS + 1; }));
    CHART_CHECK(rejects([](CrimsonChart&, CrimsonChartSeries& s) { s.values = nullptr; }));
    CHART_CHECK(!rejects([](CrimsonChart&, CrimsonChartSeries& s) { s.values = nullptr; s.value_count = 0; }));
    CHART_CHECK(!rejects([](CrimsonChart& c, CrimsonChartSeries&) { c.value_format = "%.1f ms"; c.kind = CRIMSON_CHART_BARS; }));
    std::printf("[PASS] ChartRingScaleAndValidation\n");
    return 0;
}

// 测试模组：一个页签，若干长文本占位行（旧宿主显示说明文本）。
// Test mod: one tab with several long-text placeholder rows (older hosts show the description text).
constexpr const char* kModId = "test_chart_control";

int GetTabs(const char*, CrimsonModTabList* out, void*) {
    static CrimsonModTabDescriptor tab{"perf", "Performance"};
    *out = {&tab, 1};
    return 1;
}

int GetTabContent(const char*, const char*, CrimsonModTabContent* out, void*) {
    static CrimsonModSettingItem items[5]{};
    const auto text = [](CrimsonModSettingItem& item, const char* key, const char* title, const char* fallback) {
        item.key = key; item.title = title; item.description = fallback; item.control_type = CRIMSON_CONTROL_LONG_TEXT;
    };
    text(items[0], "frame", "Frame time", "Frame time: CPU 6.1 ms, GPU 8.4 ms");
    text(items[1], "ping", "Ping per second", "Ping: 42 ms");
    text(items[2], "fps", "FPS", "FPS: 118");
    text(items[3], "memory", "Working set", "Memory: 2.4 GB");
    text(items[4], "empty", "Waiting for samples", "No samples yet");
    static CrimsonModSection sections[2]{{"timing", "Timing", items, 3}, {"memory", "Memory", items + 3, 2}};
    const bool preview = std::getenv("CMM_DUMP_DIAGNOSTICS") != nullptr;
    if (preview) sections[0] = {"timing", "Diagnostics", items, 3};
    *out = {sections, preview ? 1u : 2u};
    return 1;
}

bool SavePng(IWICImagingFactory* wic, IWICBitmap* bitmap, const std::filesystem::path& path) {
    using Microsoft::WRL::ComPtr;
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    UINT w = 0, h = 0;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppPBGRA;
    return SUCCEEDED(bitmap->GetSize(&w, &h)) && SUCCEEDED(wic->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
        SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
        SUCCEEDED(frame->SetSize(w, h)) && SUCCEEDED(frame->SetPixelFormat(&format)) &&
        SUCCEEDED(frame->WriteSource(bitmap, nullptr)) && SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
}

int TestChartRegistryAndRendering() {
    using namespace cmm;
    using Microsoft::WRL::ComPtr;
    auto& registry = ModRegistry::Instance();
    registry.Clear();
    const float seed[]{1, 2, 3};
    CrimsonChartSeries one{"value", seed, 3, 16, {0, 0, 0, 0}, 0};
    CrimsonChart chart{};
    chart.struct_size = sizeof(chart);
    chart.series = &one;
    chart.series_count = 1;
    // 未注册的模组被拒绝。
    // An unregistered mod is rejected.
    CHART_CHECK(!TestApi().set_item_chart(kModId, "perf", "frame", &chart));
    CHART_CHECK(!TestApi().push_chart_sample(kModId, "perf", "frame", 0, 1.0f));
    CHART_CHECK(!TestApi().set_item_chart(nullptr, "perf", "frame", &chart));

    CrimsonModRegistration registration{};
    registration.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    registration.struct_size = sizeof(registration);
    registration.mod_id = kModId;
    registration.fallback_name = "Chart control";
    registration.get_tabs = GetTabs;
    registration.get_tab_content = GetTabContent;
    CHART_CHECK(registry.RegisterMod(&registration));
    struct RegistryScope { ModRegistry& registry; ~RegistryScope() { registry.UnregisterMod(kModId); } } scope{registry};

    // 新建图表增加版本（行高与存在性变化）；同高度替换与推送采样都不增加版本。
    // Creating a chart bumps the revision (height and presence change); same-height replacement and sample pushes do not.
    auto revision = registry.GetRevision();
    CHART_CHECK(TestApi().set_item_chart(kModId, "perf", "frame", &chart));
    CHART_CHECK(registry.GetRevision() > revision);
    revision = registry.GetRevision();
    CHART_CHECK(TestApi().set_item_chart(kModId, "perf", "frame", &chart));
    CHART_CHECK(registry.GetRevision() == revision);
    for (int i = 0; i < 1000; ++i) CHART_CHECK(TestApi().push_chart_sample(kModId, "perf", "frame", 0, static_cast<float>(i)));
    CHART_CHECK(TestApi().push_chart_sample(kModId, "perf", "frame", 0, kNaN));
    CHART_CHECK(registry.GetRevision() == revision);
    CHART_CHECK(!TestApi().push_chart_sample(kModId, "perf", "frame", 1, 1.0f));
    CHART_CHECK(!TestApi().push_chart_sample(kModId, "perf", "other", 0, 1.0f));
    auto entry = ChartStore::Instance().Find(kModId, "perf", "frame");
    CHART_CHECK(entry && entry->HeightRows() == CRIMSON_CHART_DEFAULT_HEIGHT_ROWS);
    ChartSnapshot snapshot;
    entry->Snapshot(snapshot);
    CHART_CHECK(snapshot.series.size() == 1 && snapshot.series[0].capacity == 16 && snapshot.series[0].values.size() == 16);
    CHART_CHECK(snapshot.series[0].values[14] == 999.0f && std::isnan(snapshot.series[0].values[15]));
    // 无效描述被拒绝并保留原图表。
    // An invalid descriptor is rejected and the previous chart is retained.
    chart.kind = 7;
    CHART_CHECK(!TestApi().set_item_chart(kModId, "perf", "frame", &chart));
    chart.kind = CRIMSON_CHART_LINE;
    CHART_CHECK(ChartStore::Instance().Find(kModId, "perf", "frame") == entry);
    // 高度变化增加版本；空指针移除并增加版本。
    // A height change bumps the revision; null removes the chart and bumps it as well.
    chart.height_rows = 2;
    CHART_CHECK(TestApi().set_item_chart(kModId, "perf", "frame", &chart) && registry.GetRevision() > revision);
    revision = registry.GetRevision();
    CHART_CHECK(TestApi().set_item_chart(kModId, "perf", "frame", nullptr) && registry.GetRevision() > revision);
    CHART_CHECK(!ChartStore::Instance().Find(kModId, "perf", "frame"));
    CHART_CHECK(!TestApi().push_chart_sample(kModId, "perf", "frame", 0, 1.0f));

    // 并发推送与快照读取。
    // Concurrent pushes and snapshot reads.
    chart.height_rows = 0;
    CHART_CHECK(TestApi().set_item_chart(kModId, "perf", "frame", &chart));
    std::atomic<bool> stop{false};
    std::atomic<int> pushed{0};
    std::thread producer([&] {
        while (!stop.load()) if (TestApi().push_chart_sample(kModId, "perf", "frame", 0, static_cast<float>(pushed.load()))) ++pushed;
    });
    const auto started = GetTickCount64();
    for (int i = 0; i < 2000 || (pushed.load() < 1000 && GetTickCount64() - started < 5000); ++i) {
        const auto live = ChartStore::Instance().Find(kModId, "perf", "frame");
        CHART_CHECK(live);
        live->Snapshot(snapshot);
        CHART_CHECK(snapshot.series.size() == 1 && snapshot.series[0].values.size() <= 16);
    }
    stop = true;
    producer.join();
    CHART_CHECK(pushed.load() > 0 && registry.GetRevision() > revision);
    // 布局读取与配置替换并发时，行高始终为完整有效值，快照仍安全。
    // Concurrent layout reads and configuration replacement keep heights valid and snapshots safe.
    const auto changing=ChartStore::Instance().Find(kModId,"perf","frame");
    std::atomic<bool> invalidHeight{false};
    std::jthread layoutReader([&](std::stop_token token) {
        while (!token.stop_requested()) {
            const auto height=changing->HeightRows();
            if (!height || height>CRIMSON_CHART_MAX_HEIGHT_ROWS) invalidHeight=true;
            ChartSnapshot view;
            changing->Snapshot(view);
            const auto scale=ComputeChartRange(view);
            if (scale.valid && !(scale.hi>scale.lo)) invalidHeight=true;
        }
    });
    for (unsigned i=0;i<200;++i) {
        chart.height_rows=1+i%CRIMSON_CHART_MAX_HEIGHT_ROWS;
        CHART_CHECK(TestApi().set_item_chart(kModId,"perf","frame",&chart));
    }
    layoutReader.request_stop(); layoutReader.join();
    CHART_CHECK(!invalidHeight);
    revision = registry.GetRevision();

    // 实际页面：双序列折线、柱状图、单行迷你走势图、带缺口的面积图与空图表。
    // A real page: a two-series line chart, a bar chart, a one-row sparkline, an area chart with a gap and an empty chart.
    std::vector<float> cpu, gpu, ping, fps, memory;
    for (int i = 0; i < 120; ++i) {
        cpu.push_back(6.0f + 1.2f * std::sin(i * 0.21f) + (i % 17 == 0 ? 3.5f : 0.0f));
        gpu.push_back(8.2f + 0.9f * std::sin(i * 0.13f + 1.0f));
        fps.push_back(118.0f + 6.0f * std::sin(i * 0.3f));
    }
    for (int i = 0; i < 40; ++i) ping.push_back(38.0f + 12.0f * std::fabs(std::sin(i * 0.47f)) + (i == 31 ? 45.0f : 0.0f));
    for (int i = 0; i < 90; ++i) memory.push_back(i >= 50 && i < 56 ? kNaN : 2.1f + i * 0.004f + 0.05f * std::sin(i * 0.5f));
    CrimsonChartSeries frameSeries[2]{{"CPU", cpu.data(), 120, 120, {0, 0, 0, 0}, 0}, {"GPU", gpu.data(), 120, 120, {0, 0, 0, 0}, 0}};
    CrimsonChart frame{sizeof(CrimsonChart), CRIMSON_CHART_LINE, CRIMSON_CHART_FIXED_Y_MIN, 3, 0.0f, 0.0f, "%.1f ms", frameSeries, 2, 0};
    CrimsonChartSeries pingSeries{"Ping", ping.data(), 40, 40, {0, 0, 0, 0}, 0};
    CrimsonChart pingChart{sizeof(CrimsonChart), CRIMSON_CHART_BARS, 0, 3, 0.0f, 0.0f, "%.0f ms", &pingSeries, 1, 0};
    CrimsonChartSeries fpsSeries{"FPS", fps.data(), 120, 120, {0, 0, 0, 0}, 0};
    CrimsonChart fpsChart{sizeof(CrimsonChart), CRIMSON_CHART_LINE, 0, 1, 0.0f, 0.0f, "%.0f", &fpsSeries, 1, 0};
    CrimsonChartSeries memorySeries{"Memory", memory.data(), 90, 90, {0, 0, 0, 0}, 0};
    CrimsonChartSeries memoryPanels[]{memorySeries, frameSeries[0], frameSeries[1], pingSeries};
    CrimsonChart memoryChart{sizeof(CrimsonChart), CRIMSON_CHART_AREA, CRIMSON_CHART_SPLIT_SERIES, 2, 0.0f, 0.0f, "%.2f GB", memoryPanels, 4, 0};
    CrimsonChartSeries emptySeries{"", nullptr, 0, 60, {0, 0, 0, 0}, 0};
    CrimsonChart emptyChart{sizeof(CrimsonChart), CRIMSON_CHART_LINE, 0, 1, 0.0f, 0.0f, nullptr, &emptySeries, 1, 0};
    CHART_CHECK(TestApi().set_item_chart(kModId, "perf", "frame", &frame));
    CHART_CHECK(TestApi().set_item_chart(kModId, "perf", "ping", &pingChart));
    CHART_CHECK(TestApi().set_item_chart(kModId, "perf", "fps", &fpsChart));
    CHART_CHECK(TestApi().set_item_chart(kModId, "perf", "memory", &memoryChart));
    CHART_CHECK(TestApi().set_item_chart(kModId, "perf", "empty", &emptyChart));

    CHART_CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
    struct ComScope { ~ComScope() { CoUninitialize(); } } comScope;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> bitmap;
    cmm::test::TestSurface target;
    constexpr UINT kW = 1920, kH = 1080;
    CHART_CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))));
    CHART_CHECK(SUCCEEDED(wic->CreateBitmap(kW, kH, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)));
    CHART_CHECK(target.Bind(bitmap.Get()));

    auto& renderer = OverlayRenderer::Instance();
    auto& input = OverlayInput::Instance();
    CHART_CHECK(renderer.Initialize(GetModuleHandleW(nullptr)));
    struct RendererScope { OverlayRenderer& r; ~RendererScope() { r.Release(); OverlayAssets::Instance().ReleaseResources(); } } rendererScope{renderer};
    I18nManager::Instance().SetActiveLanguage("eng");
    renderer.NotifyOpened();
    renderer.ReturnToModList();
    input.Reset();
    const auto render = [&](int frames) {
        bool ok = true;
        for (int i = 0; i < frames; ++i) {
            target.BeginDraw();
            target.Clear(cmm::gfx::MakeColor(0.08f, 0.07f, 0.06f, 1.0f));
            ok = renderer.RenderFrame(&target, static_cast<float>(kW), static_cast<float>(kH), "eng") && ok;
            ok = SUCCEEDED(target.EndDraw()) && ok;
            Sleep(10);
        }
        return ok;
    };
    CHART_CHECK(render(3));
    input.HandleWin32Message(nullptr, WM_KEYDOWN, VK_RETURN, 0);
    input.HandleWin32Message(nullptr, WM_KEYUP, VK_RETURN, 0);
    CHART_CHECK(render(40));
    CHART_CHECK(renderer.IsInDetail());

    const auto& model = renderer.Controller().GetModelForTests();
    const auto findRow = [&](const char* key) -> const ui::DisplayRow* {
        for (const auto& row : model.rows) if (row.item.key == key && row.kind == ui::RowKind::LongText) return &row;
        return nullptr;
    };
    const auto* frameRow = findRow("frame");
    const auto* fpsRow = findRow("fps");
    CHART_CHECK(frameRow && frameRow->chart && fpsRow && fpsRow->chart);
    CHART_CHECK(frameRow->row_height == 3 * ui::Layout::kRowHeight + 2 * ui::Layout::kRowGap);
    CHART_CHECK(fpsRow->row_height == ui::Layout::kRowHeight);
    CHART_CHECK(frameRow->bounds.bottom > frameRow->bounds.top);

    // 推送采样只重绘，不触发重建；同一行对象继续引用同一图表。
    // Pushing samples only redraws without a rebuild; the same row keeps referencing the same chart.
    revision = registry.GetRevision();
    const auto* chartBefore = frameRow->chart.get();
    for (int i = 0; i < 30; ++i) {
        CHART_CHECK(TestApi().push_chart_sample(kModId, "perf", "frame", 0, 6.0f + 0.1f * i));
        CHART_CHECK(TestApi().push_chart_sample(kModId, "perf", "frame", 1, 8.0f));
    }
    CHART_CHECK(render(2));
    CHART_CHECK(registry.GetRevision() == revision && findRow("frame")->chart.get() == chartBefore);

    std::vector<BYTE> withChart(kW * kH * 4), withoutChart(withChart.size());
    CHART_CHECK(SUCCEEDED(bitmap->CopyPixels(nullptr, kW * 4, static_cast<UINT>(withChart.size()), withChart.data())));
    const auto shot = std::getenv("CMM_DUMP_CHART");
    if (shot && *shot) {
        CHART_CHECK(SavePng(wic.Get(), bitmap.Get(), std::filesystem::path(shot)));
        std::printf("[INFO] chart frame saved to %s\n", shot);
    }
    // 移除图表后该行回到长文本绘制，像素必然不同。
    // Removing the chart returns the row to long-text drawing, so its pixels must differ.
    const cmm::gfx::Rect bounds = findRow("ping")->bounds;
    CHART_CHECK(TestApi().set_item_chart(kModId, "perf", "ping", nullptr));
    CHART_CHECK(render(3));
    CHART_CHECK(!findRow("ping")->chart);
    CHART_CHECK(SUCCEEDED(bitmap->CopyPixels(nullptr, kW * 4, static_cast<UINT>(withoutChart.size()), withoutChart.data())));
    std::size_t differing = 0;
    for (int y = static_cast<int>(bounds.top) + 50; y < static_cast<int>(bounds.bottom) - 4 && y < static_cast<int>(kH); ++y)
        for (int x = static_cast<int>(bounds.left) + 30; x < static_cast<int>(bounds.right) - 30; ++x)
            differing += withChart[(y * kW + x) * 4 + 1] != withoutChart[(y * kW + x) * 4 + 1];
    CHART_CHECK(differing > 500);

    // 使用生产菜单渲染器和固定采样输出四列诊断页，避免把测试数值当成实机数据。
    // Use the production menu renderer and deterministic samples for a four-column diagnostic preview.
    if (const auto* path = std::getenv("CMM_DUMP_DIAGNOSTICS"); path && *path) {
        constexpr const char* names[8]{"RAM","VRAM","Game RAM","Game VRAM","CPU","GPU","Game CPU","Game GPU"};
        constexpr float baseline[8]{28,10,12,7,48,88,26,76};
        float samples[8][120]{};
        CrimsonChartSeries lines[8]{};
        for (int k=0; k<8; ++k) {
            for (int i=0; i<120; ++i) {
                const float t = static_cast<float>(i);
                samples[k][i] = baseline[k] + (k<4 ? .5f : 5.f) *
                    (std::sin(t*.15f+k) + .4f*std::cos(t*.53f-k) + .2f*std::sin(t*1.75f) + (i>65 ? .4f : 0.f));
            }
            lines[k] = {names[k],samples[k],120,120,{},0};
        }
        CrimsonChart panels{sizeof(CrimsonChart),CRIMSON_CHART_LINE,CRIMSON_CHART_SPLIT_SERIES,
                            4,0,100,"%.1f GiB",lines,4,0};
        CHART_CHECK(TestApi().set_item_chart(kModId,"perf","frame",&panels));
        panels.series = lines+4;
        panels.flags |= CRIMSON_CHART_FIXED_Y_MIN | CRIMSON_CHART_FIXED_Y_MAX;
        panels.value_format = "%.0f%%";
        CHART_CHECK(TestApi().set_item_chart(kModId,"perf","ping",&panels));
        fpsChart.height_rows = 3;
        fpsChart.flags = CRIMSON_CHART_FIXED_Y_MIN;
        CHART_CHECK(TestApi().set_item_chart(kModId,"perf","fps",&fpsChart));
        CHART_CHECK(render(24));
        CHART_CHECK(SavePng(wic.Get(), bitmap.Get(), std::filesystem::path(path)));
    }
    // 注销清除全部图表。
    // Unregistering clears every chart.
    CHART_CHECK(registry.UnregisterMod(kModId));
    CHART_CHECK(!ChartStore::Instance().Find(kModId, "perf", "frame"));
    CHART_CHECK(!TestApi().push_chart_sample(kModId, "perf", "frame", 0, 1.0f));
    input.Reset();
    std::printf("[PASS] ChartRegistryAndRendering\n");
    return 0;
}

#undef CHART_CHECK

} // namespace

int TestChartControl() {
    if (TestChartLogic() != 0) return 1;
    if (TestChartRegistryAndRendering() != 0) return 1;
    std::printf("[PASS] TestChartControl\n");
    return 0;
}
