#include "cmm_frame_stats.h"
#include "ui_hook/cmm_ui_trace.h"
#include "ui_hook/cmm_ui_hook.h"
#include "../cmm_frame_work.h"
#include "../../core/cmm_config.h"
#include "cmm_dxgi_hook.h"
#include "cmm_dxgi_bootstrap.h"
#include "cmm_function_hooks.h"
#include "cmm_method_hook_pool.h"
#include "../../core/cmm_log.h"
#include "../../core/cmm_diagnostics.h"
#include "../../core/cmm_game_session.h"
#include "../../core/cmm_com_release.h"
#include "../../core/cmm_dxgi_module.h"

#include <MinHook.h>
#include <wrl/client.h>
#include <winternl.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <optional>
#include <vector>

namespace cmm::hook {
namespace {

// 将函数指针按位转换为 void*，用作 MinHook 的目标或替换地址
// Bit-cast a function pointer to void* for use as a MinHook target/replacement address
template <typename Fn>
void* FunctionToPointer(Fn fn) noexcept {
    void* ptr = nullptr;
    static_assert(sizeof(ptr) == sizeof(fn));
    std::memcpy(&ptr, &fn, sizeof(ptr));
    return ptr;
}

// 读取 COM 对象 vtable 的第 index 槽；读取前校验内存可读，防止崩溃
// Read slot `index` of a COM object's vtable, validating memory readability first to avoid crashing
void* ReadVtableSlot(void* instance, std::size_t index) {
    if (!instance || !IsReadableImageMemory(instance, sizeof(void*)))
        return nullptr;
    void** vtable = *reinterpret_cast<void***>(instance);
    if (!vtable || !IsReadableImageMemory(vtable + index, sizeof(void*)))
        return nullptr;
    return vtable[index];
}

// Streamline 公开原生接口解包
// Unwrap Streamline-wrapped interfaces to their native counterparts
using SlGetNativeInterfaceFn = std::int32_t (*)(void*, void**);

// 通过 sl.interposer.dll 导出的 slGetNativeInterface 取得未包装的原生接口
// Obtain the unwrapped native interface via slGetNativeInterface exported by sl.interposer.dll
template <typename Interface>
Interface* TryUnwrapStreamlineNativeInterface(Interface* incoming) {
    if (!incoming) return nullptr;
    const HMODULE streamline = GetModuleHandleW(L"sl.interposer.dll");
    if (!streamline) return nullptr;
    const FARPROC exported = GetProcAddress(streamline, "slGetNativeInterface");
    if (!exported) return nullptr;
    SlGetNativeInterfaceFn getNative = nullptr;
    static_assert(sizeof(getNative) == sizeof(exported));
    std::memcpy(&getNative, &exported, sizeof(getNative));
    void* native = nullptr;
    if (getNative(incoming, &native) != 0 || !native) return nullptr;
    return static_cast<Interface*>(native);
}

// ===== 捕获的 D3D12 DIRECT Queue（含 ResizeBuffers1 逐缓冲队列支持） =====
// ===== Captured D3D12 DIRECT queues (with per-back-buffer queues supplied by ResizeBuffers1) =====
// 捕获表与逐缓冲队列数组的容量上限
// Capacity limits for the capture table and the per-back-buffer queue array
constexpr std::size_t kMaxCapturedQueues = 8;
constexpr std::size_t kMaxPresentQueues = DXGI_MAX_SWAP_CHAIN_BUFFERS;

struct ResizeQueues {
    bool observed = false;
    UINT count = 0;
    std::array<Microsoft::WRL::ComPtr<ID3D12CommandQueue>, kMaxPresentQueues> buffers{};
};

// 在捕获时取得接口。轮询只复制槽位地址，不能让后台快照延长交换链的生命周期。
// Resolve interfaces at capture. Polling copies slot addresses only, so a worker
// snapshot can never keep the old flip chain alive across a factory call.
struct SwapChainWatch {
    Microsoft::WRL::ComPtr<IDXGISwapChain> chain;
    Microsoft::WRL::ComPtr<IDXGISwapChain3> separate3;
    bool has3 = false;

    void AttachViews(IDXGISwapChain* source) {
        chain = source;
        has3 = SUCCEEDED(source->QueryInterface(IID_PPV_ARGS(&separate3))) && separate3;
        // 同址接口共用一个引用，独立的代理接口各自保留。
        // Keep one reference for aliased views and own distinct proxy views separately.
        if (separate3.Get() == source) separate3.Reset();
    }
};

// 单条交换链的捕获记录：app/native/hook 三个身份、输出窗口与 D3D12 命令队列（创建期队列或逐缓冲队列）
// Capture record for one swap chain: app/native/hook identities, output window, and the D3D12 command queue(s)
struct CapturedD3D12Queue {
    SwapChainWatch appWatch;
    DXGI_SWAP_CHAIN_DESC display{};
    std::uint64_t revision = 0;
    std::uint64_t replacing = 0;
    std::uintptr_t appSwapChainIdentity = 0;
    std::uintptr_t hookSwapChainIdentity = 0;
    HWND outputWindow = nullptr;
    ID3D12CommandQueue* commandQueue = nullptr;
    ResizeQueues appResize;

    ResizeQueues* ForChain(std::uintptr_t identity) {
        if (!identity) return nullptr;
        return (identity == appSwapChainIdentity || identity == hookSwapChainIdentity)
            ? &appResize : nullptr;
    }
};

// 保护捕获表的互斥锁、环形槽位数组（进程期分配，避免 ExitProcess 静态析构在加载器锁内释放交换链）与下一个写入槽位下标
// Mutex guarding the capture table, the process-lifetime ring-buffer slot array (avoids releasing swap chains under the loader lock during ExitProcess), and the next write slot index
std::mutex g_capturedD3D12QueueMutex;
auto& g_capturedD3D12Queues = *new std::array<CapturedD3D12Queue, kMaxCapturedQueues>{};
std::size_t g_nextCapturedD3D12QueueSlot = 0;

// 应用链与内部链的 ResizeBuffers1 队列相互独立。不能按窗口猜测队列。
// Resolve the presenting chain by identity. A proxy can share its window with a different queue.
// 只有捕获表变动时才复核所选记录，辅助窗口的变化不影响游戏绘制。
// Recheck the selected record only when the table changes. Auxiliary windows cannot invalidate a game frame.
std::atomic<std::uint64_t> g_captureRevision{1};

bool OwnsNativeWindow(HWND window) noexcept;

// 捕获表只读一次，离开锁再调用 DXGI。游戏列表使用创建设备，逐缓冲队列只提供给呈现回调。
// Snapshot once and call DXGI outside the table lock. Per-buffer queues serve only presentation callbacks.
PresentTarget SelectPresentTarget(HWND game) {
    PresentTarget target;
    const bool retain = OwnsNativeWindow(game);
    ResizeQueues resize;
    {
        std::lock_guard lock(g_capturedD3D12QueueMutex);
        for (const auto& item : g_capturedD3D12Queues) {
            if (item.replacing || !item.commandQueue) continue;
            if (retain ? item.outputWindow != game : !OwnsNativeWindow(item.outputWindow)) continue;
            target.revision = g_captureRevision.load(std::memory_order_acquire);
            target.identity = item.appSwapChainIdentity;
            target.retained = item.appWatch.chain;
            target.chain = target.retained.Get();
            target.display = item.display;
            target.display.OutputWindow = item.outputWindow;
            target.queue = item.commandQueue;
            resize = item.appResize;
            break;
        }
    }
    if (!target.queue) return {};
    if (!target.chain) {
        target.allowPresentLayers = false;
        return target;
    }
    const auto window = target.display.OutputWindow;
    if (FAILED(target.chain->GetDesc(&target.display))) return {};
    target.display.OutputWindow = window;
    if (resize.observed) {
        target.allowPresentLayers = false;
        if (resize.count && SUCCEEDED(target.retained.As(&target.chain3))) {
            target.index = target.chain3->GetCurrentBackBufferIndex();
            if (target.index < resize.count && resize.buffers[target.index]) {
                target.presentQueue = std::move(resize.buffers[target.index]);
                target.allowPresentLayers = true;
                target.perBuffer = true;
            }
        }
    }
    return target;
}

// 将淘汰的记录移出捕获表，在锁外释放 COM 引用，避免代理析构时重入。
// Move retired records out of the table so proxy destructors run outside the lock.
struct RetiredCaptures {
    std::array<CapturedD3D12Queue, kMaxCapturedQueues + 1> entries{};
    std::size_t count = 0;
    void Take(CapturedD3D12Queue& capture) {
        std::swap(entries[count++], capture);
        capture.revision = g_captureRevision.fetch_add(1, std::memory_order_release) + 1;
    }
    ~RetiredCaptures() {
        for (std::size_t i = 0; i < count; ++i) {
            SafeRelease(&entries[i].commandQueue);
        }
    }
};

// 为新捕获的交换链选槽位（调用方持锁）：同一 HWND 同时只能有一条 flip 交换链，因此同窗口的旧记录与窗口已销毁的记录一律淘汰并释放队列引用
// Pick the slot for a newly captured swap chain (caller holds the lock): an HWND carries only one flip swap chain at a time, so older records for the same window and records whose window is gone are evicted and their queue references released
CapturedD3D12Queue* ClaimCapturedD3D12QueueSlotLocked(
    std::uintptr_t appSwapChainIdentity,
    std::uintptr_t hookSwapChainIdentity, HWND outputWindow, RetiredCaptures& retired) {
// 优先复用身份匹配的旧槽位，其次找空槽，最后环形覆盖
// Prefer the identity-matching slot, then an empty slot, finally ring overwrite
    CapturedD3D12Queue* destination = nullptr;
    for (CapturedD3D12Queue& captured : g_capturedD3D12Queues) {
        if ((appSwapChainIdentity != 0 &&
             captured.appSwapChainIdentity == appSwapChainIdentity) ||
            (hookSwapChainIdentity != 0 &&
             captured.hookSwapChainIdentity == hookSwapChainIdentity)) {
            destination = &captured;
            break;
        }
    }
    for (CapturedD3D12Queue& captured : g_capturedD3D12Queues) {
        if (&captured == destination || !captured.outputWindow) continue;
        if (captured.outputWindow == outputWindow ||
            !IsWindow(captured.outputWindow)) {
            retired.Take(captured);
        }
    }
    if (!destination) {
        for (CapturedD3D12Queue& captured : g_capturedD3D12Queues) {
            if (!captured.appSwapChainIdentity &&
                !captured.hookSwapChainIdentity) {
                destination = &captured;
                break;
            }
        }
    }
    if (!destination) {
        destination = &g_capturedD3D12Queues[
            g_nextCapturedD3D12QueueSlot++ % g_capturedD3D12Queues.size()];
    }
    return destination;
}

// 队列验证失败只暂停依赖呈现队列的回调，游戏列表仍使用自己的执行队列。
// An invalid queue suspends presentation callbacks only. Game lists use their own execution queue.
bool StoreResizePresentQueues(std::uintptr_t identity, ResizeQueues next) {
    std::lock_guard lock(g_capturedD3D12QueueMutex);
    for (auto& captured : g_capturedD3D12Queues) {
        if (auto* state = captured.ForChain(identity)) {
            captured.revision = g_captureRevision.fetch_add(1, std::memory_order_release) + 1;
            std::swap(*state, next);
            return true;
        }
    }
    return false;
}

// 交换链钩子状态位：两种 Resize 入口以及颜色空间通知
// Swap-chain hook status bits: both resize entries and color-space notifications
constexpr std::uint32_t kSwapChainResizeHook = 0x04u;
constexpr std::uint32_t kSwapChainResize1Hook = 0x08u;
constexpr std::uint32_t kSwapChainColorHook = 0x10u;

// ===== 全局引擎状态 =====
// ===== Global engine state =====
// 重叠的游戏列表必须隔离图集、上传区和围栏。只在已有列表未提交或资源仍忙时启用额外后端。
// Overlapping game lists need independent atlases, uploads and fences. Extra backends bind only while existing work is busy.
auto& g_backends = *new std::array<GpuBackend, GpuBackend::kFrameSlots>;
std::atomic<GpuBackend*> g_activeBackend{&g_backends.front()};
GpuBackend& CurrentBackend() noexcept { return *g_activeBackend.load(std::memory_order_acquire); }
std::timed_mutex g_overlayRenderMutex;
thread_local bool g_recordingOverlay = false;
struct RecordingScope {
    RecordingScope() { g_recordingOverlay = true; }
    ~RecordingScope() { g_recordingOverlay = false; }
    RecordingScope(const RecordingScope&) = delete;
    RecordingScope& operator=(const RecordingScope&) = delete;
};

std::mutex g_snapshotMutex;
DxgiPresentHookEngine::BackendSnapshot g_backendSnapshot;
struct PublishBackendOnExit {
    ~PublishBackendOnExit() {
        std::unique_lock lock(g_snapshotMutex, std::try_to_lock);
        if (!lock) return;
        const auto& backend = CurrentBackend();
        g_backendSnapshot = {backend.IsBound(), backend.IsBound(), backend.GetWidth(),
            backend.GetHeight(), backend.GetColorMode(), backend.GetPaperWhiteNits(),
            backend.IsGpuSubmitFailed()};
    }
};
std::mutex g_factoryHookMutex;
std::mutex g_gameSwapChainHookMutex;

// 帧准备和绘制回调
// Frame preparation and drawing callbacks
HMODULE g_selfModule = nullptr;
PresentFramePrepareCallback g_prepareCb;
PresentRenderCallback g_renderCb;
// 前向声明交换链补装入口，供 Present 路径按需补齐钩子。
// Forward-declare the swap-chain installation entry so the Present path can complete hooks on demand.
bool InstallRealSwapChainHooks(IDXGISwapChain* swapChain, bool forceRetry);

// 交换链钩子槽位的当前目标地址；后台校验靠它判断虚表或槽位是否被帧生成代理改写
// Current target addresses of the swap-chain hook slots; background verification uses them to detect vtable or slot rewrites by a frame-generation proxy
struct SwapChainHookSlots {
    const void* resize = nullptr;
    const void* resize1 = nullptr;
    const void* color = nullptr;
    bool operator==(const SwapChainHookSlots&) const = default;
};

// 每条交换链独立记录安装结果。创建时强制刷新，热路径只读取当前对象的虚表指针。
// Cache per chain and vtable. Factory captures always refresh even when an address is reused.
struct SwapChainHookCache {
    struct Entry {
        IDXGISwapChain* chain = nullptr;
        const void* table = nullptr;
        bool drawable = false;
        ULONGLONG retryAfter = 0;
        SwapChainHookSlots slots{};
    };
    std::array<Entry, kMaxCapturedQueues * 2> entries{};
    std::size_t next = 0;

