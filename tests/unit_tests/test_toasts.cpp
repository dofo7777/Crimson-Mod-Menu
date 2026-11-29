// 验证通知队列的限额、频率、过期、关闭与更新（假时钟），导出与注册校验，以及菜单关闭时的真实渲染。
// Verify toast queue limits, rate, expiry, dismissal and updates (fake clock), export and registration checks, and real rendering with the menu closed.
#include "crimson_mod_menu.hpp"
#include "mod_discovery/cmm_registry.h"
#include "mod_discovery/cmm_toasts.h"
#include "core/cmm_config.h"
#include "audio/cmm_ui_audio.h"
#include "overlay/cmm_overlay.h"
#include "overlay/cmm_overlay_input.h"
#include "overlay/cmm_overlay_assets.h"
#include "overlay/cmm_font_loader.h"
#include "overlay/ui/cmm_ui_controller.h"

#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#define TOAST_CHECK(x) do { if (!(x)) { std::printf("[FAIL] Toasts:%d: %s\n", __LINE__, #x); return 1; } } while (false)

namespace {
CrimsonToast MakeToast(const char* text, std::uint32_t severity = CRIMSON_TOAST_INFO, const char* title = nullptr,
                       std::uint32_t duration = 0, std::uint32_t flags = 0) {
    return CrimsonToast{sizeof(CrimsonToast), severity, title, text, duration, flags};
}

int TestToastQueueLogic() {
    using cmm::ToastQueue;
    ToastQueue q;
    std::uint64_t now = 1000;
    // 无效输入与规范化。
    // Invalid input and normalization.
    auto bad = MakeToast("x");
    bad.struct_size = sizeof(CrimsonToast) - 4;
    TOAST_CHECK(!q.Show("a", "A", bad, now));
    TOAST_CHECK(!q.Show("a", "A", MakeToast(nullptr), now) && !q.Show("a", "A", MakeToast(""), now) && !q.Show("", "A", MakeToast("x"), now));
    TOAST_CHECK(!q.HasWork() && q.Count() == 0);
    TOAST_CHECK(ToastQueue::ClampDuration(0) == CRIMSON_TOAST_DEFAULT_DURATION_MS);
    TOAST_CHECK(ToastQueue::ClampDuration(1) == CRIMSON_TOAST_MIN_DURATION_MS && ToastQueue::ClampDuration(999999) == CRIMSON_TOAST_MAX_DURATION_MS);
    const std::string longText = std::string(511, 'a') + "\xC3\xA9" + "tail";
    TOAST_CHECK(ToastQueue::CopyUtf8(longText.c_str(), 512) == std::string(511, 'a'));
    TOAST_CHECK(ToastQueue::CopyUtf8("\xE4\xB8\xAD\xE6\x96\x87", 4) == "\xE4\xB8\xAD" && ToastQueue::CopyUtf8("abc", 512) == "abc");

    // 频率限制：每个模组突发 5 条，之后每秒恢复 1 条，其他模组不受影响。
    // Rate limit: a burst of 5 per mod, then one per second, without affecting other mods.
    std::vector<std::uint64_t> ids;
    for (int i = 0; i < 5; ++i) ids.push_back(q.Show("a", "Mod A", MakeToast("burst", CRIMSON_TOAST_INFO, std::string(200, 't').c_str()), now));
    for (std::size_t i = 0; i < ids.size(); ++i) TOAST_CHECK(ids[i] && (i == 0 || ids[i] > ids[i - 1]));
    TOAST_CHECK(!q.Show("a", "Mod A", MakeToast("spam"), now));
    TOAST_CHECK(q.Show("b", "", MakeToast("other mod"), now));
    TOAST_CHECK(!q.Show("a", "Mod A", MakeToast("spam"), now + 999));
    TOAST_CHECK(q.Show("a", "Mod A", MakeToast("refilled"), now + 1000));
    TOAST_CHECK(q.Count() == 7 && q.HasWork());

    // 最多显示 4 条，其余等待；单模组上限 6 条，超出时丢弃该模组最早的等待项。
    // At most 4 visible and the rest wait; 6 per mod, dropping that mod's oldest waiting toast beyond the limit.
    auto visible = q.Advance(now + 1000);
    TOAST_CHECK(visible.size() == ToastQueue::kMaxVisible);
    TOAST_CHECK(visible[0].id == ids[0] && visible[3].id == ids[3]);
    TOAST_CHECK(visible[0].mod_name == "Mod A" && visible[0].title.size() == ToastQueue::kMaxTitleBytes);
    const auto seventh = q.Show("a", "Mod A", MakeToast("over the per-mod limit"), now + 2000);
    TOAST_CHECK(seventh && q.Count() == 7);
    visible = q.Advance(now + 2000);
    TOAST_CHECK(visible.size() == 4);
    // ids[4] 是 A 最早的等待项，应已被丢弃。
    // ids[4] was A's oldest waiting toast and must have been dropped.
    TOAST_CHECK(!q.Dismiss("a", ids[4], now + 2000));

    // 过期：显示满时长后开始淡出，淡出结束后移除并补位等待项。
    // Expiry: fading starts after the full duration, then the toast is removed and a waiting one is promoted.
    const auto firstShown = visible[0].shown;
    visible = q.Advance(firstShown + CRIMSON_TOAST_DEFAULT_DURATION_MS - 1);
    TOAST_CHECK(visible.size() == 4 && !visible[0].leaving);
    visible = q.Advance(firstShown + CRIMSON_TOAST_DEFAULT_DURATION_MS);
    TOAST_CHECK(visible.size() == 4 && visible[0].leaving);
    // 四条同时显示的通知一起结束，剩余三条等待项（b、refilled、seventh）补位。
    // The four toasts shown together finish together and the three waiting ones (b, refilled, seventh) are promoted.
    visible = q.Advance(firstShown + CRIMSON_TOAST_DEFAULT_DURATION_MS + ToastQueue::kLeaveMs);
    TOAST_CHECK(visible.size() == 3 && q.Count() == 3 && visible[2].id == seventh);
    TOAST_CHECK(std::none_of(visible.begin(), visible.end(), [&](const cmm::ToastEntry& e) { return e.id == ids[0]; }));
    q.Clear();
    TOAST_CHECK(!q.HasWork() && q.Count() == 0);

    // 总量上限：等待项超过 24 条时丢弃最早的等待项。
    // Total limit: beyond 24 entries the oldest waiting toast is dropped.
    now = 100000;
    std::uint64_t firstTotal = 0;
    for (int mod = 0; mod < 5; ++mod)
        for (int i = 0; i < 5; ++i) {
            const auto id = q.Show("m" + std::to_string(mod), "", MakeToast("total"), now);
            TOAST_CHECK(id);
            if (!firstTotal) firstTotal = id;
        }
    TOAST_CHECK(q.Count() == ToastQueue::kMaxTotal);
    TOAST_CHECK(!q.Dismiss("m0", firstTotal, now));
    // 等待超过 30 秒的通知被丢弃。
    // Toasts waiting over 30 seconds are discarded.
    visible = q.Advance(now + 10);
    TOAST_CHECK(visible.size() == 4 && q.Count() == ToastQueue::kMaxTotal);
    visible = q.Advance(now + ToastQueue::kMaxWaitMs);
    TOAST_CHECK(q.Count() == 4);
    q.Clear();

    // 关闭与更新：等待项直接移除，可见项淡出；只能操作本模组的通知。
    // Dismiss and update: waiting toasts are removed, visible ones fade; only the owning mod may act.
    now = 500000;
    const auto sticky = q.Show("d", "D", MakeToast("first", CRIMSON_TOAST_INFO, nullptr, 2000, CRIMSON_TOAST_FLAG_PLAY_SOUND), now);
    visible = q.Advance(now);
    TOAST_CHECK(visible.size() == 1 && visible[0].sound_now && visible[0].expires == now + 2000);
    visible = q.Advance(now + 1);
    TOAST_CHECK(visible.size() == 1 && !visible[0].sound_now);
    const auto rev = visible[0].revision;
    TOAST_CHECK(!q.Update("other", sticky, MakeToast("hijack"), now + 1500));
    TOAST_CHECK(!q.Update("d", sticky, MakeToast(""), now + 1500));
    TOAST_CHECK(q.Update("d", sticky, MakeToast("second", CRIMSON_TOAST_ERROR, "Title", 3000), now + 1500));
    visible = q.Advance(now + 2500);
    TOAST_CHECK(visible.size() == 1 && !visible[0].leaving && visible[0].text == "second" && visible[0].title == "Title");
    TOAST_CHECK(visible[0].severity == CRIMSON_TOAST_ERROR && visible[0].revision > rev && visible[0].expires == now + 4500);
    TOAST_CHECK(!q.Dismiss("other", sticky, now + 2600));
    TOAST_CHECK(q.Dismiss("d", sticky, now + 2600) && q.Dismiss("d", sticky, now + 2601));
    TOAST_CHECK(!q.Update("d", sticky, MakeToast("too late"), now + 2602));
    visible = q.Advance(now + 2600 + ToastQueue::kLeaveMs);
    TOAST_CHECK(visible.empty() && !q.HasWork());
    TOAST_CHECK(!q.Dismiss("d", sticky, now + 3000));
    auto unknownSeverity = MakeToast("unknown severity", 77);
    const auto waiting = q.Show("d", "D", unknownSeverity, now + 3000);
    TOAST_CHECK(waiting && q.Dismiss("d", waiting, now + 3000) && q.Count() == 0);
    TOAST_CHECK(q.Show("d", "D", unknownSeverity, now + 5000));
    visible = q.Advance(now + 5000);
    TOAST_CHECK(visible.size() == 1 && visible[0].severity == CRIMSON_TOAST_INFO && visible[0].mod_name == "D");
    q.RemoveMod("d");
    TOAST_CHECK(!q.HasWork());
    std::printf("[PASS] TestToastQueueLogic\n");
    return 0;
}

int TestToastExports() {
    using namespace cmm;
    auto& registry = ModRegistry::Instance();
    auto& queue = ToastQueue::Instance();
    registry.Clear();
    TOAST_CHECK(!queue.HasWork());
    crimson::Client client;
    TOAST_CHECK(client.Connect() && client.HasToasts());
    crimson::Mod mod(client, "toast_test"), other(client, "toast_other"), missing(client, "toast_missing");
    CrimsonModRegistration registration{};
    registration.fallback_name = "Toast Test Mod";
    TOAST_CHECK(mod.Register(registration) && other.Register());
    TOAST_CHECK(!missing.ShowToast("not registered"));
    TOAST_CHECK(!CrimsonModMenu_ShowToast(nullptr, nullptr) && !CrimsonModMenu_ShowToast("toast_test", nullptr));
    TOAST_CHECK(!CrimsonModMenu_DismissToast("toast_test", 0) && !CrimsonModMenu_UpdateToast("toast_test", 1, nullptr));
    std::uint64_t id = 0;
    {
        // 宿主在返回前复制字符串。
        // The host copies strings before returning.
        std::string text = "Player X wants to join", title = "Co-op";
        id = mod.ShowToast(text.c_str(), CRIMSON_TOAST_INFO, title.c_str());
        text.assign(text.size(), '?');
        title.assign(title.size(), '?');
    }
    TOAST_CHECK(id && queue.HasWork());
    const auto otherId = other.ShowToast("Saved", CRIMSON_TOAST_SUCCESS);
    TOAST_CHECK(otherId && otherId != id);
    auto visible = queue.Advance(GetTickCount64());
    TOAST_CHECK(visible.size() == 2 && visible[0].text == "Player X wants to join" && visible[0].title == "Co-op");
    TOAST_CHECK(visible[0].mod_name == "Toast Test Mod" && visible[1].mod_name == "toast_other");
    TOAST_CHECK(!other.DismissToast(id) && !other.UpdateToast(id, MakeToast("x")));
    TOAST_CHECK(mod.UpdateToast(id, MakeToast("Player X joined", CRIMSON_TOAST_SUCCESS)));

    // 关闭宿主开关后拒绝新通知。
    // With the host switch off, new toasts are rejected.
    auto& store = HostConfigStore::Instance();
    store.UpdateToastsEnabled(false);
    TOAST_CHECK(!mod.ShowToast("blocked"));
    store.UpdateToastsEnabled(true);

    // 注销模组会移除其通知，其他模组的通知保留。
    // Unregistering a mod removes its toasts while other mods' toasts remain.
    TOAST_CHECK(mod.Unregister());
    TOAST_CHECK(!mod.DismissToast(id) && queue.Count() == 1);
    TOAST_CHECK(other.DismissToast(otherId));
    registry.Clear();
    TOAST_CHECK(!queue.HasWork());

    // 配置持久化：Notifications 节的两个键往返保存。
    // Persistence: both keys of the Notifications section round-trip.
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const auto ini = std::filesystem::path(exe).parent_path() / L"cmm_test_toasts.ini";
    std::error_code ec;
    std::filesystem::remove(ini, ec);
    const auto previousPath = store.GetPath();
    store.SetPath(ini.wstring());
    const auto defaults = store.Load();
    TOAST_CHECK(defaults.toasts_enabled && defaults.toast_position == ToastPosition::TopRight);
    store.UpdateToastsEnabled(false);
    store.UpdateToastPosition(ToastPosition::BottomRight);
    TOAST_CHECK(store.SaveNow());
    store.ResetDefaults();
    const auto reloaded = store.Load();
    TOAST_CHECK(!reloaded.toasts_enabled && reloaded.toast_position == ToastPosition::BottomRight);
    store.ResetDefaults();
    store.SetPath(previousPath);
    std::filesystem::remove(ini, ec);
    std::printf("[PASS] TestToastExports\n");
    return 0;
}

std::vector<std::uint32_t> g_toastSounds;
void CaptureToastSound(std::uint32_t sound, float) { g_toastSounds.push_back(sound); }

bool SavePng(IWICImagingFactory* wic, IWICBitmap* bitmap, const std::wstring& path) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(wic->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) ||
        FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr))) return false;
    UINT w = 0, h = 0;
    bitmap->GetSize(&w, &h);
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppPBGRA;
    return SUCCEEDED(frame->SetSize(w, h)) && SUCCEEDED(frame->SetPixelFormat(&format)) &&
        SUCCEEDED(frame->WriteSource(bitmap, nullptr)) && SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
}

