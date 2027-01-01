// 文件用途：交换链捕获表与游戏窗口锁定规则的单元测试（无需 GPU，使用真实 Win32 窗口）
// File purpose: unit tests for the swap-chain capture table and the game-window latch rule (no GPU, real Win32 windows)
#include "overlay/hook/cmm_dxgi_hook.h"
#include "ui_hook/cmm_ui_trace.h"
#include "ui_hook/cmm_ui_hook.h"
#include "ui_hook/cmm_ui_hook_scan.h"

#include <cstdio>

#define CAPTURE_EXPECT(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "Capture lifecycle failed: %s (%d)\n", #condition, __LINE__); return 1; \
} } while (0)

namespace {

// 合成不同位置与大小的函数，确认定位不依赖发行版本，并拒绝重复匹配及缺失标记。
// Vary function placement and size independently of the release. Reject duplicate matches and missing markers.
int CheckNativeUiScan() {
    using cmm::hook::native_ui::DiscoverUi;
    alignas(16) std::uint8_t data[4096]{};
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(data);
    nt->FileHeader.NumberOfSections = 1;
    nt->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
    nt->OptionalHeader.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
    auto* section = IMAGE_FIRST_SECTION(nt);
    section->VirtualAddress = 1024;
    section->Misc.VirtualSize = 2048;
    section->Characteristics = IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ;
    nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION] = {512, 4 * sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY)};
    auto* functions = reinterpret_cast<IMAGE_RUNTIME_FUNCTION_ENTRY*>(data + 512);
    for (DWORD start : {1024u, 2048u}) {
        std::memset(data + 1024, 0, 2048);
        nt->FileHeader.TimeDateStamp = start;
        nt->OptionalHeader.SizeOfImage = start + 2048;
        for (DWORD n = 0; n < 4; ++n) {
            functions[n].BeginAddress = start + n * 128;
            functions[n].EndAddress = functions[n].BeginAddress + 96 + n;
        }
        auto* code = data + start;
        const auto put = [&](unsigned offset, std::initializer_list<std::uint8_t> bytes) {
            std::memcpy(code + offset, bytes.begin(), bytes.size());
        };
        put(0, {0x48,0x8D,0x15});
        const int displacement = 640 - 7;
        std::memcpy(code + 3, &displacement, 4);
        constexpr char label[] = "UIRenderer2_renderInstances";
        std::memcpy(code + 640, label, sizeof(label));
        put(16, {0xBA,6,0,0,0,0xFF,0x90,0x28,3,0,0});
        put(140, {0x45,0x8B,0x43,4,0x41,0x8B,0x13,0x4C,0x8B,0x90,0x28,3,0,0,0x41,0x8B,0x41,0x10});
        put(280, {0x41,0xBF,0x77,0,0,0,0x74,0x27,0x41,0x8B,0xCF,0xE8});
        put(400, {0x49,0x8B,0x86,0x40,7,0,0,0x44,0x8B,0xCB,0x44,0x8B,0xC7,0x8B,0xD6,
                  0x48,0x8B,0x48,8,0x48,0x8B,1,0x4C,0x8B,0x50,0x68});
        const cmm::scanner::ImageView image{data, nt, nt->OptionalHeader.SizeOfImage};
        const auto found = DiscoverUi(image);
        const auto base = reinterpret_cast<std::uintptr_t>(code);
        CAPTURE_EXPECT(found && found.renderer == base && found.playback == base + 128 &&
                       found.record == base + 256 && found.gpuDraw == base + 384 && found.commands == 0x740);
        std::memcpy(code + 520, code + 140, 18);
        CAPTURE_EXPECT(!DiscoverUi(image));
        code[520] = code[640] = 0;
        CAPTURE_EXPECT(!DiscoverUi(image));
    }
    return 0;
}

// 创建屏幕外的弹出窗口；visible 只设置 WS_VISIBLE 样式
// Create an off-screen popup window; `visible` only sets the WS_VISIBLE style
HWND CreateTestWindow(bool visible) {
    return CreateWindowExW(0, L"STATIC", L"cmm capture test",
                           WS_POPUP | (visible ? WS_VISIBLE : 0), -32000, -32000, 16, 16,
                           nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
}

}