    Entry* Find(IDXGISwapChain* chain, const void* table) {
        for (auto& entry : entries) {
            if (entry.chain == chain && entry.table == table) return &entry;
        }
        return nullptr;
    }

    void Record(IDXGISwapChain* chain, const void* table, bool drawable, ULONGLONG now,
                const SwapChainHookSlots& slots) {
        auto* entry = Find(chain, table);
        if (!entry) entry = &entries[next++ % entries.size()];
        *entry = {chain, table, drawable, drawable ? 0 : now + 1000, slots};
    }
};
SwapChainHookCache g_chainHooks; // g_gameSwapChainHookMutex

// 后台校验节拍与诊断限频状态
// Background verification cadence and diagnostic rate-limit state
std::atomic<ULONGLONG> g_swapChainIntegrityPollTick{0};
std::atomic<ULONGLONG> g_swapChainRebindLogTick{0};

struct HookSnapshot {
    IDXGISwapChain* key = nullptr; // Opaque cache key. Never dereferenced after capture.
    std::uintptr_t identity = 0;
    const void* table = nullptr;
    SwapChainHookSlots slots{};
    std::uint64_t revision = 0;
};

void ReleasePresentRenderersForSwapChainReplacement(HWND window, IDXGISwapChain* chain);

// 先释放旧交换链，避免阻止翻转链重建。保留尺寸和队列，失败后仍可向已验证的游戏附件绘制。
// Release the old flip chain before creation. Retain dimensions and queue to keep drawing to verified game attachments on failure.
std::uint64_t BeginWindowReplacement(HWND window) {
    if (!window) return 0;
    std::array<SwapChainWatch, kMaxCapturedQueues> dropped{};
    std::size_t count = 0;
    std::uint64_t ticket = 0;
    {
        std::lock_guard lock(g_capturedD3D12QueueMutex);
        for (auto& capture : g_capturedD3D12Queues) {
            if (capture.outputWindow != window || capture.replacing) continue;
            if (capture.appWatch.chain) dropped[count++] = std::move(capture.appWatch);
            if (ticket == 0) {
                ticket = g_captureRevision.fetch_add(1, std::memory_order_acq_rel) + 1;
            }
            capture.replacing = ticket;
        }
    }
    for (std::size_t i = 0; i < count; ++i) {
        auto* chain = dropped[i].chain.Get();
        ReleasePresentRenderersForSwapChainReplacement(window, chain);
        DXGI_SWAP_CHAIN_DESC desc{};
        if (SUCCEEDED(chain->GetDesc(&desc))) {
            std::lock_guard lock(g_capturedD3D12QueueMutex);
            for (auto& capture : g_capturedD3D12Queues)
                if (capture.replacing == ticket) capture.display = desc;
        }
    }
    return ticket;
}

void FinishWindowReplacement(std::uint64_t ticket, bool created) {
    if (!ticket) return;
    RetiredCaptures retired;
    {
        std::lock_guard lock(g_capturedD3D12QueueMutex);
        for (auto& capture : g_capturedD3D12Queues) {
            if (capture.replacing != ticket) continue;
            capture.replacing = 0;
            if (created) retired.Take(capture);
            else capture.revision = g_captureRevision.fetch_add(1, std::memory_order_release) + 1;
        }
    }
}

// 只从游戏再次传入的有效接口恢复监听。已释放的交换链地址仅用于核对身份。
// Restore a watch only from a live interface supplied by the game. Retired addresses are identity keys only.
bool ObserveLiveChain(IDXGISwapChain* chain, std::uintptr_t identity, HWND window, bool resized = false) {
    if (!identity || !window || !OwnsNativeWindow(window)) return false;
    auto matches = [&](const CapturedD3D12Queue& item) {
        return !item.replacing && item.outputWindow == window && item.appSwapChainIdentity == identity;
    };
    {
        std::lock_guard lock(g_capturedD3D12QueueMutex);
        auto& table = g_capturedD3D12Queues;
        const auto row = std::find_if(table.begin(), table.end(), matches);
        if (row == table.end()) return false;
        if (resized) row->revision = g_captureRevision.fetch_add(1, std::memory_order_release) + 1;
        if (row->appWatch.chain) return true;
    }
    SwapChainWatch watch;
    watch.AttachViews(chain);
    std::lock_guard lock(g_capturedD3D12QueueMutex);
    for (auto& item : g_capturedD3D12Queues) {
        if (!matches(item)) continue;
        if (!item.appWatch.chain) {
            item.appWatch = std::move(watch);
            item.revision = g_captureRevision.fetch_add(1, std::memory_order_release) + 1;
        }
        return true;
    }
    return false;
}

std::atomic<int> g_resizeInProgress{0};
std::atomic<HWND> g_overlayGameWindow{nullptr};

std::atomic<bool> g_firstCaptureLogged{false};

// 最近一帧的呈现统计：帧序号单调递增，QPC 在原 Present 之前读取，帧间隔用于帧率显示
// Latest present statistics: the frame index increases monotonically, the QPC is read before the original Present and the interval feeds the frame-rate display
FrameStats g_frameStats;

// 帧号计数器：每个被接受的呈现帧递增 1，只增不减，不受帧统计快照重置影响，供 get_frame_counter 读取
// Frame counter: incremented once per accepted present, only grows and is unaffected by frame-stats resets; read by get_frame_counter
std::atomic<std::uint64_t> g_presentedFrameCounter{0};

// 各层钩子安装状态掩码（位含义见各安装处注释）
// Per-layer hook installation status masks (bit meanings documented at the install sites)
std::atomic<std::uint32_t> g_dxgiExportHookStatusMask{0};
std::atomic<std::uint32_t> g_dxgiFactoryMethodHookStatusMask{0};
std::atomic<std::uint32_t> g_dxgiSwapChainHookStatusMask{0};
std::atomic<HRESULT> g_dxgiFactoryProbeResult{E_NOINTERFACE};
// 工作线程只读取最近的到期时间，导出状态和探测时间由引导锁保护。
// The worker reads only the nearest deadline. The bootstrap mutex guards export state and probe timing.
std::atomic<ULONGLONG> g_nextBootstrapTick{0};
std::array<DxgiBootstrapExport, 3> g_factoryExports{};
DxgiBootstrapExport g_xefgTagExport{};
ULONGLONG g_nativeProbeAfter = 0;
std::atomic<bool> g_xefgLoaded{false};

// 加载器回调只比较模块名并通过 ntdll 唤醒工作线程；实际安装在加载器锁外执行。
// The loader callback only compares the module name and wakes the worker through ntdll; installation runs outside the loader lock.
struct ModuleNotificationData {
    ULONG flags;
    const UNICODE_STRING* fullName;
    const UNICODE_STRING* baseName;
    void* base;
    ULONG size;
};
using RegisterNotificationFn = NTSTATUS(NTAPI*)(ULONG, void(NTAPI*)(ULONG, const ModuleNotificationData*, void*), void*, void**);
using UnregisterNotificationFn = NTSTATUS(NTAPI*)(void*);
using SignalEventFn = NTSTATUS(NTAPI*)(HANDLE, LONG*);
HANDLE g_moduleWake = nullptr;
void* g_moduleNotification = nullptr;
UnregisterNotificationFn g_unregisterNotification = nullptr;
SignalEventFn g_signalModuleEvent = nullptr;
HMODULE g_xefgRetained = nullptr;
HMODULE g_dxgiRetained = nullptr;
bool g_nativeProbeAllowed = false;
std::mutex g_bootstrapMutex;
// 序列化引擎 Stop 调用：持锁期间观测到 TeardownStarted 只可能来自上一次失败的尝试，因此允许重试
// Serializes engine Stop calls: while this lock is held, an observed TeardownStarted state can only come from a previous failed attempt, so a retry is allowed
std::mutex g_engineStopMutex;

void NTAPI OnModuleLoaded(ULONG reason, const ModuleNotificationData* data, void*) {
    cmm::OnModuleLoadNotification(reason, data);
    if (reason != 1 || !data || !data->baseName || !data->baseName->Buffer) return;
    const auto matches = [&](const wchar_t* expected, std::size_t expectedLen) {
        if (data->baseName->Length != expectedLen * sizeof(wchar_t)) return false;
        for (std::size_t i = 0; i < expectedLen; ++i) {
            auto c = data->baseName->Buffer[i];
            if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
            if (c != expected[i]) return false;
        }
        return true;
    };
    constexpr wchar_t kXefg[] = L"libxess_fg.dll";
    constexpr wchar_t kDxgi[] = L"dxgi.dll";
    if (!matches(kXefg, std::size(kXefg) - 1) &&
        !matches(kDxgi, std::size(kDxgi) - 1)) {
        return;
    }
    if (g_signalModuleEvent && g_moduleWake) g_signalModuleEvent(g_moduleWake, nullptr);
}

void StartModuleNotifications() {
    const auto ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto subscribe = reinterpret_cast<RegisterNotificationFn>(GetProcAddress(ntdll, "LdrRegisterDllNotification"));
    g_unregisterNotification = reinterpret_cast<UnregisterNotificationFn>(GetProcAddress(ntdll, "LdrUnregisterDllNotification"));
    g_signalModuleEvent = reinterpret_cast<SignalEventFn>(GetProcAddress(ntdll, "NtSetEvent"));
    // 菜单可能晚于游戏初始化加载，先捕获最终库存再安装持续加载通知
    // The menu may load after game initialization, so capture the final inventory before installing continuing load notifications
    cmm::CaptureModuleInventory();
    if (!subscribe || !g_unregisterNotification || !g_signalModuleEvent) return;
    g_moduleWake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (g_moduleWake && subscribe(0, &OnModuleLoaded, nullptr, &g_moduleNotification) < 0) {
        CloseHandle(g_moduleWake);
        g_moduleWake = nullptr;
    }
}

void StopModuleNotifications() {
    if (g_moduleNotification) g_unregisterNotification(g_moduleNotification);
    g_moduleNotification = nullptr;
    if (g_moduleWake) CloseHandle(g_moduleWake);
    g_moduleWake = nullptr;
}

// SetColorSpace1 记录的颜色空间提示：目标交换链、颜色空间值与有效标志
// Color-space hint recorded from SetColorSpace1: target swap chain, color-space value, and validity flag
std::uintptr_t g_presentColorSpaceHintIdentity = 0;
std::atomic<int> g_presentColorSpaceHint{
    DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709};
std::atomic<int> g_presentColorSpaceHintValid{0};

// Present 入口累计调用次数：宿主用它判断我们的钩子是否真的进入了调用链
// CreateSwapChain 嵌套深度：帧生成层在游戏 CreateSwapChain 内创建的底层真交换链由内层路径跳过捕获
// CreateSwapChain nesting depth: underlying real swap chains created inside an outer CreateSwapChain by frame-generation layers are skipped from capture
thread_local int g_createSwapChainDepth = 0;

// ===== 函数指针与 FunctionHook 槽 =====
// ===== Function pointer typedefs and FunctionHook slots =====
// 各被钩 DXGI 入口的原始函数指针类型
// Original function pointer types for the hooked DXGI entry points
using CreateDxgiFactoryFn = HRESULT(WINAPI*)(REFIID, void**);
using CreateDxgiFactory1Fn = HRESULT(WINAPI*)(REFIID, void**);
using CreateDxgiFactory2Fn = HRESULT(WINAPI*)(UINT, REFIID, void**);
using CreateSwapChainFn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
using CreateSwapChainForHwndFn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);
using CreateSwapChainForCoreWindowFn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGIFactory2*, IUnknown*, IUnknown*, const DXGI_SWAP_CHAIN_DESC1*,
    IDXGIOutput*, IDXGISwapChain1**);