// 菜单关闭时在真实 D2D 目标上渲染三条不同级别的堆叠通知；CMM_DUMP_TOASTS=<png> 时额外导出一帧供人工检查。
// Render three stacked toasts of different severities on a real D2D target with the menu closed; CMM_DUMP_TOASTS=<png> also exports a frame for review.
int TestToastRendering() {
    using namespace cmm;
    using namespace cmm::ui;
    using Microsoft::WRL::ComPtr;
    TOAST_CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
    struct ComScope { ~ComScope() { CoUninitialize(); } } comScope;
    auto& registry = ModRegistry::Instance();
    auto& queue = ToastQueue::Instance();
    auto& overlay = Overlay::Instance();
    registry.Clear();
    overlay.Close(); overlay.FinishClose();
    crimson::Client client;
    TOAST_CHECK(client.Connect());
    crimson::Mod coop(client, "toast_render_coop"), saver(client, "toast_render_saver");
    CrimsonModRegistration coopReg{}, saverReg{};
    coopReg.fallback_name = "Co-op Mod";
    saverReg.fallback_name = "Quick Save";
    TOAST_CHECK(coop.Register(coopReg) && saver.Register(saverReg));
    TOAST_CHECK(coop.ShowToast("Player X wants to join your session. Open the co-op page to accept.", CRIMSON_TOAST_INFO,
        "Join request", 0, CRIMSON_TOAST_FLAG_PLAY_SOUND));
    TOAST_CHECK(saver.ShowToast("Saved", CRIMSON_TOAST_SUCCESS));
    TOAST_CHECK(coop.ShowToast("The host stopped responding. Trying to reconnect...", CRIMSON_TOAST_ERROR, "Connection lost"));

    const UINT width = 1920, height = 1080;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> bitmap;
    ComPtr<ID2D1Factory> factory;
    ComPtr<ID2D1RenderTarget> target;
    ComPtr<IDWriteFactory> dwrite;
    TOAST_CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))));
    TOAST_CHECK(SUCCEEDED(wic->CreateBitmap(width, height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)));
    TOAST_CHECK(SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf())));
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    TOAST_CHECK(SUCCEEDED(factory->CreateWicBitmapRenderTarget(bitmap.Get(), props, &target)));
    TOAST_CHECK(SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))));
    const char* gameRoot = std::getenv("CMM_TOAST_GAME_ROOT");
    if (gameRoot) TOAST_CHECK(FontLoader::Instance().Initialize(GetModuleHandleW(nullptr), dwrite.Get(), gameRoot));
    UiController controller;
    TOAST_CHECK(controller.Initialize(target.Get(), dwrite.Get(), GetModuleHandleW(nullptr)));
    auto& input = OverlayInput::Instance();
    input.Reset();
    g_toastSounds.clear();
    audio::SetTestSink(CaptureToastSound);
    struct RestoreSink { ~RestoreSink() { audio::SetTestSink(nullptr); } } restoreSink;

    const char* dump = std::getenv("CMM_DUMP_TOASTS");
    const ULONGLONG start = GetTickCount64();
    std::vector<BYTE> pixels(static_cast<std::size_t>(width) * height * 4);
    for (const ULONGLONG at : {start, start + 120, start + 1000}) {
        target->BeginDraw();
        target->SetTransform(D2D1::Matrix3x2F::Identity());
        target->Clear(D2D1::ColorF(0, 0, 0, 0));
        if (dump && at == start + 1000) {
            // 仅导出帧使用模拟游戏画面背景，检查通知在明亮场景上的可读性。
            // Only the exported frame uses a simulated gameplay background to check readability over bright scenes.
            ComPtr<ID2D1LinearGradientBrush> sky;
            ComPtr<ID2D1GradientStopCollection> stops;
            const D2D1_GRADIENT_STOP stopList[] = {{0.0f, D2D1::ColorF(0.55f, 0.68f, 0.80f)}, {0.55f, D2D1::ColorF(0.78f, 0.70f, 0.52f)},
                                                   {1.0f, D2D1::ColorF(0.30f, 0.25f, 0.18f)}};
            TOAST_CHECK(SUCCEEDED(target->CreateGradientStopCollection(stopList, 3, &stops)));
            TOAST_CHECK(SUCCEEDED(target->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 0),
                D2D1::Point2F(0, float(height))), stops.Get(), &sky)));
            target->FillRectangle(D2D1::RectF(0, 0, float(width), float(height)), sky.Get());
        }
        controller.RenderToastsAt(target.Get(), float(width), float(height), "eng", at);
        TOAST_CHECK(SUCCEEDED(target->EndDraw()));
    }
    // 通知从不打开菜单或启用输入隔离，提示音只在首次显示时播放一次。
    // Toasts never open the menu or enable input isolation, and the cue plays once on first appearance.
    TOAST_CHECK(!overlay.IsOpen() && !input.IsMenuOpen());
    TOAST_CHECK(g_toastSounds.size() == 1 && g_toastSounds[0] == CRIMSON_SOUND_MODAL_OPEN);
    TOAST_CHECK(SUCCEEDED(bitmap->CopyPixels(nullptr, width * 4, static_cast<UINT>(pixels.size()), pixels.data())));
    if (dump) {
        std::filesystem::path path(dump);
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        TOAST_CHECK(SavePng(wic.Get(), bitmap.Get(), path.wstring()));
        std::printf("[TOASTS] dumped %s\n", dump);
    } else {
        // 右上角区域有不透明像素，左侧与屏幕中央保持全透明。
        // The top-right region has opaque pixels while the left side and screen center stay fully transparent.
        const auto alphaAt = [&](UINT x, UINT y) { return pixels[(static_cast<std::size_t>(y) * width + x) * 4 + 3]; };
        TOAST_CHECK(alphaAt(width - 200, 70) > 150);
        TOAST_CHECK(alphaAt(100, 70) == 0 && alphaAt(width / 2, height / 2) == 0 && alphaAt(width - 200, height - 40) == 0);
    }
    // 队列清空后渲染立即退出，不再触碰渲染目标。
    // Once the queue is empty, rendering returns immediately without touching the target.
    queue.Clear();
    TOAST_CHECK(!queue.HasWork());
    target->BeginDraw();
    controller.RenderToastsAt(target.Get(), float(width), float(height), "eng", start + 2000);
    TOAST_CHECK(SUCCEEDED(target->EndDraw()));
    controller.Release();
    registry.Clear();
    if (gameRoot) FontLoader::Instance().Shutdown();
    OverlayAssets::Instance().ReleaseResources();
    std::printf("[PASS] TestToastRendering\n");
    return 0;
}
}

int TestToasts() {
    if (TestToastQueueLogic() != 0) return 1;
    if (TestToastExports() != 0) return 1;
    return TestToastRendering();
}