int TestCaptureLifecycle() {
    {
        using cmm::hook::native_ui::Handoff;
        Handoff handoff{};
        auto* first = reinterpret_cast<ID3D12Resource*>(std::uintptr_t{1});
        auto* second = reinterpret_cast<ID3D12Resource*>(std::uintptr_t{2});
        handoff.Transition(first, true);
        CAPTURE_EXPECT(handoff.Released(first) && !handoff.Released(second));
        handoff.Transition(second, true);
        handoff.Transition(first, false);
        CAPTURE_EXPECT(!handoff.Released(first) && handoff.Released(second));
        handoff.Forget(nullptr);
        CAPTURE_EXPECT(!handoff.Released(second) && !handoff.Released(nullptr));
        handoff.Transition(first, true);
        handoff = {};
        CAPTURE_EXPECT(!handoff.Released(first));
    }

    namespace t = cmm::hook::testing;
    namespace trace = cmm::hook::ui_trace;
    trace::Trace events;
    int context = 0;
    using cmm::hook::native_ui::Pass;
    using cmm::hook::native_ui::Candidate;
    const Candidate newest{nullptr, 20, D3D12_RESOURCE_STATE_RENDER_TARGET};
    const Candidate early{nullptr, 12, D3D12_RESOURCE_STATE_RENDER_TARGET};
    const Candidate sampled{nullptr, 21, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE};
    CAPTURE_EXPECT(newest < early && early < sampled && !(sampled < newest));
    CAPTURE_EXPECT(CheckNativeUiScan() == 0);
    auto* color = reinterpret_cast<ID3D12Resource*>(&events);
    D3D12_RESOURCE_BARRIER transition{};
    transition.Transition = {color, 0, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT};
    Pass ui;
    ui.Barrier(1, transition);
    CAPTURE_EXPECT(ui.Unique() && ui.finished == 1);
    Pass other;
    other.Barrier(2, transition);
    ui.Append(other);
    CAPTURE_EXPECT(!ui.Unique());
    Pass split;
    transition.Flags = D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY;
    split.Barrier(2, transition);
    CAPTURE_EXPECT(!split.Unique());
    ui.Append(split);
    CAPTURE_EXPECT(ui.Unique() && ui.finished == 1);
    transition.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    std::swap(transition.Transition.StateBefore, transition.Transition.StateAfter);
    ui.Barrier(1, transition);
    CAPTURE_EXPECT(!ui.Unique() && !ui.finished);
    Pass colorWrite;
    colorWrite.touched = colorWrite.written = 1;
    Pass overwritten;
    overwritten.Barrier(1, transition);
    transition.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    transition.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    overwritten.Barrier(1, transition);
    colorWrite.Append(overwritten);
    CAPTURE_EXPECT(!colorWrite.written && colorWrite.discarded && colorWrite.State() == D3D12_RESOURCE_STATE_COPY_SOURCE);
    Pass shaderRead;
    transition.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    shaderRead.Barrier(1, transition);
    CAPTURE_EXPECT(shaderRead.Unique() && shaderRead.State() == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    trace::Resource tag{3, 1, 4, 8, 1920, 1080, reinterpret_cast<ID3D12Resource*>(&events), 4};
    const auto firstEvent = events.Reserve();
    auto sample = trace::Snapshot(&context, nullptr, 17, &tag);
    tag.width = 0;
    events.Publish(events.Reserve(), sample, -1);
    unsigned seen = 0;
    bool consistent = true;
    const auto inspect = [&](unsigned seq, trace::Event e) {
        consistent &= seq == seen++ && e.context == 1 && e.resource == 2 && !e.list &&
            e.present == 17 && e.type == 3 && e.width == 1920 && e.result == (seq == 1 ? -1 : 0);
    };
    events.Drain(inspect);
    CAPTURE_EXPECT(seen == 0);
    events.Publish(firstEvent, sample, 0);
    for (unsigned i = 2; i <= trace::Trace::capacity; ++i) events.Publish(events.Reserve(), sample, 0);
    events.Drain(inspect);
    events.Drain(inspect);
    CAPTURE_EXPECT(consistent && seen == trace::Trace::capacity);
    events.Reset();
    CAPTURE_EXPECT(events.Reserve() == 0);

    HWND game = CreateTestWindow(true);
    HWND hidden = CreateTestWindow(false);
    CAPTURE_EXPECT(game && hidden);

    // 捕获表：同一窗口的新交换链替换旧记录，不同存活窗口并存
    // Capture table: a new swap chain on the same window replaces the old record; different live windows coexist
    t::ResetCapturedSwapChains();
    t::RegisterCapturedSwapChain(0x1000, game);
    t::RegisterCapturedSwapChain(0x2000, game);
    CAPTURE_EXPECT(t::CountCapturedSwapChainsForWindow(game) == 1);
    CAPTURE_EXPECT(t::CapturedPresentQueueOverride(0x1000) == -1);
    CAPTURE_EXPECT(t::CapturedPresentQueueOverride(0x2000) == 0);
    t::RegisterCapturedSwapChain(0x2000, game);
    CAPTURE_EXPECT(t::CountCapturedSwapChainsForWindow(game) == 1);
    t::RegisterCapturedSwapChain(0x3000, hidden);
    CAPTURE_EXPECT(t::CountCapturedSwapChainsForWindow(game) == 1);
    CAPTURE_EXPECT(t::CountCapturedSwapChainsForWindow(hidden) == 1);

    // 窗口销毁后，下一次捕获淘汰其记录
    // Once its window is destroyed, the next capture evicts the record
    DestroyWindow(hidden);
    HWND recreated = CreateTestWindow(true);
    CAPTURE_EXPECT(recreated);
    t::RegisterCapturedSwapChain(0x4000, recreated);
    CAPTURE_EXPECT(t::CapturedPresentQueueOverride(0x3000) == -1);
    CAPTURE_EXPECT(t::CapturedPresentQueueOverride(0x4000) == 0);
    CAPTURE_EXPECT(t::CapturedPresentQueueOverride(0x2000) == 0);

    // 无法验证新队列时，不得继续使用旧队列。
    // An unverified replacement must never reactivate the original queue.
    t::StoreResizePresentQueues(0x2000, true, 3);
    CAPTURE_EXPECT(t::CapturedPresentQueueOverride(0x2000) == 1);
    t::StoreResizePresentQueues(0x2000, false, 3);
    CAPTURE_EXPECT(t::CapturedPresentQueueOverride(0x2000) == 2);
    t::StoreResizePresentQueues(0x2000, true, 0);
    CAPTURE_EXPECT(t::CapturedPresentQueueOverride(0x2000) == 2);
    t::StoreResizePresentQueues(0x2000, true, 17);
    CAPTURE_EXPECT(t::CapturedPresentQueueOverride(0x2000) == 2);

    t::ResetCapturedSwapChains();
    CAPTURE_EXPECT(t::CountCapturedSwapChainsForWindow(game) == 0);
    DestroyWindow(recreated);
    DestroyWindow(game);
    std::printf("[PASS] TestCaptureLifecycle\n");
    return 0;
}