using CreateSwapChainForCompositionFn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGIFactory2*, IUnknown*, const DXGI_SWAP_CHAIN_DESC1*, IDXGIOutput*,
    IDXGISwapChain1**);
using DxgiResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using DxgiResizeBuffers1Fn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT, const UINT*,
    IUnknown* const*);
using DxgiSetColorSpaceFn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGISwapChain3*, DXGI_COLOR_SPACE_TYPE);

// 各钩子的 FunctionHook 槽（MinHook 目标与原函数保存处）
// FunctionHook slots for each hook (MinHook targets and saved originals)
FunctionHook g_createDxgiFactoryExportHook{};
FunctionHook g_createDxgiFactory1ExportHook{};
FunctionHook g_createDxgiFactory2ExportHook{};
FunctionHook g_xefgTagHook{};
using XefgTagFn = int(__cdecl*)(void*, ID3D12CommandList*, unsigned, const void*);
XefgTagFn g_originalTag = nullptr;
ui_trace::Trace g_uiTrace;
bool g_traceXe = false;

int __cdecl TraceXeResource(void* context, ID3D12CommandList* list, unsigned id, const void* data) {
    ScopedRuntimeHookCall call;
    if (data) {
        const auto tag = ui_trace::Snapshot(context, list, id, data);
        native_ui::Tag(tag.type, reinterpret_cast<ID3D12Resource*>(tag.resource));
    }
    if (!g_traceXe) return g_originalTag(context, list, id, data);
    const auto index = g_uiTrace.Reserve();
    if (index >= ui_trace::Trace::capacity) return g_originalTag(context, list, id, data);
    auto event = ui_trace::Snapshot(context, list, id, data);
    event.uiRelation = native_ui::ObserveTag(list, reinterpret_cast<ID3D12Resource*>(event.resource));
    const int result = g_originalTag(context, list, id, data);
    g_uiTrace.Publish(index, event, result);
    return result;
}

void FlushUiTrace() {
    if (!g_traceXe) return;
    g_uiTrace.Drain([](unsigned seq, const ui_trace::Event& e) {
        LogInfo("xe_trace seq=%u tid=%lu ctx=%llu id=%u type=%u list=%llu resource=%llu validity=%u "
                "origin=%u,%u size=%ux%u state=0x%x result=%d ui_relation=%u", seq, e.thread,
                static_cast<unsigned long long>(e.context), e.present, e.type,
                static_cast<unsigned long long>(e.list), static_cast<unsigned long long>(e.resource),
                e.validity, e.x, e.y, e.width, e.height, e.state, e.result, e.uiRelation);
    });
}

// 原始函数指针保存处（由 MinHook 在安装时填写）
// Saved original function pointers (filled by MinHook at install time)
CreateDxgiFactoryFn g_originalCreateDxgiFactory = nullptr;
CreateDxgiFactory1Fn g_originalCreateDxgiFactory1 = nullptr;
CreateDxgiFactory2Fn g_originalCreateDxgiFactory2 = nullptr;

// 颜色通知可能从驱动内部重入。只交接数值，锁内不调用任何外部接口。
// A color notification may re-enter from the driver. Hand off values without calling external APIs under this lock.
std::mutex g_colorUpdateMutex;
std::atomic<bool> g_colorUpdatePending{false};
std::uintptr_t g_pendingColorChain = 0;
DXGI_COLOR_SPACE_TYPE g_pendingColor = DXGI_COLOR_SPACE_CUSTOM;

void ApplyPendingColor(std::uintptr_t identity, std::uintptr_t pairedIdentity) {
    if (!g_colorUpdatePending.load(std::memory_order_acquire)) return;
    DXGI_COLOR_SPACE_TYPE color;
    {
        std::unique_lock lock(g_colorUpdateMutex, std::try_to_lock);
        if (!lock || !g_colorUpdatePending.load(std::memory_order_relaxed)) return;
        if (g_pendingColorChain != identity && g_pendingColorChain != pairedIdentity) return;
        g_presentColorSpaceHintIdentity = g_pendingColorChain;
        color = g_pendingColor;
        g_colorUpdatePending.store(false, std::memory_order_release);
    }
    const bool supported = IsSupportedPresentColorSpace(color);
    g_presentColorSpaceHint.store(static_cast<int>(color), std::memory_order_release);
    g_presentColorSpaceHintValid.store(supported ? 1 : 0, std::memory_order_release);
    for (auto& backend : g_backends) backend.RefreshBoundColorSpace(identity, color, supported);
}

// 工厂替换前只通知需要交换链的模组。宿主纹理不持有后台缓冲，按各自围栏复用。
// Notify swap-chain clients before replacement. Host textures hold no back buffers and retain their own fences.
void ReleasePresentRenderersForSwapChainReplacement(HWND window, IDXGISwapChain* chain) {
    if (g_recordingOverlay || !chain) return;
    RecordingScope recording;
    std::lock_guard lock(g_overlayRenderMutex);
    auto& backend = CurrentBackend();
    if (backend.GetBoundWindow() == window) backend.BeforeResize(chain);
}
void RecordApplicationFrame(std::uintptr_t identity, HWND window) {
    LARGE_INTEGER now{}, frequency{};
    FrameStats::Snapshot sample;
    const auto hwnd = reinterpret_cast<std::uintptr_t>(window);
    if (!QueryPerformanceCounter(&now) || !QueryPerformanceFrequency(&frequency) ||
        !g_frameStats.Record(identity, hwnd, hwnd, false, now.QuadPart, frequency.QuadPart, &sample)) return;
    g_presentedFrameCounter.fetch_add(1, std::memory_order_relaxed);
    Diagnostics::Instance().Tick(sample.index, sample.rawSeconds);
}

// 游戏列表封口前录制本次 UI，不重用前帧批次。
// Record the current UI before the game closes its list. Never reuse an earlier batch.
std::atomic<unsigned> g_uiSubmissions{}, g_uiFrames{}, g_uiSkipped{}, g_uiFailures{};
std::atomic<unsigned> g_uiIdle{}, g_uiBusy{};
std::atomic<unsigned> g_uiWindowMiss{}, g_uiMultiSelected{}, g_uiAttachmentMiss{};

// 原生 UI 只认游戏进程中由主程序注册的窗口类。显示状态不改变归属。
// Native UI follows windows registered by the game executable in this process regardless of visibility.
bool OwnsNativeWindow(HWND window) noexcept {
    DWORD pid = 0;
    return window && GetWindowThreadProcessId(window, &pid) && pid == GetCurrentProcessId() &&
           reinterpret_cast<HMODULE>(GetClassLongPtrW(window, GCLP_HMODULE)) == GetModuleHandleW(nullptr);
}

GpuBackend* PendingBackend(ID3D12CommandList* list) noexcept {
    if (!list) return nullptr;
    for (auto& backend : g_backends)
        if (backend.PendingUiList() == list) return &backend;
    return nullptr;
}

GpuBackend* SelectUiBackend(const PresentTarget& target, DXGI_FORMAT format) {
    GpuBackend* reusable = nullptr;
    for (auto& backend : g_backends) {
        if (backend.PendingUiList()) continue;
        if (backend.MatchesOutput(target, format) && backend.HasFreeUiSlot()) return &backend;
        if (!reusable && backend.ReadyToRebind()) reusable = &backend;
    }
    return reusable;
}

// 临时重叠的列表结束后，回收一个完整帧槽周期内未复用且围栏已完成的额外资源。
// Retire idle resources after a full frame-slot cycle without reuse following overlapping lists.
void RetireIdleBackends(GpuBackend* active) {
    static std::array<unsigned, GpuBackend::kFrameSlots> unused{};
    for (std::size_t i = 0; i < g_backends.size(); ++i) {
        auto& backend = g_backends[i];
        if (&backend == active || !backend.GetBoundWindow() || backend.PendingUiList()) unused[i] = 0;
        else if (++unused[i] >= GpuBackend::kFrameSlots && backend.TryReleaseGpuResourcesWithoutWait(false))
            unused[i] = 0;
    }
}

void BeforeGameUiExecute(ID3D12CommandList* list, ID3D12CommandQueue* queue) noexcept {
    if (g_recordingOverlay || !PendingBackend(list)) return;
    RecordingScope recording;
    std::lock_guard lock(g_overlayRenderMutex);
    if (auto* backend = PendingBackend(list); backend && !backend->PrepareUiQueue(queue)) ++g_uiFailures;
}

void FinishGameUi(ID3D12CommandList* list, ID3D12CommandQueue* queue) noexcept {
    if (g_recordingOverlay || !PendingBackend(list)) return;
    RecordingScope recording;
    std::lock_guard lock(g_overlayRenderMutex);
    auto* backend = PendingBackend(list);
    if (!backend) return;
    if (backend->FinishUiList(list, queue)) {
        if (!g_uiSubmissions.fetch_add(1, std::memory_order_relaxed))
            LogInfo("native_ui_inserted=1 source=game_list present_fallback=0 dcomp_fallback=0");
    } else if (!queue) {
        ++g_uiSkipped;
    } else if (backend->IsGpuSubmitFailed()) {
        ++g_uiFailures;
    }
}

