#include "canvas.h"
#include "bridge/cmm_i18n.h"
#include "overlay/cmm_font_loader.h"
#include "overlay/ui/cmm_ui_controller.h"
#include "test_api_access.h"
#include "test_gfx_record.h"

// 离屏工具使用同一套页面回调、宿主模型和 GPU 绘制器，背景仅从用户指定的本地图片读取。
// The offline tool uses the same page callbacks, host model and GPU renderer over a local image supplied by the user.
static Inspector inspector;
static void render(const char*, const CrimsonCustomRenderContext* ctx, void*) {
    auto sample = *ctx;
    // [GameHTML] itemlist.thtml:13 ListItemHoverEffect 在时间轴场景同时复现悬停标签和机位读数。
    // [GameHTML] itemlist.thtml:13 ListItemHoverEffect exercise a hover label alongside the timeline and camera text.
    if (channel.read().showTracks) {
        sample.mouse_x = 36;
        sample.mouse_y = (sample.bottom - 242.f + 72.f) * .5f + 155.f;
    }
    inspector.render(sample);
}
#define REQUIRE(x)                                                                                                \
    if (!(x))                                                                                                     \
    throw std::runtime_error(#x)
int wmain(int argc, wchar_t** argv) try {
    REQUIRE(argc >= 3);
    check(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    auto& api = TestApi();
    const_cast<CrimsonModMenuApiV1&>(session.Api()) = api;
    const char* lang = getenv("STUDIO_LANG");
    if (!lang)
        lang = "zho-cn";
    cmm::I18nManager::Instance().SetActiveLanguage(lang);
    if (auto root = getenv("STUDIO_ROOT"))
        cmm::FontLoader::Instance().Initialize(GetModuleHandleW(nullptr), root);
    State s;
    s.caps.sdr[1] = s.caps.sdr[2] = s.caps.hdr10 = true;
    s.width = 1920;
    s.height = 1080;
    s.anim = 1;
    s.aspect = 16.f / 9;
    optics.hdrReady = optics.dofReady = true;
    cameraReady = clockReady = simulation.ready = true;
    focusReady = projectionReady = s.fovReady = true;
    s.p.current.nativeDof = true;
    channel.publish(s);
    CrimsonModRegistration reg{};
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.struct_size = sizeof reg;
    reg.mod_id = id;
    reg.fallback_name = "Crimson Studio";
    registerPanels(reg);
    REQUIRE(api.register_mod(&reg));
    CrimsonCustomPageOptions page{};
    page.struct_size = sizeof page;
    page.flags = CRIMSON_PAGE_PREVIEW;
    page.callbacks.on_render = render;
    REQUIRE(api.open_custom_page_ex(id, "view", &page));
    REQUIRE(api.set_capture_exclusion(id, nullptr, 1));
    GPU gpu;
    check(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&bridge.device)));
    gpu.init(bridge.device->GetAdapterLuid());
    Picture photoIn;
    photoIn.load(gpu, argv[1]);
    bridge.raw = gpu.make(photoIn.width, photoIn.height);
    gpu.ctx->UpdateSubresource(bridge.raw.Get(), 0, nullptr, photoIn.pixels.data(), photoIn.width * 4, 0);
    bridge.input = gpu.view(bridge.raw);
    ColorPass color;
    color.init(gpu);
    StudioSurface edited;
    cmm::rendering::GpuDraw11 draw;
    REQUIRE(draw.Initialize(gpu.dev.Get()));
    cmm::test::GfxRecord record;
    auto chinese = cmm::test::ReadSystemFont(L"msyh.ttc");
    if (!chinese.empty())
        record.font = std::shared_ptr<cmm::rendering::NativeFont>(
            cmm::rendering::NativeFont::Open(std::move(chinese)).release());
    record.Attach(photoIn.width, photoIn.height);
    cmm::ui::UiController ctrl;
    REQUIRE(ctrl.Initialize(&record.surface, GetModuleHandleW(nullptr)));
    ctrl.NotifyOpened();
    auto& model = ctrl.TestModel();
    model.inDetail = true;
    model.activeModId = id;
    model.fadeProgress = 1;
    cmm::OverlayInput::Instance().Reset();
    auto vp = cmm::ui::ComputeViewportMetrics(float(photoIn.width), float(photoIn.height));
    for (int mode = 0; mode < 6; ++mode) {
        // [GameCSS] gamecommon.css:119 使用宿主解析出的视口和实际面板布局。
        // [GameCSS] gamecommon.css:119 use the host viewport and the actual inspector layout.
        inspector.tab = mode == 0 ? 0 : mode == 1 ? 5 : mode == 2 ? 3 : mode == 5 ? 6 : 7;
        inspector.subFilter = mode == 1 ? 1 : 0;
        s.layout.w = vp.viewW;
        s.layout.h = vp.viewH;
        s.previewFocus = s.showTracks = mode == 1;
        s.aspect = mode == 1 ? 2.39f : 16.f / 9;
        s.width = photoIn.width;
        s.height = UINT(photoIn.width / s.aspect);
        if (mode == 1) {
            for (auto n : {"01", "02", "03", "04"}) {
                Shot shot;
                shot.name = n;
                s.p.shots.push_back(shot);
            }
            s.p.views = s.p.shots;
            s.selectedView = 0;
            s.selection = 0;
            s.p.shots[0].curve = 7;
            s.p.shots[0].handles = {.38f, .08f, .64f, .96f};
            Layer layer;
            layer.value = "01";
            layer.start = .4f;
            layer.end = 4;
            s.p.layers.push_back(layer);
            layer.value = "02";
            layer.start = 3.7f;
            layer.end = 8;
            s.p.layers.push_back(layer);
            s.currentLayer = 0;
            s.time = 2.25f;
        }
        s.cinema = mode == 4;
        s.mode = mode == 5 ? Mode::Video : mode == 1 ? Mode::Motion : Mode::Photo;
        inspector.lastMode = s.mode;
        s.p.shutter = mode == 5;
        s.p.audio = mode == 5;
        s.p.codec = mode == 5 ? 2 : 0;
        s.p.mbps = 80;
        if (s.cinema) {
            s.aspect = 2.39f;
            s.height = UINT(s.width / s.aspect);
        }
        if (s.cinema || mode == 2) {
            s.p.current.look = 7;
            applyLook(s.p.current.grade, 7);
        }
        s.layout.fit(s.aspect, 1, s.showTracks);
        auto a = s.layout.canvas;
        s.sourceWidth = photoIn.width;
        s.sourceHeight = photoIn.height;
        s.p.current.grade.zoom = 1.27f;
        s.p.current.grade.cx = .57f;
        auto region = crop(s.p.current.grade, float(photoIn.width) / photoIn.height, s.aspect);
        s.cropWidth = UINT(std::lround(region.w * photoIn.width));
        s.cropHeight = UINT(std::lround(region.h * photoIn.height));
        channel.publish(s);
        edited.resize(gpu, s.width, s.height);
        Grade grade = s.p.current.grade;
        color.run(gpu, bridge, edited, grade);
        Preview background;
        background.send(gpu, edited, bridge, color,
                        s.cinema ? cinemaBounds(float(photoIn.width) / photoIn.height, s.aspect)
                                 : Crop{a.x / vp.viewW, a.y / vp.viewH, a.w / vp.viewW, a.h / vp.viewH},
                        s.cinema);
        auto& buffer = background.pool[0];
        for (int n = 0; n < 6; n++) {
            record.Begin();
            model.fadeProgress = 1;
            REQUIRE(ctrl.RenderFrame(&record.surface, vp, lang));
            Sleep(70);
        }
        REQUIRE(record.batch.AcceptedAll());
        printf("Studio %d: %zu instances, %zu rows\n", mode, record.batch.Instances().size(),
               inspector.previous.size());
        if (!s.cinema)
            REQUIRE(draw.Record(gpu.ctx.Get(), buffer.rtv.Get(), photoIn.width, photoIn.height, record.batch));
        gpu.ctx->ClearState();
        photo(gpu, buffer.target, fs::path(argv[2]) / (std::wstring(L"studio-") + std::to_wstring(mode)), Still::Png);
    }
    api.close_custom_page(id);
    api.unregister_mod(id);
    return 0;
} catch (const std::exception& e) {
    fprintf(stderr, "%s", e.what());
    return 1;
}