void InsertAfterGameUi(ID3D12GraphicsCommandList* list, std::span<const native_ui::Candidate> outputs) noexcept {
    if (!native_ui::Active() || !list || outputs.empty()) return;
    if (g_recordingOverlay || list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT ||
        g_resizeInProgress.load(std::memory_order_acquire)) { ++g_uiSkipped; return; }
    try {
        RecordingScope recording;
        std::lock_guard lock(g_overlayRenderMutex);
        if (PendingBackend(list) || g_resizeInProgress.load(std::memory_order_acquire)) {
            ++g_uiSkipped;
            return;
        }
        auto target = SelectPresentTarget(g_overlayGameWindow.load(std::memory_order_acquire));
        const auto& windowDesc = target.display;
        const HWND window = windowDesc.OutputWindow;
        const auto identity = target.identity;
        if (!window) { ++g_uiWindowMiss; ++g_uiSkipped; return; }
        target.uiList = list;
        auto* queue = target.queue.Get();
        if (!target.Current("ui_output")) { ++g_uiSkipped; return; }
        const bool xe = GetModuleHandleW(L"libxess_fg.dll") != nullptr;
        D3D12_RESOURCE_DESC desc{};
        DXGI_FORMAT viewFormat = DXGI_FORMAT_UNKNOWN;
        Microsoft::WRL::ComPtr<ID3D12Resource> selected;
        const native_ui::Candidate* choice = nullptr;
        Microsoft::WRL::ComPtr<ID3D12Device> device, recordingDevice;
        const bool sameDevice = SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&device))) &&
            SUCCEEDED(list->GetDevice(IID_PPV_ARGS(&recordingDevice))) &&
            SameCanonicalComIdentity(device.Get(), recordingDevice.Get());
        // 先按写入顺序筛选全屏颜色，跳过菜单遮罩和小尺寸中间层，每张列表只准备一次。
        // Filter ordered colors to skip masks and smaller intermediates. Prepare only once per list.
        for (const auto& candidate : outputs) {
            selected.Attach(candidate.Acquire());
            if (!selected) continue;
            desc = selected->GetDesc();
            viewFormat = GpuBackend::UiViewFormat(desc.Format);
            if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
                desc.DepthOrArraySize != 1 || desc.MipLevels != 1 || desc.SampleDesc.Count != 1 ||
                !(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) ||
                desc.Width != windowDesc.BufferDesc.Width || desc.Height != windowDesc.BufferDesc.Height ||
                viewFormat == DXGI_FORMAT_UNKNOWN || !sameDevice) continue;
            choice = &candidate;
            break;
        }
        if (!choice) {
            ++g_uiAttachmentMiss;
            ++g_uiSkipped;
            static std::atomic<bool> logged{};
            if (!logged.exchange(true)) LogWarn("native_ui_reject=attachment size=%llux%u format=%u flags=%u display=%ux%u format=%u view=%u same_device=%d samples=%u mips=%u slices=%u",
                desc.Width, desc.Height, unsigned(desc.Format), unsigned(desc.Flags),
                windowDesc.BufferDesc.Width, windowDesc.BufferDesc.Height, unsigned(windowDesc.BufferDesc.Format),
                unsigned(viewFormat), sameDevice, desc.SampleDesc.Count, desc.MipLevels, desc.DepthOrArraySize);
            return;
        }
        // 保持在游戏原生命令列表上绘制；仅当同一录制已经在 UI Pass 之后释放了当前图像时，才使用该完成输出
        // Stay on the native list. Use its completed output only when this same
        // recording already released the exact current image after the UI pass.
        auto state = choice->state;
        bool inlineOutput = false;
        if (const auto* t = choice->handoff; t && t->cursor) {
            Microsoft::WRL::ComPtr<ID3D12Resource> image;
            if (target.chain && (!target.perBuffer ||
                SameCanonicalComIdentity(queue, target.presentQueue.Get())) &&
                (target.chain3 || SUCCEEDED(target.retained.As(&target.chain3)))) {
                const auto index = target.chain3->GetCurrentBackBufferIndex();
                if (index < windowDesc.BufferCount &&
                    SUCCEEDED(target.chain->GetBuffer(index, IID_PPV_ARGS(&image))) && image) {
                    if (t->Released(image.Get()) && !SameCanonicalComIdentity(image.Get(), selected.Get()) &&
                        target.chain3->GetCurrentBackBufferIndex() == index && target.Current("ui_handoff")) {
                        const auto imageDesc = image->GetDesc();
                        const auto view = GpuBackend::UiViewFormat(imageDesc.Format);
                        Microsoft::WRL::ComPtr<ID3D12Device> owner;
                        if (imageDesc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                            imageDesc.Width == desc.Width && imageDesc.Height == desc.Height &&
                            imageDesc.MipLevels == 1 && imageDesc.DepthOrArraySize == 1 &&
                            imageDesc.SampleDesc.Count == 1 && view != DXGI_FORMAT_UNKNOWN &&
                            (imageDesc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) &&
                            SUCCEEDED(image->GetDevice(IID_PPV_ARGS(&owner))) &&
                            SameCanonicalComIdentity(owner.Get(), device.Get())) {
                            selected = std::move(image);
                            inlineOutput = true;
                            desc = imageDesc;
                            viewFormat = view;
                            state = D3D12_RESOURCE_STATE_PRESENT;
                            static std::atomic<bool> logged{};
                            if (!logged.exchange(true))
                                LogInfo("native_ui_handoff=inline_output format=%u", unsigned(desc.Format));
                        }
                    }
                }
            }
        }
        auto* output = selected.Get();
        const auto scope = choice->scope;
        if (outputs.size() > 1 && !g_uiMultiSelected.fetch_add(1, std::memory_order_relaxed))
            LogInfo("native_ui_multi candidates=%zu selected=%td state=0x%x size=%llux%u format=%u",
                    outputs.size(), choice - outputs.data(), unsigned(state), desc.Width, desc.Height, unsigned(desc.Format));
        target.uiColor = output;
        target.uiState = state;
        g_overlayGameWindow.store(window, std::memory_order_release);
        if (!g_uiFrames.fetch_add(1, std::memory_order_relaxed))
            LogInfo("native_ui_frame=1 source=game_list xe=%d state=0x%x size=%llux%u format=%u view=%u scope=%llu thread=%lu",
                    xe, unsigned(state), desc.Width, desc.Height, unsigned(desc.Format), unsigned(viewFormat),
                    scope, GetCurrentThreadId());
        PublishBackendOnExit publish;
        RecordApplicationFrame(identity, window);
        ApplyPendingColor(identity, 0);
        if (!g_prepareCb || !g_prepareCb(window)) {
            RetireIdleBackends(&CurrentBackend());
            ++g_uiIdle;
            return;
        }
        if (!target.Current("ui_prepare")) { ++g_uiSkipped; return; }
        auto* backend = SelectUiBackend(target, viewFormat);
        if (!backend) { ++g_uiBusy; ++g_uiSkipped; return; }
        if (!backend->MatchesOutput(target, viewFormat)) {
            const bool hint = g_presentColorSpaceHintValid.load() && g_presentColorSpaceHintIdentity == identity;
            queue->AddRef();
            if (!backend->BindD3D12(target.chain, queue,
                    static_cast<DXGI_COLOR_SPACE_TYPE>(g_presentColorSpaceHint.load()), hint, output, &windowDesc)) {
                if (!g_uiFailures.fetch_add(1)) LogWarn("native_ui_bind_failed=1");
                return;
            }
        }
        g_activeBackend.store(backend, std::memory_order_release);
        RetireIdleBackends(backend);
        menuDrawSample = {};
        const bool submitted = backend->RenderAndSubmit(target, g_selfModule, g_renderCb);
        // 比较菜单批次与本帧选中的颜色附件。只记录交接证据，不能据此断言显示器已呈现。
        // Correlate the menu batch with this frame's selected attachment. Handoff evidence does not prove display.
        if (menuDrawSample.rendered) {
            static ULONGLONG nextSample = 0;
            const auto now = GetTickCount64();
            if (now >= nextSample) {
                nextSample = now + 2000;
                LogInfo("native_ui_menu instances=%zu peak_alpha=%.3f excluded=%d recorded=%d "
                        "target=%s state=0x%x format=%u size=%llux%u releases=%u chain=%d per_buffer=%d",
                        menuDrawSample.instances, menuDrawSample.peakAlpha, int(menuDrawSample.excluded),
                        int(submitted && backend->PendingUiList() == list), inlineOutput ? "inline_output" : "ui_color",
                        unsigned(state), unsigned(viewFormat), desc.Width, desc.Height,
                        choice->handoff ? choice->handoff->cursor : 0u, int(target.chain != nullptr), int(target.perBuffer));
            }
        }
        if (submitted && !backend->IsGpuSubmitFailed()) {
            if (nativeOnlyFrame) {
                static std::atomic<bool> logged{};
                if (!logged.exchange(true)) LogInfo("native_ui_callback_only=1");
            } else if (backend->PendingUiList() == list) {
                static std::atomic<bool> recorded{};
                if (!recorded.exchange(true))
                    LogInfo("native_ui_recorded=1 source=game_list xe=%d state=0x%x hud_only=%d",
                            xe, unsigned(state), nativeHudOnlyFrame);
            }
        } else if (backend->IsGpuSubmitFailed()) {
            if (!g_uiFailures.fetch_add(1)) LogWarn("native_ui_submit_failed=1");
        } else {
            ++g_uiSkipped;
        }
    } catch (...) {
        if (!g_uiFailures.fetch_add(1)) LogWarn("native_ui_frame_exception=1");
    }
}

// 只记录成功请求，在下一次匹配的呈现中更新颜色状态。
// Record successful requests and update color state on the next matching present.
HRESULT STDMETHODCALLTYPE SetColorSpace1Hook(DxgiSetColorSpaceFn original,
    IDXGISwapChain3* swapChain, DXGI_COLOR_SPACE_TYPE colorSpace) {
    ScopedRuntimeHookCall hookCall;
    const HRESULT result = original ? original(swapChain, colorSpace) : E_FAIL;
    if (swapChain && SUCCEEDED(result)) {
        const HWND window = GetSwapChainWindow(swapChain);
        if (window != g_overlayGameWindow.load(std::memory_order_acquire)) return result;
        const auto identity = CanonicalComIdentityToken(swapChain);
        if (!ObserveLiveChain(swapChain, identity, window)) return result;
        std::lock_guard lock(g_colorUpdateMutex);
        g_pendingColorChain = identity;
        g_pendingColor = colorSpace;
        g_colorUpdatePending.store(true, std::memory_order_release);
    }
    return result;
}

// 禁止新提交，等已进入的录制释放后台缓冲。原始调用独占返回值。
// Gate new submissions and drain CPU back-buffer owners. Only DXGI decides the result.
bool BeginPresentResize(IDXGISwapChain* swapChain) {
    const HWND gameWindow = g_overlayGameWindow.load(std::memory_order_acquire);
    if (!swapChain || !gameWindow ||
        (g_dxgiSwapChainHookStatusMask.load(std::memory_order_acquire) &
         (kSwapChainResizeHook | kSwapChainResize1Hook)) == 0 ||
        !IsRuntimeHooksActive() ||
        GetSwapChainWindow(swapChain) != gameWindow ||
        !ObserveLiveChain(swapChain, CanonicalComIdentityToken(swapChain), gameWindow)) {
        return false;
    }
    g_resizeInProgress.fetch_add(1, std::memory_order_acq_rel);
    g_captureRevision.fetch_add(1, std::memory_order_acq_rel);
    if (!g_recordingOverlay) {
        RecordingScope recording;
        std::lock_guard lock(g_overlayRenderMutex);
        PublishBackendOnExit publish;
        auto& backend = CurrentBackend();
        if (backend.GetBoundWindow() == gameWindow) backend.BeforeResize(swapChain);
    }
    return true;
}

// ResizeBuffers1 成功后捕获逐缓冲 present 队列：逐个 QI 为 ID3D12CommandQueue、解包 Streamline、校验 DIRECT 类型与设备匹配
// After ResizeBuffers1 succeeds, capture the per-back-buffer present queues: QI each to ID3D12CommandQueue, unwrap Streamline, verify DIRECT type and device match
void CaptureResizePresentQueues(IDXGISwapChain3* swapChain, UINT bufferCount,
                                IUnknown* const* presentQueues) {
    if (!swapChain) return;
    // 零表示沿用现有缓冲数，不能把零长度数组当成一次无效的队列替换。
    // Zero preserves the buffer count. A zero-length array does not invalidate the current queue mapping.
    if (!bufferCount) return;
    ResizeQueues next;
    next.observed = true;
    bool valid = presentQueues && bufferCount <= next.buffers.size();
    // 逐个校验 present 队列，任一失败则整组作废
    // Validate each present queue; any failure invalidates the whole set
    for (UINT index = 0; valid && index < bufferCount; ++index) {
        ID3D12CommandQueue* queue = nullptr;
        if (!presentQueues[index] ||
            FAILED(presentQueues[index]->QueryInterface(
                __uuidof(ID3D12CommandQueue),
                reinterpret_cast<void**>(&queue))) ||
            !queue) {
            valid = false;
            break;
        }
        if (ID3D12CommandQueue* nativeAlias =
                TryUnwrapStreamlineNativeInterface(queue)) {
            queue->Release();
            queue = nativeAlias;
        }
        if (queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT ||
            !QueueMatchesSwapChainDevice(swapChain, queue)) {
            queue->Release();
            valid = false;
            break;
        }
        next.buffers[index].Attach(queue);
    }
    if (valid) next.count = bufferCount;
    else next.buffers = {};
    if (StoreResizePresentQueues(CanonicalComIdentityToken(swapChain), std::move(next))) {
        LogInfo("resize_buffers1_present_queues=%s; requested_count=%u; captured_count=%u; skip_present_layers=%d",
                valid ? "updated" : "unusable", bufferCount, valid ? bufferCount : 0u, valid ? 0 : 1);
    }
}

void ResetResizePresentQueues(IDXGISwapChain* swapChain) {
    if (swapChain) StoreResizePresentQueues(CanonicalComIdentityToken(swapChain), {});
}

struct ResizeScope {
    explicit ResizeScope(IDXGISwapChain* chain) : tracked(BeginPresentResize(chain)) {}
    ~ResizeScope() { if (tracked) g_resizeInProgress.fetch_sub(1, std::memory_order_acq_rel); }
    ResizeScope(const ResizeScope&) = delete;
    ResizeScope& operator=(const ResizeScope&) = delete;
    const bool tracked;
};

// 窗口可见前也可能重建资源，清除旧 UI 证据。
// Invalidate stale UI evidence even when resources change before the window becomes visible.
void RefreshNativeBuffers(IDXGISwapChain* chain) {
    if (!chain) return;
    const auto window = GetSwapChainWindow(chain);
    const auto game = g_overlayGameWindow.load(std::memory_order_acquire);
    if (game && window != game) return;
    if (ObserveLiveChain(chain, CanonicalComIdentityToken(chain), window, true) && native_ui::Active())
        native_ui::ResetTargets();
}

HRESULT STDMETHODCALLTYPE ResizeBuffersHook(DxgiResizeBuffersFn original, IDXGISwapChain* swapChain,
                                            UINT bufferCount, UINT width,
                                            UINT height, DXGI_FORMAT format,
                                            UINT flags) {
    ScopedRuntimeHookCall hookCall;
    ResizeScope resize(swapChain);
    const HRESULT result =
        original ? original(swapChain, bufferCount, width, height, format, flags)
                 : E_FAIL;
    if (resize.tracked || FAILED(result))
        LogInfo("ui_resize method=ResizeBuffers requested=%ux%u tracked=%d hr=0x%08X",
                width, height, resize.tracked, unsigned(result));
    if (SUCCEEDED(result)) {
        if (resize.tracked) ResetResizePresentQueues(swapChain);
        RefreshNativeBuffers(swapChain);
    }
    return result;
}

// IDXGISwapChain3::ResizeBuffers1 钩子：成功时额外捕获逐缓冲 present 队列
// IDXGISwapChain3::ResizeBuffers1 hook: on success also capture the per-back-buffer present queues
HRESULT STDMETHODCALLTYPE ResizeBuffers1Hook(DxgiResizeBuffers1Fn original,
    IDXGISwapChain3* swapChain, UINT bufferCount, UINT width, UINT height,
    DXGI_FORMAT format, UINT flags, const UINT* nodeMasks,
    IUnknown* const* presentQueues) {
    ScopedRuntimeHookCall hookCall;
    ResizeScope resize(swapChain);
    const HRESULT result = original
        ? original(swapChain, bufferCount, width, height, format, flags,
                   nodeMasks, presentQueues)
        : E_FAIL;
    if (resize.tracked || FAILED(result))
        LogInfo("ui_resize method=ResizeBuffers1 requested=%ux%u tracked=%d hr=0x%08X",
                width, height, resize.tracked, unsigned(result));
    if (SUCCEEDED(result)) {
        if (resize.tracked) CaptureResizePresentQueues(swapChain, bufferCount, presentQueues);
        RefreshNativeBuffers(swapChain);
    }
    return result;
}

// ===== SwapChain vtable 钩子的部分发布与补装 =====
// ===== Partial publication and retry of SwapChain vtable hooks =====
using ResizeHooks = MethodHookPool<DxgiResizeBuffersFn, &ResizeBuffersHook>;
using Resize1Hooks = MethodHookPool<DxgiResizeBuffers1Fn, &ResizeBuffers1Hook>;
using ColorHooks = MethodHookPool<DxgiSetColorSpaceFn, &SetColorSpace1Hook>;

bool PublishSwapChainHook(IDXGISwapChain* swapChain,
                          std::uint32_t hookBits,
                          std::uint32_t replacedBits) {
    if (!swapChain || hookBits == 0 || !IsRuntimeHooksActive()) {
        return false;
    }
    const std::uint32_t mask =
        g_dxgiSwapChainHookStatusMask.fetch_and(~replacedBits,
                                                std::memory_order_acq_rel);
    g_dxgiSwapChainHookStatusMask.fetch_or(hookBits, std::memory_order_acq_rel);
    const std::uint32_t publishedMask = (mask & ~replacedBits) | hookBits;
    if ((mask & hookBits) == hookBits) return true;
    LogInfo("swap_chain_hook_owner=1; mask=0x%x", publishedMask);
    return true;
}

// 只读已持有的接口，不在捕获锁内调用代理或安装钩子。
// Sample the referenced views without calling the proxy or installing hooks under the capture lock.
SwapChainHookSlots ReadSwapChainHookSlots(const SwapChainWatch& watch) {
    auto* v3 = watch.separate3 ? watch.separate3.Get() : watch.chain.Get();
    return {ReadVtableSlot(watch.chain.Get(), 13),
            watch.has3 ? ReadVtableSlot(v3, 39) : nullptr,
            watch.has3 ? ReadVtableSlot(v3, 38) : nullptr};
}

using HookSnapshots = std::array<HookSnapshot, kMaxCapturedQueues>;

HookSnapshots SnapshotSwapChainHooks() {
    HookSnapshots result{};
    RetiredCaptures expired;
    std::unique_lock lock(g_capturedD3D12QueueMutex, std::try_to_lock);
    if (!lock) return result;
    for (auto& capture : g_capturedD3D12Queues) {
        if (capture.outputWindow && !IsWindow(capture.outputWindow))
            expired.Take(capture);
    }
    const auto revision = g_captureRevision.load(std::memory_order_acquire);
    std::size_t count = 0;
    for (const auto& capture : g_capturedD3D12Queues) {
        if (!capture.appWatch.chain) continue;
        auto& item = result[count++];
        item.key = capture.appWatch.chain.Get();
        item.identity = capture.appSwapChainIdentity;
        item.revision = revision;
        std::memcpy(&item.table, item.key, sizeof(item.table));
        item.slots = ReadSwapChainHookSlots(capture.appWatch);
    }
    return result;
}

// 槽位目标已读取时的安装核心：给每个目标补装内联钩子并发布状态（调用方持有 g_gameSwapChainHookMutex）
// Installation core with slot targets already read: installs inline hooks on each target and publishes state (caller holds g_gameSwapChainHookMutex)
bool InstallRealSwapChainHooksLocked(IDXGISwapChain* swapChain, const void* table,
                                      const SwapChainHookSlots& slots) {
    std::uint32_t installedBits = 0;
    if (ResizeHooks::Install(const_cast<void*>(slots.resize))) {
        installedBits |= kSwapChainResizeHook;
    }
    if (slots.resize1 && Resize1Hooks::Install(const_cast<void*>(slots.resize1))) {
        installedBits |= kSwapChainResize1Hook;
    }
    if (slots.color && ColorHooks::Install(const_cast<void*>(slots.color))) {
        installedBits |= kSwapChainColorHook;
    }
    const std::uint32_t finalMask = installedBits;
    (void)PublishSwapChainHook(swapChain, finalMask, 0);
    const bool ready = (finalMask & (kSwapChainResizeHook | kSwapChainResize1Hook)) != 0;
    g_chainHooks.Record(swapChain, table, ready,
                        GetTickCount64(), slots);
    return ready;
}

bool InstallRealSwapChainHooks(IDXGISwapChain* swapChain, bool forceRetry) {
    if (!swapChain || !IsRuntimeHooksActive()) return false;
    std::unique_lock lock(g_gameSwapChainHookMutex, std::defer_lock);
    if (forceRetry) lock.lock();
    else if (!lock.try_lock()) return false;
    if (!IsRuntimeHooksActive()) return false;
    const void* table = nullptr;
    std::memcpy(&table, swapChain, sizeof(table));
    if (!forceRetry) {
        if (auto* known = g_chainHooks.Find(swapChain, table)) {
            if (known->drawable || GetTickCount64() < known->retryAfter) return known->drawable;
        }
    }
    SwapChainWatch watch;
    watch.AttachViews(swapChain);
    return InstallRealSwapChainHooksLocked(swapChain, table, ReadSwapChainHookSlots(watch));
}

bool VerifyWatchedSwapChainHook(const HookSnapshot& sample) {
    const auto& [swapChain, identity, table, slots, revision] = sample;
    if (!swapChain || !IsRuntimeHooksActive()) return false;
    std::unique_lock lock(g_gameSwapChainHookMutex, std::try_to_lock);
    if (!lock.owns_lock() || !IsRuntimeHooksActive() ||
        revision != g_captureRevision.load(std::memory_order_acquire)) return false;
    const ULONGLONG now = GetTickCount64();
    // 精确命中：虚表与槽位都与记录一致
    // Exact hit: both the vtable and the slots match the record
    if (auto* known = g_chainHooks.Find(swapChain, table)) {
        if (known->drawable && known->slots == slots) {
            return true;
        }
        if (!known->drawable && now < known->retryAfter) return false;
    }
    // 换表但槽位目标不变：内联钩子挂在函数地址上，换表不影响钩子生效，仅静默刷新记录
    // Table swapped but slot targets unchanged: inline hooks live on function addresses, so a table swap does not affect them; refresh the record silently
    for (const auto& entry : g_chainHooks.entries) {
        if (entry.chain == swapChain && entry.drawable && entry.slots == slots) {
            g_chainHooks.Record(swapChain, table, true, now, slots);
            return true;
        }
    }
    // 槽位目标真正变化（帧生成代理替换虚表或改写槽位）：给新目标增量补装
    // Slot targets genuinely changed (frame-generation proxy swapped the vtable or rewired slots): additively install on the new targets
    const bool rebound = InstallRealSwapChainHooksLocked(swapChain, table, slots);
    if (now >= g_swapChainRebindLogTick.load(std::memory_order_relaxed)) {
        g_swapChainRebindLogTick.store(now + 5000, std::memory_order_relaxed);
        char resizeModule[64] = "n/a";
        char colorModule[64] = "n/a";
        HookModuleNameForAddress(slots.resize, resizeModule, sizeof(resizeModule));
        HookModuleNameForAddress(slots.color, colorModule, sizeof(colorModule));
        LogInfo("swap_chain_hook_rebind=1; drawable=%d; resize_module=%s; "
                "color_module=%s; target_location_redacted=1",
                rebound ? 1 : 0, resizeModule, colorModule);
    }
    return rebound;
}

void LogSwapChainIntegritySnapshotLine(const HookSnapshot& sample) {
    const auto& [swapChain, identity, table, slots, revision] = sample;
    std::unique_lock lock(g_gameSwapChainHookMutex, std::try_to_lock);
    if (!lock.owns_lock() || revision != g_captureRevision.load(std::memory_order_acquire)) return;
    const auto* known = g_chainHooks.Find(swapChain, table);
    LogInfo("game_ui_chain tracked=%d resize=%d color=%d", known != nullptr, !!slots.resize, !!slots.color);
}

//输出全部观察链的完整性快照（供停滞诊断与 prepare_callback_absent 告警使用）
// Log integrity snapshots for all watched chains (used by stall diagnostics and the prepare_callback_absent warning)
void LogWatchedSwapChainIntegritySnapshot() {
    for (const auto& sample : SnapshotSwapChainHooks()) {
        if (sample.key) LogSwapChainIntegritySnapshotLine(sample);
    }
}

// ===== SwapChain 捕获（严格校验 D3D12 DIRECT 队列，防辅助链抢占） =====
// ===== Swap-chain capture (strictly requires a D3D12 DIRECT queue per CrimsonModMenu so a helper D3D11 chain cannot hijack) =====
// factory 创建交换链后捕获：设备须能 QI 出与交换链匹配的 D3D12 DIRECT 队列，然后安装 vtable 钩子并写入捕获表
// After the factory creates a swap chain, capture it: the device must QI to a D3D12 DIRECT queue matching the swap chain, then install vtable hooks and register the capture table
bool CapturePresentSwapChain(IUnknown* device, IDXGISwapChain* swapChain,
                             HWND outputWindow) {
    if (!device || !swapChain || !IsRuntimeHooksActive()) return false;

    ID3D12CommandQueue* queue = nullptr;
    if (FAILED(device->QueryInterface(
            __uuidof(ID3D12CommandQueue),
            reinterpret_cast<void**>(&queue))) ||
        !queue) {
        return false;
    }
    ID3D12CommandQueue* nativeQueue = TryUnwrapStreamlineNativeInterface(queue);
    const bool nativeQueueSelected = nativeQueue != nullptr;
    if (nativeQueue) {
        queue->Release();
        queue = nativeQueue;
    }
    if (queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) {
        queue->Release();
        return false;
    }

    IDXGISwapChain* const hookSwapChain = swapChain;
    if (!QueueMatchesSwapChainDevice(hookSwapChain, queue)) {
        LogWarn("present_capture_device_mismatch=1; "
                "factory_swap_chain_hooked=0; queue_captured=0");
        queue->Release();
        return false;
    }

    const std::uintptr_t appSwapChainIdentity =
        CanonicalComIdentityToken(swapChain);
    const bool hooksAvailable = InstallRealSwapChainHooks(hookSwapChain, true);
    const std::uintptr_t hookSwapChainIdentity =
        CanonicalComIdentityToken(hookSwapChain);
    if (!hooksAvailable) {
        queue->Release();
        return false;
    }

    const HWND captureWindow =
        outputWindow ? outputWindow : GetSwapChainWindow(hookSwapChain);
    if (!captureWindow) {
        // 没有可用输出窗口（ForCoreWindow/ForComposition）：不写入捕获表。
        // No usable output window (ForCoreWindow/ForComposition): skip the capture table.
        // 避免 AttachViews 的 ComPtr 引用长期占用捕获槽，并阻止其他模组销毁重建交换链。
        // This keeps the ComPtr references held by AttachViews from occupying a capture slot or stopping other mods from recreating the chain.
        // 虚表钩子已经安装，呈现路径会因窗口不匹配而安全跳过。
        // The vtable hooks are already installed, and the present path skips safely on the window mismatch.
        queue->Release();
        LogInfo("present_capture_skipped=1; reason=no_output_window; hooks_installed=1");
        return false;
    }
    native_ui::Install(queue);
    SwapChainWatch appWatch;
    DXGI_SWAP_CHAIN_DESC display{};
    const bool eligibleWindow = OwnsNativeWindow(captureWindow);
    if (eligibleWindow) {
        appWatch.AttachViews(hookSwapChain);
        hookSwapChain->GetDesc(&display);
    }
    RetiredCaptures retired;
    HWND relatchedFrom = nullptr;
    bool relatched = false;
    {
        std::lock_guard<std::mutex> lock(g_capturedD3D12QueueMutex);
        CapturedD3D12Queue* destination = ClaimCapturedD3D12QueueSlotLocked(
            appSwapChainIdentity, hookSwapChainIdentity, captureWindow, retired);
        retired.Take(*destination);
        destination->appWatch = std::move(appWatch);
        destination->display = display;
        destination->appSwapChainIdentity = appSwapChainIdentity;
        destination->hookSwapChainIdentity = hookSwapChainIdentity;
        destination->outputWindow = captureWindow;
        destination->commandQueue = queue;
        relatchedFrom = g_overlayGameWindow.load(std::memory_order_acquire);
        const bool replace = eligibleWindow && !OwnsNativeWindow(relatchedFrom);
        relatched = replace &&
            g_overlayGameWindow.compare_exchange_strong(
                relatchedFrom, captureWindow, std::memory_order_acq_rel);
    }
    if (eligibleWindow && (relatched || captureWindow == relatchedFrom)) {
        native_ui::ResetTargets();
        LogInfo("native_ui_capture=engine_color xe=%d", GetModuleHandleW(L"libxess_fg.dll") != nullptr ? 1 : 0);
    }
    if (relatched && relatchedFrom) {
        LogInfo("overlay_game_window_relatched=1; old=%p; new=%p; "
                "source=capture",
                static_cast<void*>(relatchedFrom),
                static_cast<void*>(captureWindow));
    }

    if (!g_firstCaptureLogged.exchange(true, std::memory_order_acq_rel)) {
        LogInfo("present_boundary=factory_return_vtable_chain; "
                "queue_target=%s; hooks_installed=1",
                nativeQueueSelected ? "native" : "application");
    }
    return true;
}

// ===== Factory CreateSwapChain* 钩子 =====
// ===== Factory CreateSwapChain* hooks =====
// 跟踪同一线程内的 CreateSwapChain 嵌套深度：外层返回给游戏的交换链正常捕获，内层由帧生成代理创建的底层真交换链跳过捕获
// Track per-thread CreateSwapChain nesting depth: capture the outer swap chain returned to the game, while skipping inner swap chains created by frame-generation proxies
struct ScopedCreateSwapChainDepth {
    bool isOuter = false;
    ScopedCreateSwapChainDepth() noexcept {
        isOuter = (g_createSwapChainDepth == 0);
        ++g_createSwapChainDepth;
    }
    ~ScopedCreateSwapChainDepth() {
        --g_createSwapChainDepth;
    }
};

void HandleCreatedSwapChain(const ScopedCreateSwapChainDepth& depth,
                            IUnknown* device, IDXGISwapChain* swapChain,
                            HWND outputWindow) {
    if (!swapChain) return;
    if (!depth.isOuter) return;
    CapturePresentSwapChain(device, swapChain, outputWindow);
}

// IDXGIFactory::CreateSwapChain 钩子：原始调用成功后捕获交换链
// IDXGIFactory::CreateSwapChain hook: capture the swap chain after the original call succeeds
HRESULT STDMETHODCALLTYPE CreateSwapChainHook(CreateSwapChainFn original,
    IDXGIFactory* factory, IUnknown* device, DXGI_SWAP_CHAIN_DESC* description,
    IDXGISwapChain** swapChain) {
    ScopedRuntimeHookCall hookCall;
    ScopedCreateSwapChainDepth depth;
    const auto ticket = depth.isOuter && original && description && swapChain && IsRuntimeHooksActive()
        ? BeginWindowReplacement(description->OutputWindow) : 0;
    const HRESULT result = original
        ? original(factory, device, description, swapChain)
        : E_FAIL;
    FinishWindowReplacement(ticket, SUCCEEDED(result) && swapChain && *swapChain);
    if (FAILED(result)) {
        LogWarn("create_swapchain_failed=1; entry=CreateSwapChain; hr=0x%08X; hwnd=0x%p",
                static_cast<unsigned>(result),
                static_cast<void*>(description ? description->OutputWindow : nullptr));
    }
    if (SUCCEEDED(result) && swapChain && *swapChain) {
        HandleCreatedSwapChain(
            depth, device, *swapChain,
            description ? description->OutputWindow : nullptr);
    }
    return result;
}

// IDXGIFactory2::CreateSwapChainForHwnd 钩子：成功后按目标窗口捕获
// IDXGIFactory2::CreateSwapChainForHwnd hook: capture with the target window on success
HRESULT STDMETHODCALLTYPE CreateSwapChainForHwndHook(CreateSwapChainForHwndFn original,
    IDXGIFactory2* factory, IUnknown* device, HWND window,
    const DXGI_SWAP_CHAIN_DESC1* description,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, IDXGIOutput* output,
    IDXGISwapChain1** swapChain) {
    ScopedRuntimeHookCall hookCall;
    ScopedCreateSwapChainDepth depth;
    const auto ticket = depth.isOuter && original && description && swapChain && IsRuntimeHooksActive()
        ? BeginWindowReplacement(window) : 0;
    const HRESULT result = original
        ? original(factory, device, window, description,
                                           fullscreen, output, swapChain)
        : E_FAIL;
    FinishWindowReplacement(ticket, SUCCEEDED(result) && swapChain && *swapChain);
    if (FAILED(result)) {
        LogWarn("create_swapchain_failed=1; entry=CreateSwapChainForHwnd; hr=0x%08X; hwnd=0x%p",
                static_cast<unsigned>(result), static_cast<void*>(window));
    }
    if (SUCCEEDED(result) && swapChain && *swapChain) {
        HandleCreatedSwapChain(depth, device, *swapChain, window);
    }
    return result;
}

// IDXGIFactory2::CreateSwapChainForCoreWindow 钩子：成功后捕获
// IDXGIFactory2::CreateSwapChainForCoreWindow hook: capture on success
HRESULT STDMETHODCALLTYPE CreateSwapChainForCoreWindowHook(CreateSwapChainForCoreWindowFn original,
    IDXGIFactory2* factory, IUnknown* device, IUnknown* window,
    const DXGI_SWAP_CHAIN_DESC1* description, IDXGIOutput* output,
    IDXGISwapChain1** swapChain) {
    ScopedRuntimeHookCall hookCall;
    ScopedCreateSwapChainDepth depth;
    const HRESULT result = original
        ? original(factory, device, window,
                                                 description, output, swapChain)
        : E_FAIL;
    if (SUCCEEDED(result) && swapChain && *swapChain) {
        HandleCreatedSwapChain(depth, device, *swapChain, nullptr);
    }
    return result;
}

// IDXGIFactory2::CreateSwapChainForComposition 钩子：成功后捕获
// IDXGIFactory2::CreateSwapChainForComposition hook: capture on success
HRESULT STDMETHODCALLTYPE CreateSwapChainForCompositionHook(CreateSwapChainForCompositionFn original,
    IDXGIFactory2* factory, IUnknown* device,
    const DXGI_SWAP_CHAIN_DESC1* description, IDXGIOutput* output,
    IDXGISwapChain1** swapChain) {
    ScopedRuntimeHookCall hookCall;
    ScopedCreateSwapChainDepth depth;
    const HRESULT result = original
        ? original(factory, device, description,
                                                  output, swapChain)
        : E_FAIL;
    if (SUCCEEDED(result) && swapChain && *swapChain) {
        HandleCreatedSwapChain(depth, device, *swapChain, nullptr);
    }
    return result;
}

// factory 创建返回后，按 vtable 槽位安装四个 CreateSwapChain* 钩子（跳过已匹配或被他模块占用的目标）
// After a factory is created, install the four CreateSwapChain* vtable hooks (skipping already-matching or foreign-owned targets)
// 槽位口径：IDXGIFactory 止于 11（10=CreateSwapChain），IDXGIFactory1 止于 13，IDXGIFactory2 止于 17（15=ForHwnd、16=ForCoreWindow、17=ForComposition）
// Slot layout: IDXGIFactory ends at 11 (10=CreateSwapChain), IDXGIFactory1 at 13, and IDXGIFactory2 at 17 (15=ForHwnd, 16=ForCoreWindow, 17=ForComposition)
using FactoryHooks = MethodHookPool<CreateSwapChainFn, &CreateSwapChainHook>;
using HwndFactoryHooks = MethodHookPool<CreateSwapChainForHwndFn, &CreateSwapChainForHwndHook>;
using CoreFactoryHooks = MethodHookPool<CreateSwapChainForCoreWindowFn, &CreateSwapChainForCoreWindowHook>;
using CompositionFactoryHooks = MethodHookPool<CreateSwapChainForCompositionFn, &CreateSwapChainForCompositionHook>;

bool InstallReturnedFactoryHooks(IUnknown* createdFactory) {
    if (!createdFactory || !IsRuntimeHooksActive()) return false;
    std::lock_guard installLock(g_factoryHookMutex);
    IDXGIFactory* factory = nullptr;
    IDXGIFactory2* factory2 = nullptr;
    createdFactory->QueryInterface(IID_PPV_ARGS(&factory));
    createdFactory->QueryInterface(IID_PPV_ARGS(&factory2));
    const bool legacyInstalled = FactoryHooks::Install(ReadVtableSlot(factory, 10));
    const bool hwndInstalled = HwndFactoryHooks::Install(ReadVtableSlot(factory2, 15));
    const bool coreWindowInstalled = CoreFactoryHooks::Install(ReadVtableSlot(factory2, 16));
    const bool compositionInstalled = CompositionFactoryHooks::Install(ReadVtableSlot(factory2, 17));

// factory 方法掩码：bit0=CreateSwapChain、bit1=ForHwnd、bit2=ForCoreWindow、bit3=ForComposition
// factory method mask: bit0=CreateSwapChain, bit1=ForHwnd, bit2=ForCoreWindow, bit3=ForComposition
    std::uint32_t installedMask = 0;
    if (legacyInstalled) installedMask |= 0x01u;
    if (hwndInstalled) installedMask |= 0x02u;
    if (coreWindowInstalled) installedMask |= 0x04u;
    if (compositionInstalled) installedMask |= 0x08u;
    g_dxgiFactoryMethodHookStatusMask.fetch_or(
        installedMask, std::memory_order_acq_rel);
    const std::uint32_t publishedMask =
        g_dxgiFactoryMethodHookStatusMask.load(std::memory_order_acquire);

    SafeRelease(&factory2);
    SafeRelease(&factory);
    return publishedMask != 0;
}

// ===== DXGI / Streamline Factory 导出钩子 =====
// ===== DXGI / Streamline factory export hooks =====
// 原生 DXGI 和 Streamline 导出共用转发流程；两条路径都安装返回工厂的池化钩子。
// Native DXGI and Streamline exports share forwarding; both paths install pooled hooks on returned factories.
void InstallFactoryHooksAfterExport(HRESULT result, void** factory) {
    if (SUCCEEDED(result) && factory && *factory)
        InstallReturnedFactoryHooks(reinterpret_cast<IUnknown*>(*factory));
}

template <CreateDxgiFactoryFn& Original>
HRESULT WINAPI CreateDxgiFactoryExportHook(REFIID iid, void** factory) {
    ScopedRuntimeHookCall hookCall;
    const HRESULT result = Original ? Original(iid, factory) : E_FAIL;
    InstallFactoryHooksAfterExport(result, factory);
    return result;
}

template <CreateDxgiFactory2Fn& Original>
HRESULT WINAPI CreateDxgiFactory2ExportHook(UINT flags, REFIID iid, void** factory) {
    ScopedRuntimeHookCall hookCall;
    const HRESULT result = Original ? Original(flags, iid, factory) : E_FAIL;
    InstallFactoryHooksAfterExport(result, factory);
    return result;
}

void AdvanceExport(DxgiBootstrapExport& state, ULONGLONG now, HMODULE module,
                   const char* name, FunctionHook& hook, void* replacement, PVOID* original) {
    if (now < state.nextAttempt) return;
    const auto target = reinterpret_cast<void*>(GetProcAddress(module, name));
    if (!target) {
        state.nextAttempt = DxgiBootstrapExport::kIdle;
        LogInfo("bootstrap_export=%s; result=unavailable", name);
        return;
    }
    state.Advance(now, [&](HookInstallDiagnostic& detail) {
        return InstallFunctionHooks({{&hook, target, replacement, original}}, &detail);
    });
    if (!state.installed) {
        const bool retry = state.nextAttempt != DxgiBootstrapExport::kIdle;
        LogWarn("bootstrap_export=%s; attempt=%u; result=%s; retry_ms=%llu",
                name, state.attempts, retry ? "pending" : "stopped",
                retry ? state.nextAttempt - now : 0ull);
    } else if (state.attempts > 1) {
        LogInfo("bootstrap_export=%s; attempt=%u; result=recovered; chained=%d",
                name, state.attempts, state.chainedEntry ? 1 : 0);
    }
}

// 导出安装与延迟探测分别调度，已捕获工厂不会取消其他入口的重试。
// Schedule export installs separately from delayed probes so capturing a factory cannot cancel retries.
bool InstallDxgiFactoryExportHooks() {
    std::lock_guard bootstrapLock(g_bootstrapMutex);
    if (!IsRuntimeHooksActive()) return false;
    const ULONGLONG now = GetTickCount64();
    if (!g_dxgiRetained) {
        g_dxgiRetained = dxgi::RetainDxgi(true);
        const bool application = g_dxgiRetained != nullptr;
        if (!application) g_dxgiRetained = dxgi::RetainDxgi(false);
        if (g_dxgiRetained) {
            const FARPROC entry = GetProcAddress(g_dxgiRetained, "CreateDXGIFactory1");
            FunctionEntryDetour detour{};
            g_nativeProbeAllowed = !application && entry &&
                !DecodeFunctionEntryDetour(reinterpret_cast<const std::uint8_t*>(entry), &detour);
            g_nativeProbeAfter = now + 2000;
            LogInfo("dxgi_source=%s; delayed_native_probe=%d",
                    application ? "application" : "system", g_nativeProbeAllowed ? 1 : 0);
        }
    }

    const HMODULE dxgi = g_dxgiRetained;
    if (dxgi) {
        AdvanceExport(g_factoryExports[0], now, dxgi, "CreateDXGIFactory",
            g_createDxgiFactoryExportHook,
            FunctionToPointer(&CreateDxgiFactoryExportHook<g_originalCreateDxgiFactory>),
            reinterpret_cast<PVOID*>(&g_originalCreateDxgiFactory));
        AdvanceExport(g_factoryExports[1], now, dxgi, "CreateDXGIFactory1",
            g_createDxgiFactory1ExportHook,
            FunctionToPointer(&CreateDxgiFactoryExportHook<g_originalCreateDxgiFactory1>),
            reinterpret_cast<PVOID*>(&g_originalCreateDxgiFactory1));
        AdvanceExport(g_factoryExports[2], now, dxgi, "CreateDXGIFactory2",
            g_createDxgiFactory2ExportHook,
            FunctionToPointer(&CreateDxgiFactory2ExportHook<g_originalCreateDxgiFactory2>),
            reinterpret_cast<PVOID*>(&g_originalCreateDxgiFactory2));
    }
    const auto progress = FactoryProgress(g_factoryExports);
    g_dxgiExportHookStatusMask.store(progress.installedMask, std::memory_order_release);
    ULONGLONG next = dxgi ? progress.nextAttempt : now + 2000;

    // 模块加载后入口仍可能变化。仅允许首次直接接入系统入口时主动创建探测工厂。
    // The entry may change after module load. Probe only a system entry installed directly on the first try.
    if (g_nativeProbeAllowed && progress.directFactory1 && g_originalCreateDxgiFactory1 &&
        g_dxgiFactoryMethodHookStatusMask.load(std::memory_order_acquire) == 0 &&
        g_dxgiSwapChainHookStatusMask.load(std::memory_order_acquire) == 0) {
        if (now >= g_nativeProbeAfter) {
            IDXGIFactory2* probeFactory = nullptr;
            const HRESULT probeResult = g_originalCreateDxgiFactory1(
                __uuidof(IDXGIFactory2), reinterpret_cast<void**>(&probeFactory));
            g_dxgiFactoryProbeResult.store(probeResult, std::memory_order_release);
            if (SUCCEEDED(probeResult) && probeFactory) {
                InstallReturnedFactoryHooks(probeFactory);
                probeFactory->Release();
            }
            g_nativeProbeAfter = now + 2000;
        }
        next = (std::min)(next, g_nativeProbeAfter);
    }

    // 保留 XeSS 模块直到停止，仅接入资源标记接口以排除无 HUD 的场景纹理。
    // Retain XeSS until shutdown and use only its resource tag to exclude HUD-less scene textures.
    HMODULE xe = nullptr;
    if (!g_xefgRetained && GetModuleHandleExW(0, L"libxess_fg.dll", &xe)) {
        g_xefgRetained = xe;
        g_xefgLoaded.store(true, std::memory_order_release);
    }
    if (g_xefgRetained) {
        AdvanceExport(g_xefgTagExport, now, g_xefgRetained, "xefgSwapChainD3D12TagFrameResource",
                      g_xefgTagHook, FunctionToPointer(&TraceXeResource),
                      reinterpret_cast<PVOID*>(&g_originalTag));
        if (xe) LogInfo("xe_trace_start tag=%d", g_xefgTagExport.installed);
        next = (std::min)(next, g_xefgTagExport.nextAttempt);
    }

    g_nextBootstrapTick.store(next, std::memory_order_release);
    const auto factoryMask = g_dxgiFactoryMethodHookStatusMask.load(std::memory_order_acquire);
    if (dxgi) LogInfo("DXGI bootstrap hooks installed (dxgi_mask=0x%x, factory_method_mask=0x%x)",
                      progress.installedMask, factoryMask);
    return !dxgi || progress.nextAttempt != DxgiBootstrapExport::kIdle ||
           progress.installedMask != 0 || factoryMask != 0;
}

} // namespace

// 重建后后端仍可能缓存旧地址。只向回调传递捕获表中仍有效的接口。
// The backend can outlive its old swap chain. Only forward a live view to a resize callback.
Microsoft::WRL::ComPtr<IDXGISwapChain> HoldCapturedChain(IDXGISwapChain* key) {
    std::unique_lock lock(g_capturedD3D12QueueMutex, std::try_to_lock);
    if (!lock || !key) return {};
    for (const auto& capture : g_capturedD3D12Queues) {
        if (capture.appWatch.chain.Get() == key) return capture.appWatch.chain;
    }
    return {};
}

bool PresentTarget::Current(const char* stage) const {
    if (!queue || (!uiList && !chain3)) return false;
    // 游戏列表直接指定颜色附件，代理的呈现索引变化不会更换该附件。
    // The game list specifies its color attachment. A proxy index change cannot replace it.
    const UINT current = uiList ? index : chain3->GetCurrentBackBufferIndex();
    const auto live = g_captureRevision.load(std::memory_order_acquire);
    if (index == current && !g_resizeInProgress.load(std::memory_order_acquire)) {
        if (revision == live) return true;
        if (identity && uiList) {
            std::lock_guard lock(g_capturedD3D12QueueMutex);
            for (const auto& item : g_capturedD3D12Queues)
                if (item.appSwapChainIdentity == identity && !item.replacing && item.revision <= revision &&
                    item.outputWindow == display.OutputWindow && item.commandQueue == queue.Get())
                    return true;
        }
    }
    static std::atomic<ULONGLONG> nextLog{0};
    const auto now = GetTickCount64();
    auto next = nextLog.load(std::memory_order_relaxed);
    if (now >= next && nextLog.compare_exchange_strong(next, now + 5000, std::memory_order_relaxed)) {
        LogWarn("present_target_skipped=1; stage=%s; chain=%s; source=%s; revision=%llu; live=%llu; "
                "selected=%u; current=%u", stage, native ? "inner" : "app", Source(),
                static_cast<unsigned long long>(revision), static_cast<unsigned long long>(live), index, current);
    }
    return false;
}

// 单例访问
// Singleton accessor
DxgiPresentHookEngine& DxgiPresentHookEngine::Instance() {
    static auto* s_instance = new DxgiPresentHookEngine;
    return *s_instance;
}

// 启动钩子引擎：保存回调、重置状态、初始化 MinHook 并安装 factory 导出钩子
// Start the hook engine: store callbacks, reset state, initialize MinHook, and install factory export hooks
bool DxgiPresentHookEngine::Start(HMODULE selfModule,
                                  PresentFramePrepareCallback prepareCb,
                                  PresentRenderCallback renderCb) {
    g_traceXe = ui_trace::Requested();
    g_uiSubmissions = g_uiFrames = g_uiSkipped = g_uiFailures = 0;
    g_uiIdle = g_uiBusy = 0;
    g_uiWindowMiss = g_uiMultiSelected = g_uiAttachmentMiss = 0;
    native_ui::Start(true, InsertAfterGameUi, FinishGameUi, BeforeGameUiExecute);
    LogInfo("native_ui_only=1 present_hooks=0 post_fg=0 dcomp_fallback=0");
    if (g_traceXe) g_uiTrace.Reset();
    g_selfModule = selfModule;
    g_prepareCb = std::move(prepareCb);
    g_renderCb = std::move(renderCb);
    g_firstCaptureLogged.store(false, std::memory_order_release);
    g_dxgiFactoryMethodHookStatusMask.store(0, std::memory_order_release);
    g_dxgiSwapChainHookStatusMask.store(0, std::memory_order_release);
    g_nextBootstrapTick.store(0, std::memory_order_release);
    g_swapChainIntegrityPollTick.store(0, std::memory_order_release);
    g_swapChainRebindLogTick.store(0, std::memory_order_release);
    {
        std::lock_guard lock(g_gameSwapChainHookMutex);
        g_chainHooks = {};
    }
    SetRuntimeHooksTeardownState(kRuntimeHooksActive);

    const MH_STATUS mhInit = MH_Initialize();
    if (mhInit != MH_OK && mhInit != MH_ERROR_ALREADY_INITIALIZED) {
        LogWarn("MH_Initialize failed: %d", static_cast<int>(mhInit));
        // 启动失败回滚：清空已保存的回调与模块句柄，不留下半启动状态
        // Roll back the failed start: clear the stored callbacks and module handle so no half-started state remains
        g_selfModule = nullptr;
        g_prepareCb = nullptr;
        g_renderCb = nullptr;
        return false;
    }

    LogInfo("present_target_validation=1");
    StartModuleNotifications();
    // 启动实现为事务：导出钩子安装失败时，逆序回滚已安装的钩子、模块通知与保留模块
    // Start is transactional: when export-hook installation fails, roll back the installed hooks, module notifications and retained modules in reverse order
    if (!InstallDxgiFactoryExportHooks()) {
        if (!Stop()) LogError("present_bootstrap_rollback_incomplete=1");
        return false;
    }
    return true;
}

// 模块加载事件可在下一轮定时检查前唤醒工作线程。
// Module notifications can wake the worker before its next scheduled check.
HANDLE DxgiPresentHookEngine::ModuleNotificationEvent() const noexcept { return g_moduleWake; }

void DxgiPresentHookEngine::PollBootstrap(bool moduleLoaded) {
    FlushUiTrace();
    native_ui::PollDiagnostics();
    if (native_ui::Active()) {
        static ULONGLONG nextUiReport = 0;
        const auto tick = GetTickCount64();
        if (tick >= nextUiReport) {
            nextUiReport = tick + native_ui::kReportIntervalMs;
            LogInfo("native_ui_selection multi=%u attachment_miss=%u window_miss=%u",
                    g_uiMultiSelected.load(), g_uiAttachmentMiss.load(), g_uiWindowMiss.load());
            LogInfo("native_ui_output frames=%u inserted=%u skipped=%u failures=%u idle=%u busy=%u",
                    g_uiFrames.load(), g_uiSubmissions.load(), g_uiSkipped.load(), g_uiFailures.load(),
                    g_uiIdle.load(), g_uiBusy.load());
            std::unique_lock lock(g_overlayRenderMutex, std::try_to_lock);
            if (lock) {
                GpuBackend::SubmitAudit audit{};
                for (auto& backend : g_backends) {
                    const auto stats = backend.AuditSnapshot();
                    audit.uiQueueWaits += stats.uiQueueWaits;
                    audit.deferredQueueSwitches += stats.deferredQueueSwitches;
                    audit.busySlots += stats.busySlots;
                    audit.drawnFrames += stats.drawnFrames;
                    audit.emptyFrames += stats.emptyFrames;
                }
                lock.unlock();
                LogInfo("native_ui_queue waits=%u deferred=%u busy_slots=%u drawn=%u empty=%u",
                        audit.uiQueueWaits, audit.deferredQueueSwitches, audit.busySlots,
                        audit.drawnFrames, audit.emptyFrames);
            }
        }
    }
    if (!IsRuntimeHooksActive()) return;
    // 若本轮忙碌，保留唤醒请求至下次轮询。没有加载器事件时仍能发现晚加载的 XeSS。
    // Preserve the wake request across busy rounds. Still detect late XeSS when loader events are unavailable.
    if (moduleLoaded || (!g_xefgLoaded.load(std::memory_order_acquire) &&
                         GetModuleHandleW(L"libxess_fg.dll")))
        g_nextBootstrapTick.store(0, std::memory_order_release);
    if (GetTickCount64() < g_nextBootstrapTick.load(std::memory_order_acquire)) return;
    if (g_resizeInProgress.load(std::memory_order_acquire) != 0 ||
        GetActiveRuntimeHookCallCount() != 0) return;
    (void)InstallDxgiFactoryExportHooks();
}

// 后台线程周期校验交换链钩子完整性：帧生成代理替换虚表或改写槽位后，给新目标增量补装内联钩子
// Periodic background verification of swap-chain hook integrity: after a frame-generation proxy swaps vtables or rewires slots, additively reinstalls inline hooks on the new targets
void DxgiPresentHookEngine::PollSwapChainHookIntegrity() {
    if (!IsRuntimeHooksActive()) return;
    const ULONGLONG now = GetTickCount64();
    if (now < g_swapChainIntegrityPollTick.load(std::memory_order_relaxed)) return;
    g_swapChainIntegrityPollTick.store(now + 1000, std::memory_order_relaxed);
    // resize 期间交换链可能重建，跳过本轮；有钩子回调在途时也不改写函数入口，避免与渲染线程撕裂
    // Skip rounds during resizes when chains may be rebuilt, and never patch function entries while hook callbacks are in flight, avoiding tears with the render thread
    if (g_resizeInProgress.load(std::memory_order_acquire) != 0) return;
    if (GetActiveRuntimeHookCallCount() != 0) return;
    for (const auto& sample : SnapshotSwapChainHooks()) {
        if (sample.key) VerifyWatchedSwapChainHook(sample);
    }
}

// 输出全部观察链的钩子完整性快照，供 prepare_callback_absent 告警等诊断点调用
// Log hook-integrity snapshots for all watched chains, for diagnostics points such as the prepare_callback_absent warning
void DxgiPresentHookEngine::LogSwapChainIntegritySnapshot() {
    if (!IsRuntimeHooksActive()) return;
    LogWatchedSwapChainIntegritySnapshot();
}

// 获取已捕获的游戏窗口句柄
// Get the captured game window handle
HWND DxgiPresentHookEngine::GetCapturedGameWindow() const noexcept {
    return g_overlayGameWindow.load(std::memory_order_acquire);
}

// 交换链是否同时具有可呈现与可 resize 的钩子
// Whether the swap chain has both presenting and resizing hooks available
bool DxgiPresentHookEngine::IsSwapChainHooked() const noexcept {
    return native_ui::Active() &&
        (g_dxgiSwapChainHookStatusMask.load(std::memory_order_acquire) &
         (kSwapChainResizeHook | kSwapChainResize1Hook)) != 0;
}

// dxgi.dll 导出钩子状态掩码
// dxgi.dll export hook status mask
std::uint32_t DxgiPresentHookEngine::GetDxgiExportHookMask() const noexcept {
    return g_dxgiExportHookStatusMask.load(std::memory_order_acquire);
}

// factory 方法钩子状态掩码
// factory method hook status mask
std::uint32_t DxgiPresentHookEngine::GetFactoryMethodHookMask() const noexcept {
    return g_dxgiFactoryMethodHookStatusMask.load(std::memory_order_acquire);
}

// swap chain 方法钩子状态掩码
// swap-chain method hook status mask
std::uint32_t DxgiPresentHookEngine::GetSwapChainHookMask() const noexcept {
    return g_dxgiSwapChainHookStatusMask.load(std::memory_order_acquire);
}

// 获取当前色彩模式：0=SDR, 1=scRGB (FP16), 2=HDR10_PQ (10-bit)
// Get current color mode: 0=SDR, 1=scRGB (FP16), 2=HDR10_PQ (10-bit)
int DxgiPresentHookEngine::GetColorMode() const noexcept {
    return CurrentBackend().GetColorMode();
}

// 获取 HDR 参考白电平亮度（nits）
// Get HDR reference paper white luminance (in nits)
float DxgiPresentHookEngine::GetPaperWhiteNits() const noexcept {
    return CurrentBackend().GetPaperWhiteNits();
}

// 获取当前绑定的 DXGI 色彩空间；呈现后端未绑定时返回 -1
// Get the currently bound DXGI color space; -1 while the present backend is unbound
int DxgiPresentHookEngine::GetBoundColorSpace() const noexcept {
    return CurrentBackend().GetBoundColorSpace();
}

// 查询最近一帧的呈现统计，空指针参数表示调用方不需要该项
// Query the latest present statistics, a null argument means the caller does not need that value
void DxgiPresentHookEngine::GetFrameStats(std::uint64_t* out_frame_index, std::int64_t* out_present_qpc,
                                          double* out_qpc_frequency, float* out_frame_seconds) const noexcept {
    const auto frame = g_frameStats.Read();
    if (out_frame_index) *out_frame_index = frame.index;
    if (out_present_qpc) *out_present_qpc = frame.qpc;
    if (out_qpc_frequency) *out_qpc_frequency = frame.frequency;
    if (out_frame_seconds) *out_frame_seconds = frame.seconds;
}

// 读取帧号计数器：自进程启动以来被接受的呈现帧数，单调递增且不随统计快照重置
// Read the frame counter: accepted presented frames since process start, monotonically increasing and not reset with the stats snapshot
std::uint64_t DxgiPresentHookEngine::GetFrameCounter() const noexcept {
    return g_presentedFrameCounter.load(std::memory_order_relaxed);
}

// 游戏帧平均亮度：直接转发给 PRESENT 后端；后端未绑定时返回中性值 0.5。
// Average game-frame brightness: forwarded to the PRESENT backend; returns the neutral 0.5 when unbound.
float DxgiPresentHookEngine::GetGameFrameBrightness() const noexcept {
    return CurrentBackend().GetGameFrameBrightness();
}

void DxgiPresentHookEngine::SetAutoOpacityGameFrameDemand(bool wanted) noexcept {
    CurrentBackend().SetAutoOpacityGameFrameDemand(wanted);
}

// 读取呈现后端绑定状态：只读取发布会话的标量，不触碰正在重建的 GPU 资源
// Read the present-backend binding state: only published scalars, never GPU resources being rebuilt
DxgiPresentHookEngine::BackendSnapshot DxgiPresentHookEngine::GetBackendSnapshot() const noexcept {
    std::lock_guard lock(g_snapshotMutex);
    return g_backendSnapshot;
}

// 停止钩子引擎：逆序卸载全部钩子、等待回调排空、释放后端与捕获表
// Stop the hook engine: uninstall all hooks in reverse order, drain in-flight callbacks, release the backend and capture table
bool DxgiPresentHookEngine::Stop() {
    std::lock_guard stopLock(g_engineStopMutex);
    // 已彻底停止直接返回成功；处于 TeardownStarted 说明上一次停止中途失败（本锁排除了"正在停止"的并发情况），允许重试。
    // Already fully stopped returns success; TeardownStarted means the previous stop failed midway (this lock rules out a
    // concurrent in-progress stop), so a retry is allowed.
    if (GetRuntimeHooksTeardownState() == kRuntimeHooksTornDown) return true;

    g_dxgiSwapChainHookStatusMask.store(0, std::memory_order_release);
    SetRuntimeHooksTeardownState(kRuntimeHooksTeardownStarted);
    StopModuleNotifications();
    std::lock_guard bootstrapLock(g_bootstrapMutex);

    // 消费者 → 提供者逆序卸载
    // Uninstall hooks in reverse consumer-to-provider order
    std::vector<FunctionHook*> runtimeHooks = {
        &g_xefgTagHook,
        &g_createDxgiFactory2ExportHook,
        &g_createDxgiFactory1ExportHook,
        &g_createDxgiFactoryExportHook,
    };
    native_ui::AppendHooks(runtimeHooks);
    Resize1Hooks::AppendHooks(runtimeHooks);
    ResizeHooks::AppendHooks(runtimeHooks);
    ColorHooks::AppendHooks(runtimeHooks);
    CompositionFactoryHooks::AppendHooks(runtimeHooks);
    CoreFactoryHooks::AppendHooks(runtimeHooks);
    HwndFactoryHooks::AppendHooks(runtimeHooks);
    FactoryHooks::AppendHooks(runtimeHooks);
    // 先禁用（不再有新调用进入），再等在途回调排空，最后才释放 trampoline：
    // 在途的 Present 回调在渲染后仍会经 trampoline 调用原函数，提前释放会跳进已释放内存。
    // Disable first (no new entries), then drain in-flight callbacks, and only then free the trampolines:
    // an in-flight Present callback still calls the original through its trampoline after rendering, so freeing early jumps into freed memory.
    const bool hooksDisabled = DisableFunctionHooks(runtimeHooks);
    if (!hooksDisabled) {
        LogError("runtime_hook_disable_failed=1; unload_safe=0");
    }

    const bool callbacksDrained = WaitForRuntimeHookCallsToDrain(5000);
    if (!callbacksDrained) {
        LogError("runtime_hook_callbacks_not_quiescent=1; active=%u; "
                 "unload_safe=0",
                 GetActiveRuntimeHookCallCount());
    }

    // 未排空时保留已禁用的 trampoline（宁可泄漏也不在运行线程下释放）
    // If not drained, keep the disabled trampolines allocated (leak rather than free under a running thread)
    bool hooksRemoved = false;
    if (hooksDisabled && callbacksDrained) {
        hooksRemoved = RemoveFunctionHooks(runtimeHooks);
        if (!hooksRemoved) {
            LogError("runtime_hook_remove_failed=1; unload_safe=0");
        }
    } else {
        LogError("runtime_hook_trampolines_kept=1; unload_safe=0");
    }

    if (!hooksRemoved || !callbacksDrained) return false;
    FlushUiTrace();
    native_ui::Stop();
    if (const auto count = g_uiSubmissions.load(std::memory_order_relaxed))
        LogInfo("native_ui_insertions=%u", count);

    {
        // 渲染锁限时获取：未排空时在途渲染可能仍持锁，拿不到就跳过释放，避免关闭无限阻塞
        // Take the render lock with a bound: an in-flight render may still hold it when not drained, so skip the release instead of blocking shutdown forever
        std::unique_lock<std::timed_mutex> lock(g_overlayRenderMutex, std::defer_lock);
        const ULONGLONG lockStart = GetTickCount64();
        while (!lock.try_lock()) {
            if (GetTickCount64() - lockStart >= 2000) break;
            Sleep(1);
        }
        if (!lock.owns_lock()) return false;
        const auto gpuStart = GetTickCount64();
        for (auto& backend : g_backends) {
            while (!backend.TryReleaseGpuResourcesWithoutWait(&backend == &CurrentBackend())) {
                if (GetTickCount64() - gpuStart >= 5000) return false;
                Sleep(1);
            }
            backend.ReleaseAll();
        }
        g_activeBackend.store(&g_backends.front(), std::memory_order_release);
        PublishBackendOnExit publish;
    }
    {
        RetiredCaptures retired;
        std::lock_guard<std::mutex> lock(g_capturedD3D12QueueMutex);
        for (CapturedD3D12Queue& captured : g_capturedD3D12Queues) {
            retired.Take(captured);
        }
    }

    g_dxgiExportHookStatusMask.store(0, std::memory_order_release);
    g_xefgLoaded.store(false, std::memory_order_release);
    g_factoryExports = {};
    g_xefgTagExport = {};
    g_nextBootstrapTick.store(0, std::memory_order_release);
    g_dxgiFactoryMethodHookStatusMask.store(0, std::memory_order_release);
    g_colorUpdatePending.store(false, std::memory_order_release);
    g_presentColorSpaceHintIdentity = 0;
    g_presentColorSpaceHint.store(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
                                  std::memory_order_release);
    g_presentColorSpaceHintValid.store(0, std::memory_order_release);
    g_overlayGameWindow.store(nullptr, std::memory_order_release);
    g_frameStats.Reset();
    g_prepareCb = nullptr;
    g_renderCb = nullptr;

    SetRuntimeHooksTeardownState(kRuntimeHooksTornDown);

    if (g_xefgRetained) { FreeLibrary(g_xefgRetained); g_xefgRetained = nullptr; }
    if (g_dxgiRetained) { FreeLibrary(g_dxgiRetained); g_dxgiRetained = nullptr; }
    g_nativeProbeAllowed = false;
    return true;
}

#ifdef CMM_UNIT_TESTS
void PresentTarget::SnapshotRevisionForTest() {
    revision = g_captureRevision.load(std::memory_order_acquire);
}

namespace testing {

// 测试入口：清空捕获表
// Test entry: clear the capture table
void ResetCapturedSwapChains() {
    RetiredCaptures retired;
    std::lock_guard<std::mutex> lock(g_capturedD3D12QueueMutex);
    for (CapturedD3D12Queue& captured : g_capturedD3D12Queues)
        retired.Take(captured);
    g_nextCapturedD3D12QueueSlot = 0;
}

// 测试入口：按真实捕获路径的选槽规则登记交换链身份
// Test entry: register an identity using the real capture slot rule
void RegisterCapturedSwapChain(std::uintptr_t identity, HWND outputWindow) {
    RetiredCaptures retired;
    std::lock_guard<std::mutex> lock(g_capturedD3D12QueueMutex);
    CapturedD3D12Queue* destination =
        ClaimCapturedD3D12QueueSlotLocked(identity, 0, outputWindow, retired);
    retired.Take(*destination);
    destination->appSwapChainIdentity = identity;
    destination->outputWindow = outputWindow;
}

void RegisterLiveChain(IDXGISwapChain* chain, ID3D12CommandQueue* queue, HWND window) {
    const auto identity = CanonicalComIdentityToken(chain);
    RegisterCapturedSwapChain(identity, window);
    for (auto& item : g_capturedD3D12Queues) {
        if (item.appSwapChainIdentity != identity) continue;
        item.appWatch.AttachViews(chain);
        queue->AddRef();
        item.commandQueue = queue;
        return;
    }
}

void FailWindowReplacement(HWND window) {
    FinishWindowReplacement(BeginWindowReplacement(window), false);
}

void ObserveResize(IDXGISwapChain3* chain, UINT count, IUnknown* const* queues) {
    CaptureResizePresentQueues(chain, count, queues);
    RefreshNativeBuffers(chain);
}

PresentTarget SelectOutput(HWND window) { return SelectPresentTarget(window); }

GpuBackend* SelectBackend(const PresentTarget& target) {
    return SelectUiBackend(target, GpuBackend::UiViewFormat(target.uiColor->GetDesc().Format));
}

// 测试入口：统计指定窗口的捕获记录数
// Test entry: count capture records for a window
std::size_t CountCapturedSwapChainsForWindow(HWND outputWindow) {
    std::lock_guard<std::mutex> lock(g_capturedD3D12QueueMutex);
    return static_cast<std::size_t>(std::count_if(
        g_capturedD3D12Queues.begin(), g_capturedD3D12Queues.end(),
        [outputWindow](const CapturedD3D12Queue& captured) {
            return captured.outputWindow == outputWindow;
        }));
}

// 测试入口：模拟 ResizeBuffers1 写入逐缓冲队列（队列为空指针占位）
// Test entry: simulate ResizeBuffers1 storing per-back-buffer queues (null queue placeholders)
void StoreResizePresentQueues(std::uintptr_t identity, bool valid,
                              unsigned bufferCount) {
    ResizeQueues next;
    next.observed = true;
    if (valid && bufferCount <= next.buffers.size()) next.count = bufferCount;
    cmm::hook::StoreResizePresentQueues(identity, std::move(next));
}

// 测试入口：读取记录当前使用的队列来源
// Test entry: read which queue source a record currently uses
int CapturedPresentQueueOverride(std::uintptr_t identity) {
    std::lock_guard<std::mutex> lock(g_capturedD3D12QueueMutex);
    for (const CapturedD3D12Queue& captured : g_capturedD3D12Queues) {
        if (identity != 0 && captured.appSwapChainIdentity == identity)
            return !captured.appResize.observed ? 0 : (captured.appResize.count ? 1 : 2);
    }
    return -1;
}

} // namespace testing
#endif

} // namespace cmm::hook
