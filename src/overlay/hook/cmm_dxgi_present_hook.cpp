#include "cmm_frame_stats.h"
// DXGI Present 钩子引擎实现：钩住 factory 导出与 swap chain vtable，捕获游戏交换链并在 Present 时渲染叠加层
// DXGI Present hook engine: hooks factory exports and swap-chain vtables, captures the game swap chain, and renders the overlay during Present
#include "cmm_dxgi_present_hook.h"
#include "cmm_function_hooks.h"
#include "cmm_method_hook_pool.h"
#include "../../core/cmm_log.h"
#include "../../core/cmm_com_release.h"
#include "../../core/cmm_dxgi_module.h"

#include <MinHook.h>
#include <wrl/client.h>
#include <winternl.h>

#include <algorithm>
#include <array>
#include <atomic>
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

// Streamline 公开原生接口解包（对齐 CrimsonRoute TryUnwrapStreamlineNativeInterface）
// Unwrap Streamline-wrapped interfaces to their native counterparts (aligned with CrimsonRoute TryUnwrapStreamlineNativeInterface)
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
    Microsoft::WRL::ComPtr<IDXGISwapChain1> separate1;
    Microsoft::WRL::ComPtr<IDXGISwapChain3> separate3;
    bool has1 = false;
    bool has3 = false;

    void AttachViews(IDXGISwapChain* source) {
        chain = source;
        has1 = SUCCEEDED(source->QueryInterface(IID_PPV_ARGS(&separate1))) && separate1;
        has3 = SUCCEEDED(source->QueryInterface(IID_PPV_ARGS(&separate3))) && separate3;
        // 同址接口共用一个引用，独立的代理接口各自保留。
        // Keep one reference for aliased views and own distinct proxy views separately.
        if (separate1.Get() == source) separate1.Reset();
        if (separate3.Get() == source) separate3.Reset();
    }
};

// 单条交换链的捕获记录：app/native/hook 三个身份、输出窗口与 D3D12 命令队列（创建期队列或逐缓冲队列）
// Capture record for one swap chain: app/native/hook identities, output window, and the D3D12 command queue(s)
struct CapturedD3D12Queue {
    IDXGISwapChain* appSwapChain = nullptr;
    SwapChainWatch appWatch;
    SwapChainWatch nativeWatch;
    std::uint64_t replacing = 0;
    IDXGISwapChain* hookSwapChain = nullptr;
    std::uintptr_t appSwapChainIdentity = 0;
    std::uintptr_t nativeSwapChainIdentity = 0;
    std::uintptr_t hookSwapChainIdentity = 0;
    HWND outputWindow = nullptr;
    ID3D12CommandQueue* commandQueue = nullptr;
    // 帧生成代理底层真实交换链对应的 DIRECT 队列（用于后置合成，避免在游戏主队列上误操作底层后缓冲）
    // DIRECT command queue belonging to the frame-generation proxy's underlying real swap chain (used for post-FG compositing without touching its back buffers on the game queue)
    ID3D12CommandQueue* nativeCommandQueue = nullptr;
    ResizeQueues appResize;
    ResizeQueues nativeResize;

    ResizeQueues* ForChain(std::uintptr_t identity) {
        if (!identity) return nullptr;
        if (identity == appSwapChainIdentity || identity == hookSwapChainIdentity) return &appResize;
        return identity == nativeSwapChainIdentity ? &nativeResize : nullptr;
    }
};

// 保护捕获表的互斥锁、环形槽位数组与下一个写入槽位下标
// Mutex guarding the capture table, the ring-buffer slot array, and the next write slot index
std::mutex g_capturedD3D12QueueMutex;
std::array<CapturedD3D12Queue, kMaxCapturedQueues> g_capturedD3D12Queues{};
std::size_t g_nextCapturedD3D12QueueSlot = 0;

// 应用链与内部链的 ResizeBuffers1 队列相互独立。不能按窗口猜测队列。
// Resolve the presenting chain by identity. A proxy can share its window with a different queue.
// 任意重建或队列更换使在途选择失效，提交时无需再锁捕获表。
// Conservatively invalidate outstanding selections on any recapture or remap.
// Validation on the submit path never waits for the capture mutex.
std::atomic<std::uint64_t> g_captureRevision{1};

PresentTarget SelectPresentTarget(IDXGISwapChain* swapChain, std::uintptr_t identity) {
    PresentTarget target;
    target.chain = swapChain;
    if (!swapChain || !identity) return target;
    std::optional<ResizeQueues> perBuffer;
    {
        std::unique_lock lock(g_capturedD3D12QueueMutex, std::try_to_lock);
        if (!lock) return target;
        for (auto& captured : g_capturedD3D12Queues) {
            const auto* resize = captured.ForChain(identity);
            if (!resize) continue;
            target.revision = g_captureRevision.load(std::memory_order_acquire);
            target.native = resize == &captured.nativeResize;
            target.perBuffer = resize->observed;
            if (resize->observed) perBuffer = *resize;
            else target.queue = target.native ? captured.nativeCommandQueue : captured.commandQueue;
            break;
        }
    }
    if (!target.queue && !perBuffer) return target;
    if (FAILED(swapChain->QueryInterface(IID_PPV_ARGS(&target.chain3))) || !target.chain3) {
        target.queue.Reset();
        return target;
    }
    target.index = target.chain3->GetCurrentBackBufferIndex();
    if (perBuffer && target.index < perBuffer->count && target.index < perBuffer->buffers.size())
        target.queue = std::move(perBuffer->buffers[target.index]);
    if (target.queue && !QueueMatchesSwapChainDevice(swapChain, target.queue.Get()))
        target.queue.Reset();
    return target;
}

// 将淘汰的记录移出捕获表，在锁外释放 COM 引用，避免代理析构时重入。
// Declare before the lock. A proxy may reenter DXGI during its final Release.
// One claim can evict every slot and then select an empty destination.
struct RetiredCaptures {
    std::array<CapturedD3D12Queue, kMaxCapturedQueues + 1> entries{};
    std::size_t count = 0;
    void Take(CapturedD3D12Queue& capture) {
        g_captureRevision.fetch_add(1, std::memory_order_release);
        std::swap(entries[count++], capture);
    }
    ~RetiredCaptures() {
        for (std::size_t i = 0; i < count; ++i) {
            SafeRelease(&entries[i].commandQueue);
            SafeRelease(&entries[i].nativeCommandQueue);
        }
    }
};

// 为新捕获的交换链选槽位（调用方持锁）：同一 HWND 同时只能有一条 flip 交换链，因此同窗口的旧记录与窗口已销毁的记录一律淘汰并释放队列引用
// Pick the slot for a newly captured swap chain (caller holds the lock): an HWND carries only one flip swap chain at a time, so older records for the same window and records whose window is gone are evicted and their queue references released
CapturedD3D12Queue* ClaimCapturedD3D12QueueSlotLocked(
    std::uintptr_t appSwapChainIdentity, std::uintptr_t nativeSwapChainIdentity,
    std::uintptr_t hookSwapChainIdentity, HWND outputWindow, RetiredCaptures& retired) {
// 优先复用身份匹配的旧槽位，其次找空槽，最后环形覆盖
// Prefer the identity-matching slot, then an empty slot, finally ring overwrite
    CapturedD3D12Queue* destination = nullptr;
    for (CapturedD3D12Queue& captured : g_capturedD3D12Queues) {
        if ((appSwapChainIdentity != 0 &&
             captured.appSwapChainIdentity == appSwapChainIdentity) ||
            (nativeSwapChainIdentity != 0 &&
             captured.nativeSwapChainIdentity == nativeSwapChainIdentity) ||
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
            if (!captured.appSwapChain && !captured.nativeWatch.chain &&
                !captured.hookSwapChain) {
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

// 验证失败时保留“已替换”状态，避免回退到旧队列。
// An invalid replacement must suppress submission until a valid resize or recapture.
bool StoreResizePresentQueues(std::uintptr_t identity, ResizeQueues next) {
    std::lock_guard lock(g_capturedD3D12QueueMutex);
    for (auto& captured : g_capturedD3D12Queues) {
        if (auto* state = captured.ForChain(identity)) {
            g_captureRevision.fetch_add(1, std::memory_order_release);
            std::swap(*state, next);
            return true;
        }
    }
    return false;
}

// 判断输出窗口是否属于某条已捕获的 D3D12 游戏交换链；拿不到锁时保守返回 false
// Whether a window is the output of a captured D3D12 game swap chain; conservatively false when the lock is busy
bool IsCapturedOutputWindow(HWND window) {
    if (!window) return false;
    std::unique_lock<std::mutex> lock(g_capturedD3D12QueueMutex,
                                      std::try_to_lock);
    if (!lock.owns_lock()) return false;
    for (const CapturedD3D12Queue& captured : g_capturedD3D12Queues) {
        if (captured.outputWindow == window) return true;
    }
    return false;
}

// 判断已锁定的叠加层窗口是否应让位给 candidate：未锁定时照旧接受；旧窗口已销毁时接受可见候选；旧窗口隐藏时只接受可见且已捕获的 D3D12 窗口；两个存活可见窗口之间从不切换，避免来回抖动
// Whether the latched overlay window should yield to `candidate`: accept as before when nothing is latched; when the old window is destroyed accept a visible candidate; when it is hidden accept only a visible captured D3D12 window; never switch between two live visible windows, so it cannot flap
bool ShouldReplaceOverlayGameWindow(HWND latched, HWND candidate,
                                    bool candidateCaptured) {
    if (!candidate || candidate == latched || !IsWindow(candidate))
        return false;
    DWORD processId = 0;
    GetWindowThreadProcessId(candidate, &processId);
    if (processId != GetCurrentProcessId()) return false;
    if (!latched) return true;
    if (!IsWindow(latched)) return IsWindowVisible(candidate) != FALSE;
    if (IsWindowVisible(latched)) return false;
    return candidateCaptured && IsWindowVisible(candidate) != FALSE;
}

// ===== 非阻塞 Resize 状态机（对齐 CrimsonRoute PresentRendererResizeState） =====
// ===== Non-blocking resize state machine (aligned with CrimsonRoute PresentRendererResizeState) =====
// 渲染器在 resize 期间的处理状态
// Renderer handling state during a resize
enum class PresentRendererResizeState : std::uint8_t {
// 空闲：正常渲染
// Idle: normal rendering
    Idle = 0,
// 可重试的 resize 失败：释放 GPU 资源，等下一次 Present 重试
// Retryable resize failure: release GPU resources and retry on the next Present
    ReleaseForRetry,
// resize 成功：重新绑定后恢复渲染
// Resize succeeded: rebind, then resume rendering
    RebindAfterSuccess
};

// 判断 resize 的 HRESULT 是否为可重试失败（INVALID_CALL 或 WAS_STILL_DRAWING）
// Whether the resize HRESULT is a retryable failure (INVALID_CALL or WAS_STILL_DRAWING)
bool IsRetryableResizeFailure(HRESULT result) noexcept {
    return result == DXGI_ERROR_INVALID_CALL ||
        result == DXGI_ERROR_WAS_STILL_DRAWING;
}

// 交换链钩子状态位：Present、Present1、两种 Resize 入口以及颜色空间通知
// Swap-chain hook status bits: Present, Present1, both resize entries, and color-space notifications
constexpr std::uint32_t kSwapChainPresentHook = 0x01u;
constexpr std::uint32_t kSwapChainPresent1Hook = 0x02u;
constexpr std::uint32_t kSwapChainResizeHook = 0x04u;
constexpr std::uint32_t kSwapChainResize1Hook = 0x08u;
constexpr std::uint32_t kSwapChainColorHook = 0x10u;

// 判断钩子掩码能否承接完整呈现与 resize，而不是要求所有可选代理实现同时成功
// Whether the hook mask supports both presenting and resizing without requiring every optional proxy implementation
bool HasDrawableSwapChainHooks(std::uint32_t mask) noexcept {
    const bool present =
        (mask & (kSwapChainPresentHook | kSwapChainPresent1Hook)) != 0;
    const bool resize =
        (mask & (kSwapChainResizeHook | kSwapChainResize1Hook)) != 0;
    return present && resize;
}

// ===== 全局引擎状态 =====
// ===== Global engine state =====
// 叠加渲染后端实例
// Overlay render backend instance
PresentBackend& g_backend = *new PresentBackend;
// 帧生成使用独立队列时隔离两次提交的资源，不让队列互等。
// Isolate submission resources when frame generation uses distinct queues.
PresentBackend& g_preFgBackend = *new PresentBackend(PresentBackend::Role::PreFg);
ULONGLONG g_preFgRetryAfterTick = 0;
std::timed_mutex g_overlayRenderMutex;
std::mutex g_factoryHookMutex;
std::mutex g_gameSwapChainHookMutex;

// 注入的帧准备/渲染/请求关闭回调
// Injected frame-prepare, render, and request-close callbacks
HMODULE g_selfModule = nullptr;
// prepare 回调序列化锁：两条交换链可能在不同线程同时进入 Present 钩子。
// Prepare-callback serialization lock: two swap chains can enter the Present hook on different threads at once.
// 回调内读写的普通字段必须串行化。
// The plain fields the callback reads and writes must be serialized.
// 使用递归锁防止回调内部重入 Present 时自死锁。
// A recursive mutex prevents self-deadlock when a callback re-enters Present.
std::recursive_mutex g_prepareCbMutex;
PresentFramePrepareCallback g_prepareCb;
PresentRenderCallback g_renderCb;
PresentPreFgHasLayersCallback g_hasPreFgLayersCb;
PresentRequestCloseCallback g_closeCb;
// 帧生成前直绘激活与回退原因的限频日志状态
// Rate-limited logging state for pre-FG activation and fallback reasons
std::atomic<bool> g_preFgActiveLogged{false};
std::atomic<std::uint32_t> g_preFgFallbackLoggedMask{0};
constexpr std::uint32_t kPreFgFallbackNoAppQueue = 0x01u;
constexpr std::uint32_t kPreFgFallbackIncompatible = 0x02u;
constexpr std::uint32_t kPreFgFallbackSubmitFailed = 0x04u;

// 前向声明交换链补装入口，供 Present 路径按需补齐钩子。
// Forward-declare the swap-chain installation entry so the Present path can complete hooks on demand.
bool InstallRealSwapChainHooks(IDXGISwapChain* swapChain, bool forceRetry);

// 交换链五个钩子槽位的当前目标地址；后台校验靠它判断虚表或槽位是否被帧生成代理改写
// Current target addresses of the five swap-chain hook slots; background verification uses them to detect vtable or slot rewrites by a frame-generation proxy
struct SwapChainHookSlots {
    const void* present = nullptr;
    const void* resize = nullptr;
    const void* present1 = nullptr;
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
std::atomic<ULONGLONG> g_lastIntegrityPresentEntries{0};
std::atomic<ULONGLONG> g_swapChainRebindLogTick{0};
std::atomic<ULONGLONG> g_swapChainEntryLogTick{0};
std::atomic<ULONGLONG> g_swapChainSnapshotLogTick{0};

struct HookSnapshot {
    IDXGISwapChain* key = nullptr; // Opaque cache key. Never dereferenced after capture.
    std::uintptr_t identity = 0;
    const void* table = nullptr;
    SwapChainHookSlots slots{};
    std::uint64_t revision = 0;
};

// 在工厂调用之前释放窗口对应的两条链，锁外执行最终 Release。
// Drop both sides before DXGI checks the HWND. Keep the queue mapping until
// the factory returns. If creation fails, a live Present can restore the watch.
std::uint64_t BeginWindowReplacement(HWND window) {
    if (!window) return 0;
    SwapChainWatch app, native;
    std::lock_guard lock(g_capturedD3D12QueueMutex);
    for (auto& capture : g_capturedD3D12Queues) {
        if (capture.outputWindow != window || capture.replacing) continue;
        app = std::move(capture.appWatch);
        native = std::move(capture.nativeWatch);
        capture.replacing = g_captureRevision.fetch_add(1, std::memory_order_acq_rel) + 1;
        return capture.replacing;
    }
    return 0;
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
            else g_captureRevision.fetch_add(1, std::memory_order_release);
            break;
        }
    }
}

// 工厂调用失败后，只能通过新回调传入的有效接口恢复观察，不能解引用缓存的地址。
// After a failed creation only a live callback can supply the interface again.
void RestoreWatch(IDXGISwapChain* chain, std::uintptr_t identity, std::uint64_t revision) {
    SwapChainWatch live;
    live.AttachViews(chain);
    std::unique_lock lock(g_capturedD3D12QueueMutex, std::try_to_lock);
    if (!lock || revision != g_captureRevision.load(std::memory_order_acquire)) return;
    for (auto& capture : g_capturedD3D12Queues) {
        if (capture.replacing) continue;
        auto* watch = identity == capture.appSwapChainIdentity ? &capture.appWatch :
                      identity == capture.nativeSwapChainIdentity ? &capture.nativeWatch : nullptr;
        if (watch && !watch->chain) {
            *watch = std::move(live);
            return;
        }
    }
}

std::atomic<int> g_resizeInProgress{0};
std::atomic<PresentRendererResizeState> g_presentRendererResizeState{
    PresentRendererResizeState::Idle};
std::atomic<HWND> g_overlayGameWindow{nullptr};
std::atomic<ULONGLONG> g_rendererRetryAfterTick{0};

void RequestPresentRebind() {
    PresentRendererResizeState expected = PresentRendererResizeState::Idle;
    g_presentRendererResizeState.compare_exchange_strong(
        expected, PresentRendererResizeState::RebindAfterSuccess, std::memory_order_acq_rel);
}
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
std::atomic<std::uint32_t> g_streamlineDxgiExportHookStatusMask{0};
std::atomic<std::uint32_t> g_dxgiFactoryMethodHookStatusMask{0};
std::atomic<std::uint32_t> g_dxgiSwapChainHookStatusMask{0};
std::atomic<HRESULT> g_dxgiFactoryProbeResult{E_NOINTERFACE};
// 上次检查的 sl.interposer.dll 模块句柄，用于识别模块卸载后重新加载
// Last inspected sl.interposer.dll module handle, used to detect a reload after unload
std::atomic<HMODULE> g_streamlineExportHookAttemptModule{nullptr};
std::atomic<ULONGLONG> g_streamlineFactoryRetryAfterTick{0};
std::atomic<std::uint32_t> g_streamlineUnavailableLoggedMask{0};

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
HMODULE g_streamlineRetained = nullptr;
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
    constexpr wchar_t kStreamline[] = L"sl.interposer.dll";
    constexpr wchar_t kDxgi[] = L"dxgi.dll";
    if (!matches(kStreamline, std::size(kStreamline) - 1) &&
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

// Present 钩子同交换链重入守卫与嵌套深度（允许外层应用交换链在同线程内调用底层真实交换链的 Present 以便执行后置合成，仅拦截同一交换链重入如 Present1 调 Present）
// Per-swap-chain Present re-entry guard and nesting depth (allows an outer application swap chain to invoke an inner real swap chain's Present on the same thread for post-FG compositing, blocking only same-swap-chain re-entry such as Present1 calling Present)
thread_local std::uintptr_t g_activePresentSwapChainIdentity = 0;
thread_local int g_presentHookDepth = 0;
thread_local bool g_recordingOverlay = false;
// Present 入口累计调用次数：宿主用它判断我们的钩子是否真的进入了调用链
// Cumulative Present entry count: the host uses it to tell whether our hook really enters the call chain
std::atomic<std::uint64_t> g_presentEntryCount{0};
std::atomic<bool> g_postFgLogged{false};
// CreateSwapChain 嵌套深度与内层代理交换链身份：帧生成层（OptiScaler、FSR3 FG、XeFG、Streamline）在游戏 CreateSwapChain 内创建的底层真交换链由内层路径识别并跳过捕获
// CreateSwapChain nesting depth and inner proxy swap-chain identity: underlying real swap chains created inside an outer CreateSwapChain by frame-generation layers (OptiScaler, FSR3 FG, XeFG, Streamline) are identified and skipped from capture
thread_local int g_createSwapChainDepth = 0;
thread_local std::uintptr_t g_nestedInternalSwapChainIdentity = 0;
thread_local IDXGISwapChain* g_nestedInternalSwapChain = nullptr;
thread_local ID3D12CommandQueue* g_nestedInternalQueue = nullptr;
// 帧生成后置合成状态：记录底层真实交换链最近一次呈现时间、身份以及共享叠加层纹理是否已就绪
// Post-FG compositing state: tracks the underlying real swap chain's latest present tick, identity, and whether the shared overlay texture is ready
std::atomic<ULONGLONG> g_postFgNativePresentTick{0};
std::atomic<std::uintptr_t> g_postFgNativeSwapChainIdentity{0};
std::atomic<bool> g_postFgOverlayReady{false};
// 记录配对原生链的活跃状态，实际提交位置由整帧偏好决定。
// Track activity of the paired native chain separately from the frame's placement.
std::atomic<int> g_postFgAppChainState{-1};
// 启动时间戳：用于延迟后的只读原生工厂回退探测，避免在 OptiScaler 或 Streamline 初始化之前抢先改写工厂虚表
// Startup timestamp: gates the delayed native-only factory fallback probe so we never patch factory vtables ahead of OptiScaler or Streamline
std::atomic<bool> g_isolatedComposition{false};
std::atomic<ULONGLONG> g_engineStartTick{0};

// ===== 函数指针与 FunctionHook 槽（对齐 CrimsonRoute） =====
// ===== Function pointer typedefs and FunctionHook slots (aligned with CrimsonRoute) =====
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
using DxgiPresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using DxgiPresent1Fn = HRESULT(STDMETHODCALLTYPE*)(
    IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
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
FunctionHook g_createStreamlineDxgiFactoryExportHook{};
FunctionHook g_createStreamlineDxgiFactory1ExportHook{};
FunctionHook g_createStreamlineDxgiFactory2ExportHook{};

// 原始函数指针保存处（由 MinHook 在安装时填写）
// Saved original function pointers (filled by MinHook at install time)
CreateDxgiFactoryFn g_originalCreateDxgiFactory = nullptr;
CreateDxgiFactory1Fn g_originalCreateDxgiFactory1 = nullptr;
CreateDxgiFactory2Fn g_originalCreateDxgiFactory2 = nullptr;
CreateDxgiFactoryFn g_originalCreateStreamlineDxgiFactory = nullptr;
CreateDxgiFactory1Fn g_originalCreateStreamlineDxgiFactory1 = nullptr;
CreateDxgiFactory2Fn g_originalCreateStreamlineDxgiFactory2 = nullptr;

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
    if (g_backend.RefreshBoundColorSpace(identity, color, supported) ||
        g_backend.RefreshBoundColorSpace(pairedIdentity, color, supported))
        g_postFgOverlayReady.store(false, std::memory_order_release);
}

// ===== Present 核心渲染与非阻塞状态维护 =====
// ===== Core Present rendering and non-blocking resize-state upkeep =====
// 在游戏 Present 之前渲染叠加层：按需绑定后端（D3D12 优先、D3D11 回退）并提交渲染
// Render the overlay before the game's Present: bind the backend on demand (D3D12 first, D3D11 fallback) and submit
 void RenderPresentOverlay(IDXGISwapChain* swapChain, UINT flags) {
    if (!swapChain || (flags & DXGI_PRESENT_TEST) != 0 ||
        !IsRuntimeHooksActive() ||
        g_resizeInProgress.load(std::memory_order_acquire) != 0) {
        return;
    }

    const HWND swapChainWindow = GetSwapChainWindow(swapChain);
    HWND latchedWindow = g_overlayGameWindow.load(std::memory_order_acquire);
    // 已锁定窗口被销毁或隐藏（启动画面、游戏重建窗口）时改锁到当前呈现的窗口
    // Re-latch to the presenting window when the latched one was destroyed or hidden (splash screen, window recreated by the game)
    if (swapChainWindow && swapChainWindow != latchedWindow &&
        (!latchedWindow || !IsWindow(latchedWindow) ||
         !IsWindowVisible(latchedWindow)) &&
        ShouldReplaceOverlayGameWindow(
            latchedWindow, swapChainWindow,
            IsCapturedOutputWindow(swapChainWindow)) &&
        g_overlayGameWindow.compare_exchange_strong(
            latchedWindow, swapChainWindow, std::memory_order_acq_rel) &&
        latchedWindow) {
        LogInfo("overlay_game_window_relatched=1; old=%p; new=%p; "
                "source=present",
                static_cast<void*>(latchedWindow),
                static_cast<void*>(swapChainWindow));
    }

    const HWND gameWindow = g_overlayGameWindow.load(std::memory_order_acquire);
    if (!gameWindow || swapChainWindow != gameWindow) return;

    // 识别交换链角色：应用边界交换链执行输入准备与 GPU 命令绘制；若存在独立的帧生成底层真实交换链，则在真实呈现边界上将叠加层合成到每一帧（真实帧与插帧），消除帧生成时的 UI 闪烁。
    // Classify swap-chain roles: the application boundary prepares input and records GPU commands; when frame generation exposes a distinct real swap chain, composite the overlay at its present boundary onto real and generated frames.
    const auto swapChainIdentity = CanonicalComIdentityToken(swapChain);
    std::uintptr_t pairedAppIdentity = 0;
    bool isNativePostFgSwapChain = false;
    std::uint64_t restoreRevision = 0;
    Microsoft::WRL::ComPtr<IDXGISwapChain> pairedNativeSwapChain;
    std::uintptr_t pairedNativeIdentity = 0;
    ID3D12CommandQueue* pairedNativeQueue = nullptr;
    {
        std::unique_lock captureLock(g_capturedD3D12QueueMutex, std::try_to_lock);
        if (!captureLock) return;
        bool hasWindowCapture = false;
        bool matchedAppChain = false;
        for (const auto& capture : g_capturedD3D12Queues) {
            if (swapChainIdentity && (swapChainIdentity == capture.appSwapChainIdentity ||
                                      swapChainIdentity == capture.nativeSwapChainIdentity)) {
                if (capture.replacing) return;
                const auto& view = swapChainIdentity == capture.appSwapChainIdentity
                    ? capture.appWatch : capture.nativeWatch;
                if (!view.chain) restoreRevision = g_captureRevision.load(std::memory_order_acquire);
            }
            if (capture.nativeSwapChainIdentity != 0 &&
                capture.nativeSwapChainIdentity == swapChainIdentity &&
                capture.appSwapChainIdentity != swapChainIdentity) {
                isNativePostFgSwapChain = true;
                pairedAppIdentity = capture.appSwapChainIdentity;
                if (!capture.nativeCommandQueue && !capture.nativeResize.observed) return;
                break;
            }
            if (capture.outputWindow == gameWindow && capture.appSwapChainIdentity != 0) {
                hasWindowCapture = true;
                if (capture.appSwapChainIdentity == swapChainIdentity) {
                    matchedAppChain = true;
                    if (capture.nativeWatch.chain &&
                        capture.nativeSwapChainIdentity != 0 &&
                        capture.nativeSwapChainIdentity != capture.appSwapChainIdentity &&
                        (capture.nativeResize.observed ? capture.nativeResize.count != 0
                                                       : capture.nativeCommandQueue != nullptr)) {
                        pairedNativeSwapChain = capture.nativeWatch.chain;
                        pairedNativeIdentity = capture.nativeSwapChainIdentity;
                        // 此处仅用于绑定设备，实际提交按当前缓冲选择队列。
                        // Only used to bind the device. The native Present selects its own buffer.
                        pairedNativeQueue = capture.nativeResize.observed
                            ? capture.nativeResize.buffers[0].Get() : capture.nativeCommandQueue;
                        pairedNativeQueue->AddRef();
                    }
                }
            }
        }
        if (!isNativePostFgSwapChain && hasWindowCapture && !matchedAppChain) return;
    }
    struct ReleasePairedQueue {
        ID3D12CommandQueue*& q;
        ~ReleasePairedQueue() { SafeRelease(&q); }
    } releasePairedQueue{pairedNativeQueue};
    if (restoreRevision) RestoreWatch(swapChain, swapChainIdentity, restoreRevision);

    // 帧生成底层真实交换链呈现路径：只做轻量 D3D12 纹理合成，不运行 g_prepareCb、模组回调或帧率统计
    // Frame-generation underlying real swap-chain present path: lightweight D3D12 texture composite only, never running g_prepareCb, mod callbacks or frame stats
    if (isNativePostFgSwapChain) {
        g_postFgNativeSwapChainIdentity.store(swapChainIdentity, std::memory_order_release);
        g_postFgNativePresentTick.store(GetTickCount64(), std::memory_order_release);
        if (!HasDrawableSwapChainHooks(
                g_dxgiSwapChainHookStatusMask.load(std::memory_order_acquire)) ||
            IsIconic(gameWindow)) {
            return;
        }
        if (!g_postFgOverlayReady.load(std::memory_order_acquire) &&
            g_presentRendererResizeState.load(std::memory_order_acquire) ==
                PresentRendererResizeState::Idle) {
            return;
        }
        std::unique_lock lock(g_overlayRenderMutex, std::try_to_lock);
        if (!lock) return;
        if (g_resizeInProgress.load(std::memory_order_acquire) != 0) return;
        ApplyPendingColor(swapChainIdentity, pairedAppIdentity);
        const PresentRendererResizeState resizeState =
            g_presentRendererResizeState.load(std::memory_order_acquire);
        if (resizeState != PresentRendererResizeState::Idle) {
            if (g_backend.TryReleaseGpuResourcesWithoutWait()) {
                PresentRendererResizeState expected = resizeState;
                if (!g_presentRendererResizeState.compare_exchange_strong(
                        expected, PresentRendererResizeState::Idle,
                        std::memory_order_acq_rel)) {
                    return;
                }
            } else if (resizeState != PresentRendererResizeState::RebindAfterSuccess ||
                       !g_backend.CanSubmitOn(swapChain)) {
                // 与主路径同一口径：ReleaseForRetry 必须让出后台缓冲给游戏重试 resize；旧绑定不匹配
                // （尺寸或格式真正变化）也无法继续绘制，两种情况本帧都跳过。
                // Same rule as the main path: ReleaseForRetry must yield the back buffers for the game's resize
                // retry, and a mismatched binding (size or format really changed) cannot keep drawing; both skip
                // this frame.
                return;
            }
        }
        // 即使推迟重绑也不能重放已在插帧前消费的批次。
        // A deferred rebind must never replay a batch consumed before frame generation.
        if (!g_postFgOverlayReady.load(std::memory_order_acquire)) return;
        const auto target = SelectPresentTarget(swapChain, swapChainIdentity);
        if (!target.queue || !target.native) return;
        if (!g_backend.CanSubmitOn(swapChain)) {
            const bool hintValid =
                g_presentColorSpaceHintValid.load(std::memory_order_acquire) != 0 &&
                (g_presentColorSpaceHintIdentity == swapChainIdentity ||
                 (pairedAppIdentity && g_presentColorSpaceHintIdentity == pairedAppIdentity));
            const auto hintCs = static_cast<DXGI_COLOR_SPACE_TYPE>(
                g_presentColorSpaceHint.load(std::memory_order_acquire));
            target.queue->AddRef();
            if (!g_backend.BindD3D12(swapChain, target.queue.Get(), hintCs, hintValid)) {
                return;
            }
        }
        const auto res = g_backend.SubmitPreparedOverlay(target);
        if (res.swapChainChanged || g_backend.IsGpuSubmitFailed()) {
            g_postFgOverlayReady.store(false, std::memory_order_release);
            RequestPresentRebind();
        }
        return;
    }

    // 未进入 drawable 的交换链也先完成热键与窗口树准备；渲染仅在完整钩子链可用时继续。
    // Prepare hotkeys and the window tree even before a drawable swap chain is captured; rendering continues only when the complete hook chain is ready.
    // 整个回调在 prepare 锁内串行执行，避免两条交换链在不同线程并发读写回调内的普通字段。
    // The whole callback runs serialized under the prepare lock so two swap chains on different threads cannot concurrently
    // read and write the callback's plain fields.
    bool shouldDraw = false;
    {
        std::lock_guard prepareLock(g_prepareCbMutex);
        shouldDraw = g_prepareCb ? g_prepareCb(gameWindow) : false;
    }
    if (!shouldDraw) {
        g_postFgOverlayReady.store(false, std::memory_order_release);
    }
    if (!HasDrawableSwapChainHooks(
            g_dxgiSwapChainHookStatusMask.load(std::memory_order_acquire))) {
        return;
    }

    std::unique_lock lock(g_overlayRenderMutex, std::try_to_lock);
    if (!lock) {
        g_postFgOverlayReady.store(false, std::memory_order_release);
        return;
    }
    ApplyPendingColor(swapChainIdentity, pairedNativeIdentity);
    // 只有通过窗口与代理筛选的呈现入口才发布帧信息；回调读取的是同一完整快照。
    // Only a present passing window and proxy filters publishes frame data; callbacks read one coherent snapshot.
    LARGE_INTEGER presentTime{}, frequency{};
    if (QueryPerformanceCounter(&presentTime) && QueryPerformanceFrequency(&frequency)) {
        if (g_frameStats.Record(swapChainIdentity, reinterpret_cast<std::uintptr_t>(swapChainWindow),
                                reinterpret_cast<std::uintptr_t>(gameWindow), false, presentTime.QuadPart, frequency.QuadPart)) {
            // 帧号计数器与帧统计接受同一口径的呈现帧：通过窗口与代理过滤才递增。
            // The frame counter follows the same accepted-present rule as the frame stats: only presents
            // passing the window and proxy filters increment it.
            g_presentedFrameCounter.fetch_add(1, std::memory_order_relaxed);
        }
    }
    const PresentRendererResizeState resizeStateBeforeLock =
        g_presentRendererResizeState.load(std::memory_order_acquire);
    if (!shouldDraw &&
        resizeStateBeforeLock == PresentRendererResizeState::Idle) {
        return;
    }
    if (IsIconic(gameWindow)) return;

    // 持锁后再查一次：另一线程的 resize 可能在入口检查之后才开始
    // Re-check under the lock: a resize on another thread may have started after the entry check
    if (g_resizeInProgress.load(std::memory_order_acquire) != 0) return;

    const PresentRendererResizeState resizeState =
        g_presentRendererResizeState.load(std::memory_order_acquire);
// ReleaseForRetry / RebindAfterSuccess：无等待释放旧资源（GPU 未完成则下一帧再试），成功后转回 Idle 并按当前描述重新绑定。
// ReleaseForRetry / RebindAfterSuccess: release stale resources without waiting (retry next frame if the GPU is not done), then go back to Idle and rebind from the current desc.
// 后端不跨帧持有 backbuffer，重绑不会妨碍游戏重试 ResizeBuffers；游戏若从不重试，也不会永久停在 ReleaseForRetry。
// The backend holds no back buffer across frames, so rebinding cannot block a ResizeBuffers retry; if the game never retries, we no longer stay in ReleaseForRetry forever.
    if (resizeState != PresentRendererResizeState::Idle) {
        if (g_backend.TryReleaseGpuResourcesWithoutWait()) {
            PresentRendererResizeState expected = resizeState;
            if (!g_presentRendererResizeState.compare_exchange_strong(
                    expected, PresentRendererResizeState::Idle,
                    std::memory_order_acq_rel)) {
                return;
            }
        } else if (resizeState != PresentRendererResizeState::RebindAfterSuccess ||
                   !g_backend.CanSubmitOn(swapChain)) {
            // GPU 占用推迟释放时仍必须跳帧的两种情况：ReleaseForRetry 要让出后台缓冲，给游戏重试
            // ResizeBuffers 让路；RebindAfterSuccess 但旧绑定已与交换链不匹配（尺寸或格式真正变化），
            // 旧资源无法正确绘制新后台缓冲。二者都只能等 GPU 排空后重绑。
            // Two cases still skip the frame when a busy GPU defers the release: ReleaseForRetry must yield the
            // back buffers so the game's ResizeBuffers retry can succeed; under RebindAfterSuccess a binding that
            // no longer matches the swap chain (size or format really changed) cannot draw the new back buffers
            // correctly. Both wait for the GPU to drain and then rebind.
            return;
        }
        // RebindAfterSuccess 且旧绑定仍匹配（Alt+Tab 最常见的同分辨率 resize）：GPU 忙只是推迟释放，
        // 本帧继续用旧绑定合成叠加层，避免把无叠加层的原游戏帧直接呈现出来造成闪烁；释放与重绑
        // 顺延到之后 GPU 空闲的帧再执行。后端不跨帧持有后台缓冲，逐帧重新获取，旧绑定可直接画进
        // resize 后的新后台缓冲。
        // RebindAfterSuccess with a still-matching binding (the usual same-resolution resize on Alt+Tab): a busy
        // GPU only defers the release, so keep compositing the overlay with the old binding this frame instead of
        // presenting the bare game frame and flickering; the release and rebind slide to a later frame once the
        // GPU drains. The backend holds no back buffer across frames and re-fetches it every frame, so the old
        // binding draws straight into the post-resize back buffers.
    }
    if (!shouldDraw) return;

    const ULONGLONG now = GetTickCount64();
    if (now < g_rendererRetryAfterTick.load(std::memory_order_relaxed)) return;

    // 配对链活跃时整帧共用一份录制，只有未在插帧前提交的批次才交给原生链。
    // With a live pair, only recordings left unconsumed before FG go to the native chain.
    // 存活判定带迟滞（hysteresis）：原生链一旦确认存活（身份匹配且有呈现记录），静默宽限期放宽到
    // kPostFgSilenceGraceMs，而不是 250ms 硬超时。always-on-top 窗口（如 StrokesPlus.net）显示/隐藏时，
    // DWM 会在独立翻转与合成翻转之间切换、Streamline FG 也可能随之暂停，原生链短暂停止呈现而应用链照常
    // 呈现；250ms 硬超时会让本线程在“只录制供原生链合成”与“直接渲染提交”之间来回翻转——每次翻转都会清掉
    // g_postFgOverlayReady（原生链随之停止合成，叠加层整帧消失）、在应用链上重放完整渲染（叠加层被烘进 FG
    // 输入帧，恢复合成后再次叠加形成重影），还可能触发重绑并释放游戏帧副本纹理，表现为叠加层闪烁。
    // alt+tab 时游戏整体停止呈现、Present 钩子不再被调用，不存在这种半在线翻转，行为不受影响；帧生成真正
    // 关闭时原生链通常被销毁重建（配对身份变化或记录被淘汰），会立即回退，不受宽限期拖累。
    // Liveness check with hysteresis: once the native chain is confirmed alive (identity matched and has a
    // present record), the silence grace widens to kPostFgSilenceGraceMs instead of a hard 250ms timeout.
    // When an always-on-top window (e.g. StrokesPlus.net) shows/hides, DWM switches between independent and
    // composed flip and Streamline FG may pause with it, so the native chain briefly stops presenting while
    // the app chain keeps going; a hard 250ms timeout flips this thread between "record-only for native
    // compositing" and "direct render+submit" — each flip clears g_postFgOverlayReady (the native chain stops
    // compositing and the overlay vanishes for whole frames), replays the full render on the app chain (the
    // overlay is baked into FG input frames and composited again after resume, causing double images), and can
    // trigger rebinds that release the game-frame copy texture: visible overlay flicker. On alt+tab the game
    // stops presenting entirely so the hook is not called and no half-online flip occurs; when FG is genuinely
    // turned off the native chain is usually destroyed and recreated (pairing identity changes or the record
    // is evicted), which falls back immediately regardless of the grace period.
    constexpr ULONGLONG kPostFgSilenceGraceMs = 5000;
    const ULONGLONG nativePresentTick = g_postFgNativePresentTick.load(std::memory_order_acquire);
    const bool postFgActive =
        pairedNativeSwapChain != nullptr &&
        pairedNativeQueue != nullptr &&
        pairedNativeIdentity != 0 &&
        nativePresentTick != 0 &&
        g_postFgNativeSwapChainIdentity.load(std::memory_order_acquire) == pairedNativeIdentity &&
        (now - nativePresentTick) <= kPostFgSilenceGraceMs;

    // 存在配对原生链时记录激活状态翻转，方便从日志定位 always-on-top 窗口引发的抖动；
    // 首次评估只记录状态不写日志，之后每次翻转限一条
    // Log activation-state flips while a paired native chain exists, so always-on-top-window-induced
    // flapping is diagnosable from the log; the first evaluation only records the state, and each
    // subsequent flip emits one line
    if (pairedNativeSwapChain != nullptr && pairedNativeIdentity != 0) {
        const int state = postFgActive ? 1 : 0;
        const int previous = g_postFgAppChainState.exchange(state, std::memory_order_acq_rel);
        if (previous >= 0 && previous != state) {
            LogInfo("post_fg_app_chain_state=%d; silence_ms=%llu; native_swap_chain=0x%llx",
                    state,
                    static_cast<unsigned long long>(
                        nativePresentTick != 0 ? now - nativePresentTick : 0),
                    static_cast<unsigned long long>(pairedNativeIdentity));
        }
    }

    const bool wantsPreFg = postFgActive && g_hasPreFgLayersCb && g_hasPreFgLayersCb();
    if (!wantsPreFg && g_preFgBackend.IsBound()) g_preFgBackend.TryReleaseGpuResourcesWithoutWait();
    if (postFgActive) {
        if (!g_postFgLogged.exchange(true, std::memory_order_acq_rel)) {
            LogInfo("post_fg_compositing=1; app_swap_chain=0x%llx; native_swap_chain=0x%llx",
                    static_cast<unsigned long long>(swapChainIdentity),
                    static_cast<unsigned long long>(pairedNativeIdentity));
        }
        if (!g_backend.CanSubmitOn(pairedNativeSwapChain.Get())) {
            const bool hintValid =
                g_presentColorSpaceHintValid.load(std::memory_order_acquire) != 0 &&
                (g_presentColorSpaceHintIdentity == swapChainIdentity ||
                 g_presentColorSpaceHintIdentity == pairedNativeIdentity);
            const auto hintCs = static_cast<DXGI_COLOR_SPACE_TYPE>(
                g_presentColorSpaceHint.load(std::memory_order_acquire));
            pairedNativeQueue->AddRef();
            if (!g_backend.BindD3D12(pairedNativeSwapChain.Get(), pairedNativeQueue, hintCs, hintValid)) {
                g_postFgOverlayReady.store(false, std::memory_order_release);
                g_rendererRetryAfterTick.store(now + 1000, std::memory_order_relaxed);
                return;
            }
        }
        g_postFgOverlayReady.store(false, std::memory_order_release);
        const auto res = g_backend.RenderOverlayOnly(g_selfModule, g_renderCb);
        if (g_backend.IsGpuSubmitFailed()) {
            RequestPresentRebind();
            g_rendererRetryAfterTick.store(now + 250, std::memory_order_relaxed);
            return;
        }
        if (!res.keepOpen) {
            if (g_closeCb) g_closeCb(false);
            return;
        }
        if (res.recreateTarget) {
            g_rendererRetryAfterTick.store(now + 250, std::memory_order_relaxed);
            return;
        }
        if (!res.submitted) return;

        bool preFgHandled = false;
        if (wantsPreFg && now >= g_preFgRetryAfterTick) {
            const auto appTarget = SelectPresentTarget(swapChain, swapChainIdentity);
            const auto& appQueue = appTarget.queue;
            if (!appQueue) {
                if ((g_preFgFallbackLoggedMask.fetch_or(kPreFgFallbackNoAppQueue, std::memory_order_acq_rel) &
                     kPreFgFallbackNoAppQueue) == 0) {
                    LogInfo("pre_fg_overlay_fallback=1; reason=no_app_queue; app_swap_chain=0x%llx",
                            static_cast<unsigned long long>(swapChainIdentity));
                }
            } else if (!g_backend.CanSubmitPreFgOn(swapChain)) {
                if ((g_preFgFallbackLoggedMask.fetch_or(kPreFgFallbackIncompatible, std::memory_order_acq_rel) &
                     kPreFgFallbackIncompatible) == 0) {
                    LogInfo("pre_fg_overlay_fallback=1; reason=incompatible_swap_chain; app_swap_chain=0x%llx",
                            static_cast<unsigned long long>(swapChainIdentity));
                }
            } else {
                const bool isolated = appQueue.Get() != pairedNativeQueue ||
                                      g_backend.GetBoundSwapChain() != swapChain;
                auto& backend = isolated ? g_preFgBackend : g_backend;
                const auto color = static_cast<DXGI_COLOR_SPACE_TYPE>(g_backend.GetBoundColorSpace());
                const bool ready = !isolated || backend.PreparePreFg(swapChain, appQueue.Get(), color);
                if (!isolated && g_preFgBackend.IsBound()) g_preFgBackend.TryReleaseGpuResourcesWithoutWait();
                preFgHandled = ready && backend.SubmitPreparedPreFg(appTarget, g_backend);
                if (!ready || backend.IsGpuSubmitFailed()) g_preFgRetryAfterTick = now + 1000;
                if (preFgHandled) {
                    if (!g_preFgActiveLogged.exchange(true, std::memory_order_acq_rel)) {
                        LogInfo("pre_fg_overlay=1; scope=all; app_swap_chain=0x%llx; native_swap_chain=0x%llx; color_mode=%d; isolated_queue=%d",
                                static_cast<unsigned long long>(swapChainIdentity),
                                static_cast<unsigned long long>(pairedNativeIdentity),
                                backend.GetColorMode(), isolated ? 1 : 0);
                    }
                } else if ((g_preFgFallbackLoggedMask.fetch_or(kPreFgFallbackSubmitFailed, std::memory_order_acq_rel) &
                            kPreFgFallbackSubmitFailed) == 0) {
                    LogWarn("pre_fg_overlay_fallback=1; reason=submit_failed; app_swap_chain=0x%llx",
                            static_cast<unsigned long long>(swapChainIdentity));
                }
            }
        }
        if (g_backend.IsGpuSubmitFailed()) {
            g_postFgOverlayReady.store(false, std::memory_order_release);
            RequestPresentRebind();
            g_rendererRetryAfterTick.store(now + 250, std::memory_order_relaxed);
            return;
        }
        if (!preFgHandled) g_postFgOverlayReady.store(true, std::memory_order_release);
        return;
    }

    g_postFgOverlayReady.store(false, std::memory_order_release);
    const auto target = SelectPresentTarget(swapChain, swapChainIdentity);
    auto* frameQueue = target.queue.Get();
    if (target.revision && !frameQueue) {
        // 无有效映射时释放菜单输入，不能使用旧队列。
        // A known chain lost its queue mapping. Release menu input instead of using a stale queue.
        if (g_closeCb) g_closeCb(true);
        return;
    }
    if (!frameQueue && g_backend.IsD3D12() && g_backend.CanSubmitOn(swapChain)) return;

    if (!g_backend.CanSubmitOn(swapChain)) {
        const bool hintValid =
            g_presentColorSpaceHintValid.load(std::memory_order_acquire) != 0 &&
            g_presentColorSpaceHintIdentity == swapChainIdentity;
        const auto hintCs = static_cast<DXGI_COLOR_SPACE_TYPE>(
            g_presentColorSpaceHint.load(std::memory_order_acquire));

        bool bound = false;
        if (frameQueue) {
            frameQueue->AddRef();
            bound = g_backend.BindD3D12(swapChain, frameQueue, hintCs,
                                        hintValid);
        }
        if (!bound) {
            bound = g_backend.BindD3D11(swapChain, hintCs, hintValid);
        }
// 两种后端都绑定失败：冷却 1000ms 后再试，避免逐帧重试
// Both backends failed to bind: cool down for 1000ms before retrying to avoid per-frame retries
        if (!bound) {
            g_rendererRetryAfterTick.store(now + 1000,
                                           std::memory_order_relaxed);
            return;
        }
    }

    const auto res = g_backend.RenderAndSubmit(target, g_selfModule, g_renderCb);

    if (res.swapChainChanged || g_backend.IsGpuSubmitFailed()) {
        RequestPresentRebind();
        if (g_backend.IsGpuSubmitFailed())
            g_rendererRetryAfterTick.store(now + 250, std::memory_order_relaxed);
    } else if (!res.keepOpen && g_closeCb) {
        g_closeCb(false);
// 渲染目标被重建：冷却 250ms 后重试绑定
// Render target was recreated: cool down 250ms before rebinding
    } else if (res.recreateTarget) {
        g_rendererRetryAfterTick.store(now + 250, std::memory_order_relaxed);
    }
}

// ===== SwapChain 钩子回调（对齐 CrimsonRoute） =====
// ===== SwapChain hook callbacks (aligned with CrimsonRoute) =====
// 两种 Present 入口共用渲染流程，保留每个钩子槽的原函数与异常安全重入复位。
// Share rendering between Present entries while retaining each hook slot's original function and exception-safe reentry reset.
template <typename Fn, typename SwapChain, typename... Extra>
HRESULT CallPresentWithOverlay(Fn original, SwapChain* swapChain, UINT syncInterval, UINT flags, Extra... extra) {
    g_presentEntryCount.fetch_add(1, std::memory_order_relaxed);
    if (g_recordingOverlay) return original ? original(swapChain, syncInterval, flags, extra...) : E_FAIL;
    const auto identity = swapChain ? CanonicalComIdentityToken(swapChain) : 0;
    if (g_presentHookDepth >= 4 ||
        (identity != 0 && identity == g_activePresentSwapChainIdentity)) {
        return original ? original(swapChain, syncInterval, flags, extra...) : E_FAIL;
    }
    const auto previousIdentity = g_activePresentSwapChainIdentity;
    g_activePresentSwapChainIdentity = identity;
    ++g_presentHookDepth;
    struct ResetPresent {
        std::uintptr_t prev;
        ~ResetPresent() {
            --g_presentHookDepth;
            g_activePresentSwapChainIdentity = prev;
        }
    } resetPresent{previousIdentity};
    if ((flags & DXGI_PRESENT_TEST) == 0) {
        // 录制期间禁止递归取锁。进入原始 Present 前恢复，允许底层交换链正常合成。
        // Prevent recursive lock acquisition while recording. Allow native composition inside the original Present.
        struct RecordingScope {
            RecordingScope() { g_recordingOverlay = true; }
            ~RecordingScope() { g_recordingOverlay = false; }
        } recording;
        try { RenderPresentOverlay(swapChain, flags); } catch (...) {}
        (void)InstallRealSwapChainHooks(swapChain, false);
    }
    return original ? original(swapChain, syncInterval, flags, extra...) : E_FAIL;
}

// 各入口独立记录在途调用，原函数由对应池槽传入。
// Track in-flight calls at each entry, receiving the original function from its corresponding pool slot.
HRESULT STDMETHODCALLTYPE PresentHook(DxgiPresentFn original, IDXGISwapChain* swapChain,
                                      UINT syncInterval, UINT flags) {
    ScopedRuntimeHookCall hookCall;
    return CallPresentWithOverlay(original, swapChain, syncInterval, flags);
}

HRESULT STDMETHODCALLTYPE Present1Hook(DxgiPresent1Fn original, IDXGISwapChain1* swapChain,
                                       UINT syncInterval, UINT flags, const DXGI_PRESENT_PARAMETERS* parameters) {
    ScopedRuntimeHookCall hookCall;
    return CallPresentWithOverlay(original, swapChain, syncInterval, flags, parameters);
}

// 只记录成功请求，在下一次匹配的呈现中更新颜色状态。
// Record successful requests and update color state on the next matching present.
HRESULT STDMETHODCALLTYPE SetColorSpace1Hook(DxgiSetColorSpaceFn original,
    IDXGISwapChain3* swapChain, DXGI_COLOR_SPACE_TYPE colorSpace) {
    ScopedRuntimeHookCall hookCall;
    const HRESULT result = original ? original(swapChain, colorSpace) : E_FAIL;
    if (swapChain && SUCCEEDED(result)) {
        if (GetSwapChainWindow(swapChain) != g_overlayGameWindow.load(std::memory_order_acquire)) return result;
        const auto identity = CanonicalComIdentityToken(swapChain);
        if (!identity) return result;
        std::lock_guard lock(g_colorUpdateMutex);
        g_pendingColorChain = identity;
        g_pendingColor = colorSpace;
        g_colorUpdatePending.store(true, std::memory_order_release);
    }
    return result;
}

// resize 开始：仅跟踪游戏窗口的交换链，递增 resize 计数并进入 ReleaseForRetry
// Resize start: track only the game window's swap chain, bump the resize counter and enter ReleaseForRetry
bool BeginPresentResize(IDXGISwapChain* swapChain) {
    if (!swapChain ||
        (g_dxgiSwapChainHookStatusMask.load(std::memory_order_acquire) &
         (kSwapChainResizeHook | kSwapChainResize1Hook)) == 0 ||
        !IsRuntimeHooksActive() ||
        GetSwapChainWindow(swapChain) !=
            g_overlayGameWindow.load(std::memory_order_acquire)) {
        return false;
    }
    g_resizeInProgress.fetch_add(1, std::memory_order_acq_rel);
    g_postFgOverlayReady.store(false, std::memory_order_release);
    g_presentRendererResizeState.store(
        PresentRendererResizeState::ReleaseForRetry, std::memory_order_release);
    return true;
}

// resize 结束：若已跟踪则递减 resize 计数
// Resize end: decrement the resize counter if it was tracked
void FinishPresentResize(bool tracked) {
    if (tracked) g_resizeInProgress.fetch_sub(1, std::memory_order_acq_rel);
}

// resize 前尝试无等待释放渲染器 GPU 资源；拿不到渲染锁则放弃，避免阻塞游戏线程
// Try releasing renderer GPU resources without waiting before a resize; give up if the render lock is held so the game thread never blocks
bool TryReleasePresentRendererBeforeResize(IDXGISwapChain* swapChain) {
    std::unique_lock<std::timed_mutex> lock(g_overlayRenderMutex, std::try_to_lock);
    if (!lock.owns_lock()) return false;
    if (g_preFgBackend.GetBoundSwapChain() == swapChain &&
        !g_preFgBackend.TryReleaseGpuResourcesWithoutWait()) return false;
    if (!g_backend.GetBoundSwapChain() ||
        g_backend.GetBoundSwapChain() != swapChain) {
        return true;
    }
    return g_backend.TryReleaseGpuResourcesWithoutWait();
}

// ResizeBuffers1 成功后捕获逐缓冲 present 队列：逐个 QI 为 ID3D12CommandQueue、解包 Streamline、校验 DIRECT 类型与设备匹配
// After ResizeBuffers1 succeeds, capture the per-back-buffer present queues: QI each to ID3D12CommandQueue, unwrap Streamline, verify DIRECT type and device match
void CaptureResizePresentQueues(IDXGISwapChain3* swapChain, UINT bufferCount,
                                IUnknown* const* presentQueues) {
    if (!swapChain) return;
    ResizeQueues next;
    next.observed = true;
    bool valid = presentQueues && bufferCount && bufferCount <= next.buffers.size();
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
        LogInfo("resize_buffers1_present_queues=%s; requested_count=%u; captured_count=%u; skip_submit=%d",
                valid ? "updated" : "unusable", bufferCount, valid ? bufferCount : 0u, valid ? 0 : 1);
    }
}

void ResetResizePresentQueues(IDXGISwapChain* swapChain) {
    if (swapChain) StoreResizePresentQueues(CanonicalComIdentityToken(swapChain), {});
}

// IDXGISwapChain::ResizeBuffers 钩子：调用前后维护非阻塞 resize 状态机
// IDXGISwapChain::ResizeBuffers hook: maintain the non-blocking resize state machine around the original call
// 两种 Resize 入口共用结果状态处理，作用域守卫仍负责释放在途计数。
// Share result-state handling between Resize entries while scope guards still release in-flight counts.
void StorePresentResizeResult(bool tracked, HRESULT result) {
    if (tracked) {
        g_presentRendererResizeState.store(
            SUCCEEDED(result)
                ? PresentRendererResizeState::RebindAfterSuccess
                : (IsRetryableResizeFailure(result)
                       ? PresentRendererResizeState::ReleaseForRetry
                       : PresentRendererResizeState::Idle),
            std::memory_order_release);
    }
}

// resize 因渲染器忙而推迟时限频记录一次日志，避免游戏逐帧重试刷屏
// Rate-limited log for a resize deferred because the renderer is busy, so per-frame game retries cannot spam the log
void LogResizeDeferred(const char* entry) {
    static std::atomic<ULONGLONG> nextLog{0};
    const ULONGLONG now = GetTickCount64();
    auto next = nextLog.load(std::memory_order_relaxed);
    if (now >= next && nextLog.compare_exchange_strong(next, now + 5000, std::memory_order_relaxed)) {
        LogWarn("present_resize_deferred=1; reason=renderer_busy; entry=%s", entry);
    }
}

HRESULT STDMETHODCALLTYPE ResizeBuffersHook(DxgiResizeBuffersFn original, IDXGISwapChain* swapChain,
                                            UINT bufferCount, UINT width,
                                            UINT height, DXGI_FORMAT format,
                                            UINT flags) {
    ScopedRuntimeHookCall hookCall;
    const bool tracked = BeginPresentResize(swapChain);
    struct EndResize { bool tracked; ~EndResize() { FinishPresentResize(tracked); } } endResize{tracked};
    if (tracked && !TryReleasePresentRendererBeforeResize(swapChain)) {
        // 拿不到渲染锁或 GPU 仍在使用后台缓冲：不调用原 ResizeBuffers。
        // Render lock unavailable or GPU still using the back buffers: do not call the original ResizeBuffers.
        // 向游戏返回可重试的 WAS_STILL_DRAWING，避免在渲染器仍引用后台缓冲时让游戏释放它们。
        // Return retryable WAS_STILL_DRAWING to the game so buffers the renderer still references are never released.
        LogResizeDeferred("ResizeBuffers");
        const HRESULT busy = DXGI_ERROR_WAS_STILL_DRAWING;
        StorePresentResizeResult(tracked, busy);
        return busy;
    }
    const HRESULT result =
        original ? original(swapChain, bufferCount, width, height, format, flags)
                 : E_FAIL;
    if (SUCCEEDED(result)) ResetResizePresentQueues(swapChain);
    StorePresentResizeResult(tracked, result);
    return result;
}

// IDXGISwapChain3::ResizeBuffers1 钩子：成功时额外捕获逐缓冲 present 队列
// IDXGISwapChain3::ResizeBuffers1 hook: on success also capture the per-back-buffer present queues
HRESULT STDMETHODCALLTYPE ResizeBuffers1Hook(DxgiResizeBuffers1Fn original,
    IDXGISwapChain3* swapChain, UINT bufferCount, UINT width, UINT height,
    DXGI_FORMAT format, UINT flags, const UINT* nodeMasks,
    IUnknown* const* presentQueues) {
    ScopedRuntimeHookCall hookCall;
    const bool tracked = BeginPresentResize(swapChain);
    struct EndResize { bool tracked; ~EndResize() { FinishPresentResize(tracked); } } endResize{tracked};
    if (tracked && !TryReleasePresentRendererBeforeResize(swapChain)) {
        // 与 ResizeBuffers 同口径：渲染器忙时不调用原 ResizeBuffers1，返回可重试错误
        // Same rule as ResizeBuffers: when the renderer is busy, skip the original ResizeBuffers1 and return a retryable error
        LogResizeDeferred("ResizeBuffers1");
        const HRESULT busy = DXGI_ERROR_WAS_STILL_DRAWING;
        StorePresentResizeResult(tracked, busy);
        return busy;
    }
    const HRESULT result = original
        ? original(swapChain, bufferCount, width, height, format, flags,
                   nodeMasks, presentQueues)
        : E_FAIL;
    if (SUCCEEDED(result)) CaptureResizePresentQueues(swapChain, bufferCount, presentQueues);
    StorePresentResizeResult(tracked, result);
    return result;
}

// ===== SwapChain vtable 钩子的部分发布与补装 =====
// ===== Partial publication and retry of SwapChain vtable hooks =====
// 每个入槽独立安装并发布，允许暂时只取得 Present 或 Resize 之一；后续捕获和呈现会补齐缺失入口
// Install and publish each entry independently so Present or Resize may become available first; later captures and presents retry missing entries
using PresentHooks = MethodHookPool<DxgiPresentFn, &PresentHook>;
using Present1Hooks = MethodHookPool<DxgiPresent1Fn, &Present1Hook>;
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
    if (!HasDrawableSwapChainHooks(mask) &&
        HasDrawableSwapChainHooks(publishedMask)) {
        LogInfo("swap_chain_hooks_available=1; mask=0x%x", publishedMask);
    }
    return true;
}

// 只读已持有的接口，不在捕获锁内调用代理或安装钩子。
// Sample the referenced views without calling the proxy or installing hooks under the capture lock.
SwapChainHookSlots ReadSwapChainHookSlots(const SwapChainWatch& watch) {
    auto* v1 = watch.separate1 ? watch.separate1.Get() : watch.chain.Get();
    auto* v3 = watch.separate3 ? watch.separate3.Get() : watch.chain.Get();
    return {ReadVtableSlot(watch.chain.Get(), 8),
            ReadVtableSlot(watch.chain.Get(), 13),
            watch.has1 ? ReadVtableSlot(v1, 22) : nullptr,
            watch.has3 ? ReadVtableSlot(v3, 39) : nullptr,
            watch.has3 ? ReadVtableSlot(v3, 38) : nullptr};
}

using HookSnapshots = std::array<HookSnapshot, kMaxCapturedQueues * 2>;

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
    const auto sample = [&](const SwapChainWatch& watch, std::uintptr_t identity) {
        if (!watch.chain) return;
        auto& item = result[count++];
        item.key = watch.chain.Get();
        item.identity = identity;
        item.revision = revision;
        std::memcpy(&item.table, item.key, sizeof(item.table));
        item.slots = ReadSwapChainHookSlots(watch);
    };
    for (const auto& capture : g_capturedD3D12Queues) {
        sample(capture.appWatch, capture.appSwapChainIdentity);
        sample(capture.nativeWatch, capture.nativeSwapChainIdentity);
    }
    return result;
}

// 槽位目标已读取时的安装核心：给每个目标补装内联钩子并发布状态（调用方持有 g_gameSwapChainHookMutex）
// Installation core with slot targets already read: installs inline hooks on each target and publishes state (caller holds g_gameSwapChainHookMutex)
bool InstallRealSwapChainHooksLocked(IDXGISwapChain* swapChain, const void* table,
                                      const SwapChainHookSlots& slots) {
    // Present1 与 Present 共用实现时同一目标只能安装一种调用约定，共址时安装四参数 Present1 跳板统一接管。
    // When Present1 and Present share an implementation, one target can hold only one calling convention; on a shared address the four-argument Present1 detour takes over both entries.
    const bool present1Shared = slots.present1 && slots.present1 == slots.present;
    std::uint32_t installedBits = 0;
    std::uint32_t replacedBits = 0;
    if (present1Shared) {
        // 共址时必须装四参数跳板：它原样转发 R9。
        // On a shared address the four-argument detour is mandatory: it forwards R9 verbatim.
        // 三参数 Present 调用多出的 R9 会被原函数忽略，四参数 Present1 调用则不会丢失 pPresentParameters。
        // A three-argument Present call's extra R9 is ignored by the original, while a four-argument Present1 call keeps pPresentParameters.
        // 反之三参数跳板会吞掉四参数调用的 R9，属于 ABI 未定义行为。
        // A three-argument detour would instead swallow R9, which is undefined behavior at the ABI level.
        if (Present1Hooks::Install(const_cast<void*>(slots.present1))) {
            installedBits |= kSwapChainPresentHook | kSwapChainPresent1Hook;
            replacedBits |= kSwapChainPresent1Hook;
        }
    } else if (PresentHooks::Install(const_cast<void*>(slots.present))) {
        installedBits |= kSwapChainPresentHook;
    }
    if (ResizeHooks::Install(const_cast<void*>(slots.resize))) {
        installedBits |= kSwapChainResizeHook;
    }
    if (!present1Shared && slots.present1 &&
        Present1Hooks::Install(const_cast<void*>(slots.present1))) {
        // Present1 可用时使用其完整参数签名，并移除 Present 入口为同一实现预留的共用标记。
        // When Present1 is available, use its complete signature and remove the shared marker reserved by Present.
        installedBits |= kSwapChainPresent1Hook;
        replacedBits |= kSwapChainPresentHook;
    }
    if (slots.resize1 && Resize1Hooks::Install(const_cast<void*>(slots.resize1))) {
        installedBits |= kSwapChainResize1Hook;
    }
    if (slots.color && ColorHooks::Install(const_cast<void*>(slots.color))) {
        installedBits |= kSwapChainColorHook;
    }
    const std::uint32_t finalMask = installedBits;
    (void)PublishSwapChainHook(swapChain, finalMask, replacedBits);
    g_chainHooks.Record(swapChain, table, HasDrawableSwapChainHooks(finalMask),
                        GetTickCount64(), slots);
    return HasDrawableSwapChainHooks(finalMask);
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

// Present 类槽位的目标可能由 Present 池或 Present1 池持有（共址时统一由四参数池接管），诊断时两边都要查询
// A present-slot target may be held by either the Present pool or the Present1 pool (on a shared address the four-argument pool takes over), so diagnostics must query both
bool AnyPresentPoolHooksTarget(const void* target) {
    return PresentHooks::HooksTarget(target) || Present1Hooks::HooksTarget(target);
}

// 判断目标入口是否仍跳转到两个 Present 池中任意一个的跳板
// Whether the target entry still jumps to a detour of either Present pool
bool AnyPresentPoolOwnsEntryJump(const void* target) {
    return PresentHooks::OwnsEntryJump(target) || Present1Hooks::OwnsEntryJump(target);
}

// 入口诊断：Present 入口计数停滞且槽位未变时，检查我们的补丁是否仍在函数入口；只记录日志，绝不重新改写第三方占据的入口（避免 Hook 抢夺导致游戏崩溃）
// Entry diagnostics: when the Present entry counter stalls with unchanged slots, check whether our patch is still at the function entry; log only, never rewrite entries occupied by third parties (avoids hook fights that can crash the game)
void DiagnoseSwapChainHookEntry(const SwapChainHookSlots& slots) {
    struct EntryCheck {
        const void* target;
        bool hooked;
        bool owns;
        const char* slot;
    };
    const EntryCheck checks[] = {
        {slots.present, AnyPresentPoolHooksTarget(slots.present),
         AnyPresentPoolOwnsEntryJump(slots.present), "present"},
        {slots.present1, AnyPresentPoolHooksTarget(slots.present1),
         AnyPresentPoolOwnsEntryJump(slots.present1), "present1"},
    };
    for (const auto& check : checks) {
        if (!check.target || !check.hooked || check.owns) continue;
        const ULONGLONG now = GetTickCount64();
        if (now < g_swapChainEntryLogTick.load(std::memory_order_relaxed)) return;
        g_swapChainEntryLogTick.store(now + 10000, std::memory_order_relaxed);
        // 解码入口跳转，记录当前占据入口的模块名，地址打码
        // Decode the entry jump and record the module currently occupying the entry, with the address redacted
        FunctionEntryDetour detour{};
        const bool jumped = DecodeFunctionEntryDetour(
            static_cast<const std::uint8_t*>(check.target), &detour);
        char entryModule[64] = "n/a";
        HookModuleNameForAddress(jumped ? detour.destination : check.target,
                                 entryModule, sizeof(entryModule));
        LogWarn("swap_chain_hook_entry_foreign=1; slot=%s; entry_module=%s; "
                "entry_jumped=%d; action=diagnose_only; target_location_redacted=1",
                check.slot, entryModule, jumped ? 1 : 0);
    }
}

// 后台校验单条交换链：槽位目标变化时给新目标增量补装内联钩子（不移除任何第三方钩子）；槽位未变但 Present 入口计数不增长时只做入口诊断
// Background verification of one swap chain: additively reinstalls inline hooks on new slot targets (never removing third-party hooks); runs entry diagnostics only when slots are unchanged but the Present entry counter stalls
bool VerifyWatchedSwapChainHook(const HookSnapshot& sample, bool presentProgressing) {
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
            if (!presentProgressing) DiagnoseSwapChainHookEntry(slots);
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
        char presentModule[64] = "n/a";
        char present1Module[64] = "n/a";
        HookModuleNameForAddress(slots.present, presentModule, sizeof(presentModule));
        HookModuleNameForAddress(slots.present1, present1Module, sizeof(present1Module));
        LogInfo("swap_chain_hook_rebind=1; drawable=%d; present_module=%s; "
                "present1_module=%s; target_location_redacted=1",
                rebound ? 1 : 0, presentModule, present1Module);
    }
    return rebound;
}

// 输出单条交换链的钩子完整性快照：虚表是否换过、槽位目标模块、我们的钩子是否仍挂在目标上、函数入口是否仍跳到我们的跳板，以及冲突者模块名；函数地址打码，只记模块名
// Log a hook-integrity snapshot for one swap chain: whether the vtable was swapped, slot target modules, whether our hooks still sit on the targets, whether entries still jump to our detours, and the conflicter module name; function addresses are redacted, only module names are recorded
void LogSwapChainIntegritySnapshotLine(const HookSnapshot& sample) {
    const auto& [swapChain, identity, table, slots, revision] = sample;
    std::unique_lock lock(g_gameSwapChainHookMutex, std::try_to_lock);
    if (!lock.owns_lock() || revision != g_captureRevision.load(std::memory_order_acquire)) return;
    const auto* known = g_chainHooks.Find(swapChain, table);
    const bool tableIsNew = known == nullptr;
    const bool slotsChanged = known && !(known->slots == slots);
    struct SlotInfo {
        bool hooked = false;
        bool entryOurs = false;
        bool entryJumped = false;
        const char* targetModule = "n/a";
        const char* entryOwnerModule = "none";
        const char* conflicterModule = "-";
    };
    // 汇总一个槽位：目标模块、是否被本池持有、入口跳转归属与冲突者（入口被他人占据且不是我们时即为冲突者）
    // Summarize one slot: target module, whether this pool holds it, entry-jump ownership, and the conflicter (the module occupying the entry when it is not us)
    const auto describe = [](const void* target, bool hookedByPool,
                             bool (*ownsEntry)(const void*), char* targetModule,
                             std::size_t targetModuleSize, char* entryOwnerModule,
                             std::size_t entryOwnerModuleSize) {
        SlotInfo info;
        info.hooked = hookedByPool;
        if (!target) return info;
        HookModuleNameForAddress(target, targetModule, targetModuleSize);
        info.targetModule = targetModule;
        FunctionEntryDetour detour{};
        if (DecodeFunctionEntryDetour(
                static_cast<const std::uint8_t*>(target), &detour)) {
            info.entryJumped = true;
            HookModuleNameForAddress(detour.destination, entryOwnerModule,
                                     entryOwnerModuleSize);
            info.entryOwnerModule = entryOwnerModule;
            if (hookedByPool) info.entryOurs = ownsEntry(target);
            // 入口跳转到他人模块且不是我们的跳板：该模块就是冲突者
            // Entry jumps to another module and not to our detour: that module is the conflicter
            if (!info.entryOurs) info.conflicterModule = entryOwnerModule;
        }
        return info;
    };
    char presentTargetModule[64] = "n/a";
    char present1TargetModule[64] = "n/a";
    char presentEntryOwner[64] = "none";
    char present1EntryOwner[64] = "none";
    const SlotInfo present = describe(slots.present,
                                      AnyPresentPoolHooksTarget(slots.present),
                                      &AnyPresentPoolOwnsEntryJump,
                                      presentTargetModule, sizeof(presentTargetModule),
                                      presentEntryOwner, sizeof(presentEntryOwner));
    const SlotInfo present1 = describe(slots.present1,
                                       AnyPresentPoolHooksTarget(slots.present1),
                                       &AnyPresentPoolOwnsEntryJump,
                                       present1TargetModule, sizeof(present1TargetModule),
                                       present1EntryOwner, sizeof(present1EntryOwner));
    LogInfo("swap_chain_integrity=1; chain=0x%llx; table_is_new=%d; slots_changed=%d; "
            "present_target_module=%s; present_hooked=%d; present_entry_ours=%d; "
            "present_entry_owner=%s; present_conflicter=%s; "
            "present1_target_module=%s; present1_hooked=%d; present1_entry_ours=%d; "
            "present1_entry_owner=%s; present1_conflicter=%s; "
            "present_entries=%llu; target_location_redacted=1",
            static_cast<unsigned long long>(identity), tableIsNew ? 1 : 0,
            slotsChanged ? 1 : 0, present.targetModule, present.hooked ? 1 : 0,
            present.entryOurs ? 1 : 0, present.entryOwnerModule,
            present.conflicterModule, present1.targetModule, present1.hooked ? 1 : 0,
            present1.entryOurs ? 1 : 0, present1.entryOwnerModule,
            present1.conflicterModule,
            static_cast<unsigned long long>(
                g_presentEntryCount.load(std::memory_order_relaxed)));
}

//输出全部观察链的完整性快照（供停滞诊断与 prepare_callback_absent 告警使用）
// Log integrity snapshots for all watched chains (used by stall diagnostics and the prepare_callback_absent warning)
void LogWatchedSwapChainIntegritySnapshot() {
    for (const auto& sample : SnapshotSwapChainHooks()) {
        if (sample.key) LogSwapChainIntegritySnapshotLine(sample);
    }
}

// ===== SwapChain 捕获（严格按 CrimsonRoute 校验 D3D12 DIRECT 队列，防辅助 D3D11 链抢占） =====
// ===== Swap-chain capture (strictly requires a D3D12 DIRECT queue per CrimsonRoute so a helper D3D11 chain cannot hijack) =====
// factory 创建交换链后捕获：设备须能 QI 出与交换链匹配的 D3D12 DIRECT 队列，然后安装 vtable 钩子并写入捕获表
// After the factory creates a swap chain, capture it: the device must QI to a D3D12 DIRECT queue matching the swap chain, then install vtable hooks and register the capture table
bool CapturePresentSwapChain(IUnknown* device, IDXGISwapChain* swapChain,
                             HWND outputWindow,
                             IDXGISwapChain* nestedInternalSwapChain = nullptr,
                             std::uintptr_t nestedInternalIdentity = 0,
                             ID3D12CommandQueue* nestedInternalQueue = nullptr) {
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

    IDXGISwapChain* nativeSwapChain =
        TryUnwrapStreamlineNativeInterface(swapChain);
    IDXGISwapChain* const hookSwapChain =
        swapChain;
    if (!QueueMatchesSwapChainDevice(hookSwapChain, queue)) {
        LogWarn("present_capture_device_mismatch=1; "
                "factory_swap_chain_hooked=0; queue_captured=0");
        queue->Release();
        SafeRelease(&nativeSwapChain);
        return false;
    }

    const std::uintptr_t appSwapChainIdentity =
        CanonicalComIdentityToken(swapChain);
    std::uintptr_t nativeSwapChainIdentity =
        CanonicalComIdentityToken(nativeSwapChain);
    IDXGISwapChain* effectiveNativeSwapChain = nativeSwapChain;
    ID3D12CommandQueue* effectiveNativeQueue = nullptr;
    if (nestedInternalSwapChain && nestedInternalIdentity != 0 &&
        nestedInternalIdentity != appSwapChainIdentity) {
        effectiveNativeSwapChain = nestedInternalSwapChain;
        nativeSwapChainIdentity = nestedInternalIdentity;
        if (nestedInternalQueue &&
            QueueMatchesSwapChainDevice(nestedInternalSwapChain, nestedInternalQueue)) {
            effectiveNativeQueue = nestedInternalQueue;
            effectiveNativeQueue->AddRef();
        }
    } else if (nativeSwapChain && nativeSwapChainIdentity != 0 &&
               nativeSwapChainIdentity != appSwapChainIdentity) {
        (void)InstallRealSwapChainHooks(nativeSwapChain, true);
        // 仅解包无法确认内部队列。保持应用链提交，直到内部队列来源明确。
        // Unwrapping alone cannot establish ownership. Keep drawing at the application
        // boundary instead of lending its queue to a distinct inner chain.
        LogInfo("present_inner_queue=unverified; fallback=application");
    }
    const bool hooksAvailable = InstallRealSwapChainHooks(hookSwapChain, true);
    const std::uintptr_t hookSwapChainIdentity =
        CanonicalComIdentityToken(hookSwapChain);
    if (!hooksAvailable) {
        queue->Release();
        SafeRelease(&effectiveNativeQueue);
        SafeRelease(&nativeSwapChain);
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
        SafeRelease(&effectiveNativeQueue);
        SafeRelease(&nativeSwapChain);
        LogInfo("present_capture_skipped=1; reason=no_output_window; hooks_installed=1");
        return false;
    }
    SwapChainWatch appWatch, nativeWatch;
    appWatch.AttachViews(hookSwapChain);
    if (effectiveNativeSwapChain && nativeSwapChainIdentity != appSwapChainIdentity)
        nativeWatch.AttachViews(effectiveNativeSwapChain);
    RetiredCaptures retired;
    HWND relatchedFrom = nullptr;
    bool relatched = false;
    {
        std::lock_guard<std::mutex> lock(g_capturedD3D12QueueMutex);
        CapturedD3D12Queue* destination = ClaimCapturedD3D12QueueSlotLocked(
            appSwapChainIdentity, nativeSwapChainIdentity,
            hookSwapChainIdentity, captureWindow, retired);
        retired.Take(*destination);
        destination->appSwapChain = swapChain;
        destination->appWatch = std::move(appWatch);
        destination->nativeWatch = std::move(nativeWatch);
        destination->hookSwapChain = hookSwapChain;
        destination->appSwapChainIdentity = appSwapChainIdentity;
        destination->nativeSwapChainIdentity = nativeSwapChainIdentity;
        destination->hookSwapChainIdentity = hookSwapChainIdentity;
        destination->outputWindow = captureWindow;
        destination->commandQueue = queue;
        destination->nativeCommandQueue = effectiveNativeQueue;
        g_postFgOverlayReady.store(false, std::memory_order_release);
        // 首次锁定，或旧窗口已销毁/隐藏时改锁到新捕获的游戏窗口
        // Latch the first time, or re-latch to the newly captured game window when the old one was destroyed or hidden
        relatchedFrom = g_overlayGameWindow.load(std::memory_order_acquire);
        relatched =
            ShouldReplaceOverlayGameWindow(relatchedFrom, captureWindow, true) &&
            g_overlayGameWindow.compare_exchange_strong(
                relatchedFrom, captureWindow, std::memory_order_acq_rel);
    }
    SafeRelease(&nativeSwapChain);
    if (relatched && relatchedFrom) {
        LogInfo("overlay_game_window_relatched=1; old=%p; new=%p; "
                "source=capture",
                static_cast<void*>(relatchedFrom),
                static_cast<void*>(captureWindow));
    }

    if (!g_firstCaptureLogged.exchange(true, std::memory_order_acq_rel)) {
        LogInfo("present_boundary=factory_return_vtable_chain; "
                "native_swap_chain_available=%d; "
                "native_swap_chain_distinct=%d; hook_target=%s; "
                "queue_target=%s; hooks_installed=1",
                nativeSwapChainIdentity != 0 ? 1 : 0,
                nativeSwapChainIdentity != 0 &&
                        nativeSwapChainIdentity != appSwapChainIdentity
                    ? 1
                    : 0,
                hookSwapChain == swapChain ? "application" : "native",
                nativeQueueSelected ? "native" : "application");
    }
    return true;
}

// ===== Factory CreateSwapChain* 钩子 =====
// ===== Factory CreateSwapChain* hooks =====
// 跟踪同一线程内的 CreateSwapChain 嵌套深度：外层返回给游戏的交换链正常捕获，内层由帧生成代理创建的底层真交换链记录身份与队列并挂接虚表，以便在真实呈现边界上后置合成共享叠加层
// Track per-thread CreateSwapChain nesting depth: capture the outer swap chain returned to the game, while recording the inner real swap chain's identity and queue and hooking its vtable for post-FG compositing
struct ScopedCreateSwapChainDepth {
    bool isOuter = false;
    ScopedCreateSwapChainDepth() noexcept {
        isOuter = (g_createSwapChainDepth == 0);
        ++g_createSwapChainDepth;
        if (isOuter) {
            g_nestedInternalSwapChainIdentity = 0;
            g_nestedInternalSwapChain = nullptr;
            SafeRelease(&g_nestedInternalQueue);
        }
    }
    ~ScopedCreateSwapChainDepth() {
        --g_createSwapChainDepth;
        if (isOuter) {
            g_nestedInternalSwapChainIdentity = 0;
            g_nestedInternalSwapChain = nullptr;
            SafeRelease(&g_nestedInternalQueue);
        }
    }
};

void HandleCreatedSwapChain(const ScopedCreateSwapChainDepth& depth,
                            IUnknown* device, IDXGISwapChain* swapChain,
                            HWND outputWindow) {
    if (!swapChain) return;
    if (!depth.isOuter) {
        const auto innerIdentity = CanonicalComIdentityToken(swapChain);
        if (innerIdentity != 0) {
            g_nestedInternalSwapChainIdentity = innerIdentity;
            g_nestedInternalSwapChain = swapChain;
            SafeRelease(&g_nestedInternalQueue);
            ID3D12CommandQueue* innerQueue = nullptr;
            if (device && SUCCEEDED(device->QueryInterface(
                    __uuidof(ID3D12CommandQueue),
                    reinterpret_cast<void**>(&innerQueue))) && innerQueue) {
                if (ID3D12CommandQueue* unwrapped = TryUnwrapStreamlineNativeInterface(innerQueue)) {
                    innerQueue->Release();
                    innerQueue = unwrapped;
                }
                if (innerQueue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT &&
                    QueueMatchesSwapChainDevice(swapChain, innerQueue)) {
                    g_nestedInternalQueue = innerQueue;
                } else {
                    innerQueue->Release();
                }
            }
            (void)InstallRealSwapChainHooks(swapChain, true);
        }
        return;
    }
    CapturePresentSwapChain(device, swapChain, outputWindow,
                            g_nestedInternalSwapChain,
                            g_nestedInternalSwapChainIdentity,
                            g_nestedInternalQueue);
}

// IDXGIFactory::CreateSwapChain 钩子：原始调用成功后捕获交换链
// IDXGIFactory::CreateSwapChain hook: capture the swap chain after the original call succeeds
HRESULT STDMETHODCALLTYPE CreateSwapChainHook(CreateSwapChainFn original,
    IDXGIFactory* factory, IUnknown* device, DXGI_SWAP_CHAIN_DESC* description,
    IDXGISwapChain** swapChain) {
    ScopedRuntimeHookCall hookCall;
    ScopedCreateSwapChainDepth depth;
    const auto ticket = original && description && swapChain && IsRuntimeHooksActive()
        ? BeginWindowReplacement(description->OutputWindow) : 0;
    const HRESULT result = original
        ? original(factory, device, description, swapChain)
        : E_FAIL;
    FinishWindowReplacement(ticket, SUCCEEDED(result) && swapChain && *swapChain);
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
    const auto ticket = original && description && swapChain && IsRuntimeHooksActive()
        ? BeginWindowReplacement(window) : 0;
    const HRESULT result = original
        ? original(factory, device, window, description,
                                           fullscreen, output, swapChain)
        : E_FAIL;
    FinishWindowReplacement(ticket, SUCCEEDED(result) && swapChain && *swapChain);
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

// 安装已加载的 dxgi.dll（及 sl.interposer.dll）的 CreateDXGIFactory* 导出钩子；不在启动期主动调用 CreateDXGIFactory1 或 Streamline 导出，避免抢在 OptiScaler 与 Streamline 初始化前改写工厂虚表
// Install CreateDXGIFactory* export hooks on loaded dxgi.dll (and sl.interposer.dll); do not probe CreateDXGIFactory1 or Streamline exports at startup so we never patch factory vtables ahead of OptiScaler or Streamline
bool InstallDxgiFactoryExportHooks(bool allowDelayedNativeProbe = false) {
    std::lock_guard bootstrapLock(g_bootstrapMutex);
    if (!IsRuntimeHooksActive()) return false;
    if (!g_dxgiRetained) {
        g_dxgiRetained = dxgi::RetainDxgi(true);
        const bool application = g_dxgiRetained != nullptr;
        if (!application) g_dxgiRetained = dxgi::RetainDxgi(false);
        if (g_dxgiRetained) {
            const FARPROC entry = GetProcAddress(g_dxgiRetained, "CreateDXGIFactory1");
            FunctionEntryDetour detour{};
            g_nativeProbeAllowed = !application && entry &&
                !DecodeFunctionEntryDetour(reinterpret_cast<const std::uint8_t*>(entry), &detour);
            LogInfo("dxgi_source=%s; delayed_native_probe=%d",
                    application ? "application" : "system", g_nativeProbeAllowed ? 1 : 0);
        }
    }
    const HMODULE dxgi = g_dxgiRetained;

    const FARPROC create0 = dxgi ? GetProcAddress(dxgi, "CreateDXGIFactory") : nullptr;
    const FARPROC create1 = dxgi ? GetProcAddress(dxgi, "CreateDXGIFactory1") : nullptr;
    const FARPROC create2 = dxgi ? GetProcAddress(dxgi, "CreateDXGIFactory2") : nullptr;

// 导出函数安装：已安装则跳过，否则经 MinHook 安装并保存原函数指针
// Export install: skip if already installed, otherwise install via MinHook and save the original pointer
    const auto install = [](FunctionHook* hook, FARPROC target,
                            void* replacement, PVOID* original) {
        if (!target) return false;
        const auto state = GetFunctionHookTargetState(hook, reinterpret_cast<void*>(target));
        if (state != FunctionHookTargetState::NotInstalled)
            return state == FunctionHookTargetState::Matching;
        return InstallFunctionHooks(
            {{hook, reinterpret_cast<void*>(target), replacement, original}});
    };

    const bool create0Installed = install(
        &g_createDxgiFactoryExportHook, create0,
        FunctionToPointer(&CreateDxgiFactoryExportHook<g_originalCreateDxgiFactory>),
        reinterpret_cast<PVOID*>(&g_originalCreateDxgiFactory));
    const bool create1Installed = install(
        &g_createDxgiFactory1ExportHook, create1,
        FunctionToPointer(&CreateDxgiFactoryExportHook<g_originalCreateDxgiFactory1>),
        reinterpret_cast<PVOID*>(&g_originalCreateDxgiFactory1));
    const bool create2Installed = install(
        &g_createDxgiFactory2ExportHook, create2,
        FunctionToPointer(&CreateDxgiFactory2ExportHook<g_originalCreateDxgiFactory2>),
        reinterpret_cast<PVOID*>(&g_originalCreateDxgiFactory2));

// dxgi.dll 导出掩码：bit0=CreateDXGIFactory, bit1=CreateDXGIFactory1, bit2=CreateDXGIFactory2
// dxgi.dll export mask: bit0=CreateDXGIFactory, bit1=CreateDXGIFactory1, bit2=CreateDXGIFactory2
    std::uint32_t exportMask = 0;
    if (create0Installed) exportMask |= 0x01u;
    if (create1Installed) exportMask |= 0x02u;
    if (create2Installed) exportMask |= 0x04u;
    g_dxgiExportHookStatusMask.store(exportMask, std::memory_order_release);

// sl.interposer.dll 导出掩码，位定义同上
// sl.interposer.dll export mask, same bit layout as above
    std::uint32_t streamlineExportMask = 0;
    const HMODULE streamline = GetModuleHandleW(L"sl.interposer.dll");
    if (g_streamlineExportHookAttemptModule.exchange(
            streamline, std::memory_order_acq_rel) != streamline) {
        g_streamlineUnavailableLoggedMask.store(0,
                                                std::memory_order_release);
    }
    if (streamline) {
        if (!g_streamlineRetained && !GetModuleHandleExW(0, L"sl.interposer.dll", &g_streamlineRetained)) return false;
        const FARPROC sl0 = GetProcAddress(streamline, "CreateDXGIFactory");
        const FARPROC sl1 = GetProcAddress(streamline, "CreateDXGIFactory1");
        const FARPROC sl2 = GetProcAddress(streamline, "CreateDXGIFactory2");
        if (install(
                &g_createStreamlineDxgiFactoryExportHook, sl0,
                FunctionToPointer(&CreateDxgiFactoryExportHook<g_originalCreateStreamlineDxgiFactory>),
                reinterpret_cast<PVOID*>(
                    &g_originalCreateStreamlineDxgiFactory))) {
            streamlineExportMask |= 0x01u;
        }
        if (install(
                &g_createStreamlineDxgiFactory1ExportHook, sl1,
                FunctionToPointer(&CreateDxgiFactoryExportHook<g_originalCreateStreamlineDxgiFactory1>),
                reinterpret_cast<PVOID*>(
                    &g_originalCreateStreamlineDxgiFactory1))) {
            streamlineExportMask |= 0x02u;
        }
        if (install(
                &g_createStreamlineDxgiFactory2ExportHook, sl2,
                FunctionToPointer(&CreateDxgiFactory2ExportHook<g_originalCreateStreamlineDxgiFactory2>),
                reinterpret_cast<PVOID*>(
                    &g_originalCreateStreamlineDxgiFactory2))) {
            streamlineExportMask |= 0x04u;
        }
    }
    g_streamlineDxgiExportHookStatusMask.store(streamlineExportMask,
                                               std::memory_order_release);
    const std::uint32_t unavailableMask =
        (streamline && !GetProcAddress(streamline, "CreateDXGIFactory")
             ? 0x01u
             : 0u) |
        (streamline && !GetProcAddress(streamline, "CreateDXGIFactory1")
             ? 0x02u
             : 0u) |
        (streamline && !GetProcAddress(streamline, "CreateDXGIFactory2")
             ? 0x04u
             : 0u);
    const std::uint32_t loggedMask =
        g_streamlineUnavailableLoggedMask.load(std::memory_order_acquire);
    if (streamline && unavailableMask != 0 &&
        (loggedMask & unavailableMask) != unavailableMask &&
        g_streamlineUnavailableLoggedMask.fetch_or(
            unavailableMask, std::memory_order_acq_rel) == loggedMask) {
        LogWarn("streamline_export_hooks_unavailable=1; "
                "missing_mask=0x%x; retry_same_module=1",
                unavailableMask);
    }

    // 仅在延迟回退阶段且工厂方法仍未被游戏调用捕获时，直接经保存的原函数探测原生 DXGI 工厂（绝不重入外部代理或提前调用 Streamline）
    // Only during the delayed fallback when the game has not yet triggered our export hooks, probe via the saved original DXGI function (never re-entering proxy hooks or calling Streamline early)
    if (allowDelayedNativeProbe && g_nativeProbeAllowed && create1Installed &&
        g_dxgiFactoryMethodHookStatusMask.load(std::memory_order_acquire) == 0 &&
        g_dxgiSwapChainHookStatusMask.load(std::memory_order_acquire) == 0 &&
        g_originalCreateDxgiFactory1) {
        IDXGIFactory2* probeFactory = nullptr;
        const HRESULT probeResult = g_originalCreateDxgiFactory1(
            __uuidof(IDXGIFactory2), reinterpret_cast<void**>(&probeFactory));
        g_dxgiFactoryProbeResult.store(probeResult, std::memory_order_release);
        if (SUCCEEDED(probeResult) && probeFactory) {
            InstallReturnedFactoryHooks(probeFactory);
            probeFactory->Release();
        }
    }

    if (dxgi || streamline) LogInfo("DXGI Present bootstrap hooks installed (dxgi_mask=0x%x, "
            "streamline_mask=0x%x, factory_method_mask=0x%x)",
            exportMask, streamlineExportMask,
            g_dxgiFactoryMethodHookStatusMask.load(std::memory_order_acquire));

    // dxgi.dll 尚未加载时也允许后台线程等待加载器通知后再安装导出钩子
    // Allow startup to succeed even before dxgi.dll loads so the worker installs export hooks upon loader notification
    return dxgi == nullptr || exportMask != 0 || streamlineExportMask != 0 ||
        g_dxgiFactoryMethodHookStatusMask.load(std::memory_order_acquire) != 0;
}

} // namespace

// 重建后后端仍可能缓存旧地址。只向回调传递捕获表中仍有效的接口。
// The backend can outlive its old swap chain. Only forward a live view to a resize callback.
Microsoft::WRL::ComPtr<IDXGISwapChain> HoldCapturedChain(IDXGISwapChain* key) {
    std::unique_lock lock(g_capturedD3D12QueueMutex, std::try_to_lock);
    if (!lock || !key) return {};
    for (const auto& capture : g_capturedD3D12Queues) {
        if (capture.appWatch.chain.Get() == key) return capture.appWatch.chain;
        if (capture.nativeWatch.chain.Get() == key) return capture.nativeWatch.chain;
    }
    return {};
}

bool PresentTarget::Current(const char* stage) const {
    if (!queue || !chain3) return false;
    const UINT current = chain3->GetCurrentBackBufferIndex();
    const auto live = g_captureRevision.load(std::memory_order_acquire);
    if (index == current && revision == live && !g_resizeInProgress.load(std::memory_order_acquire))
        return true;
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

namespace {

// 启动失败回滚：逆序禁用并移除已安装的导出/工厂方法/交换链钩子、注销模块通知、释放保留模块并清空回调，恢复到未启动状态。
// Roll back a failed engine start: disable and remove installed export/factory-method/swap-chain hooks in reverse order,
// unregister module notifications, free retained modules and clear callbacks, restoring the not-started state.
// 跳板保留至进程退出（见 RemoveFunctionHooks），因此即使在途回调未完全排空也可以安全移除钩子记录。
// Trampolines are retained until process exit (see RemoveFunctionHooks), so the hook records can be removed safely even when
// in-flight callbacks have not fully drained.
void RollbackFailedEngineStart() {
    SetRuntimeHooksTeardownState(kRuntimeHooksTeardownStarted);
    std::vector<FunctionHook*> hooks = {
        &g_createStreamlineDxgiFactory2ExportHook,
        &g_createStreamlineDxgiFactory1ExportHook,
        &g_createStreamlineDxgiFactoryExportHook,
        &g_createDxgiFactory2ExportHook,
        &g_createDxgiFactory1ExportHook,
        &g_createDxgiFactoryExportHook,
    };
    Resize1Hooks::AppendHooks(hooks);
    ResizeHooks::AppendHooks(hooks);
    ColorHooks::AppendHooks(hooks);
    Present1Hooks::AppendHooks(hooks);
    PresentHooks::AppendHooks(hooks);
    CompositionFactoryHooks::AppendHooks(hooks);
    CoreFactoryHooks::AppendHooks(hooks);
    HwndFactoryHooks::AppendHooks(hooks);
    FactoryHooks::AppendHooks(hooks);
    if (!DisableFunctionHooks(hooks)) {
        LogError("engine_start_rollback_disable_failed=1");
    }
    (void)WaitForRuntimeHookCallsToDrain(1000);
    if (!RemoveFunctionHooks(hooks)) {
        LogError("engine_start_rollback_remove_failed=1");
    }
    StopModuleNotifications();
    if (g_streamlineRetained) { FreeLibrary(g_streamlineRetained); g_streamlineRetained = nullptr; }
    if (g_dxgiRetained) { FreeLibrary(g_dxgiRetained); g_dxgiRetained = nullptr; }
    g_nativeProbeAllowed = false;
    g_dxgiExportHookStatusMask.store(0, std::memory_order_release);
    g_streamlineDxgiExportHookStatusMask.store(0, std::memory_order_release);
    g_dxgiFactoryMethodHookStatusMask.store(0, std::memory_order_release);
    g_dxgiSwapChainHookStatusMask.store(0, std::memory_order_release);
    g_streamlineExportHookAttemptModule.store(nullptr, std::memory_order_release);
    g_streamlineUnavailableLoggedMask.store(0, std::memory_order_release);
    g_selfModule = nullptr;
    g_prepareCb = nullptr;
    g_renderCb = nullptr;
    g_hasPreFgLayersCb = nullptr;
    g_closeCb = nullptr;
    SetRuntimeHooksTeardownState(kRuntimeHooksActive);
}

} // namespace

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
                                  PresentRenderCallback renderCb,
                                  PresentRequestCloseCallback closeCb, bool allowWindowDiscovery,
                                  bool isolateComposition,
                                  PresentPreFgHasLayersCallback hasPreFgLayersCb) {
    g_selfModule = selfModule;
    g_prepareCb = std::move(prepareCb);
    g_renderCb = std::move(renderCb);
    g_hasPreFgLayersCb = std::move(hasPreFgLayersCb);
    g_closeCb = std::move(closeCb);
    g_preFgActiveLogged.store(false, std::memory_order_release);
    g_preFgFallbackLoggedMask.store(0, std::memory_order_release);
    g_firstCaptureLogged.store(false, std::memory_order_release);
    g_presentRendererResizeState.store(PresentRendererResizeState::Idle,
                                       std::memory_order_release);
    g_rendererRetryAfterTick.store(0, std::memory_order_release);
    g_dxgiFactoryMethodHookStatusMask.store(0, std::memory_order_release);
    g_dxgiSwapChainHookStatusMask.store(0, std::memory_order_release);
    g_streamlineFactoryRetryAfterTick.store(0, std::memory_order_release);
    g_streamlineUnavailableLoggedMask.store(0, std::memory_order_release);
    g_postFgNativePresentTick.store(0, std::memory_order_release);
    g_postFgNativeSwapChainIdentity.store(0, std::memory_order_release);
    g_postFgOverlayReady.store(false, std::memory_order_release);
    g_postFgLogged.store(false, std::memory_order_release);
    g_swapChainIntegrityPollTick.store(0, std::memory_order_release);
    g_lastIntegrityPresentEntries.store(0, std::memory_order_release);
    g_swapChainRebindLogTick.store(0, std::memory_order_release);
    g_swapChainEntryLogTick.store(0, std::memory_order_release);
    g_swapChainSnapshotLogTick.store(0, std::memory_order_release);
    g_engineStartTick.store(GetTickCount64(), std::memory_order_release);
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
        g_hasPreFgLayersCb = nullptr;
        g_closeCb = nullptr;
        return false;
    }

    const bool isolated = allowWindowDiscovery && isolateComposition;
    g_isolatedComposition.store(isolated, std::memory_order_release);
    if (isolated) {
        LogInfo("direct_composition_isolated=1; dxgi_hooks=off; window_source=EnumWindows");
        return true;
    }
    if (!allowWindowDiscovery) LogInfo("present_target_validation=1");
    StartModuleNotifications();
    // 启动实现为事务：导出钩子安装失败且不允许窗口发现时，逆序回滚已安装的钩子、模块通知与保留模块
    // Start is transactional: when export-hook installation fails and window discovery is not allowed, roll back the installed
    // hooks, module notifications and retained modules in reverse order
    if (!InstallDxgiFactoryExportHooks() && !allowWindowDiscovery) {
        RollbackFailedEngineStart();
        return false;
    }
    return true;
}

// 轮询晚加载的 Streamline：导出或 factory 方法尚缺时，在同一模块句柄上按冷却时间补装
// Poll for late-loaded Streamline: retry missing exports or factory methods on the same module handle after a cooldown
HANDLE DxgiPresentHookEngine::ModuleNotificationEvent() const noexcept { return g_moduleWake; }

void DxgiPresentHookEngine::PollLateLoadedStreamline() {
    if (g_isolatedComposition.load(std::memory_order_acquire)) return;
    if (!IsRuntimeHooksActive()) return;
    const HMODULE streamline = GetModuleHandleW(L"sl.interposer.dll");
    const std::uint32_t dxgiExports = g_dxgiExportHookStatusMask.load(
        std::memory_order_acquire);
    if (streamline && streamline != g_streamlineExportHookAttemptModule.load(
                                        std::memory_order_acquire)) {
        (void)InstallDxgiFactoryExportHooks(false);
        return;
    }
    const ULONGLONG now = GetTickCount64();
    if (now < g_streamlineFactoryRetryAfterTick.load(
                  std::memory_order_acquire)) return;
    g_streamlineFactoryRetryAfterTick.store(now + 2000,
                                            std::memory_order_release);
    const std::uint32_t exports = g_streamlineDxgiExportHookStatusMask.load(
        std::memory_order_acquire);
    const std::uint32_t factory = g_dxgiFactoryMethodHookStatusMask.load(
        std::memory_order_acquire);
    const bool delayedProbeReady =
        now - g_engineStartTick.load(std::memory_order_acquire) >= 2000;
    if (dxgiExports == 0 || (streamline && exports == 0) ||
        (delayedProbeReady && factory == 0 &&
         g_dxgiSwapChainHookStatusMask.load(std::memory_order_acquire) == 0)) {
        (void)InstallDxgiFactoryExportHooks(delayedProbeReady);
    }
}

// 后台线程周期校验交换链钩子完整性：帧生成代理替换虚表或改写槽位后，给新目标增量补装内联钩子，恢复 Present 调用链
// Periodic background verification of swap-chain hook integrity: after a frame-generation proxy swaps vtables or rewires slots, additively reinstalls inline hooks on the new targets to restore the Present call chain
void DxgiPresentHookEngine::PollSwapChainHookIntegrity() {
    if (g_isolatedComposition.load(std::memory_order_acquire)) return;
    if (!IsRuntimeHooksActive()) return;
    const ULONGLONG now = GetTickCount64();
    if (now < g_swapChainIntegrityPollTick.load(std::memory_order_relaxed)) return;
    g_swapChainIntegrityPollTick.store(now + 1000, std::memory_order_relaxed);
    // resize 期间交换链可能重建，跳过本轮；有钩子回调在途时也不改写函数入口，避免与渲染线程撕裂
    // Skip rounds during resizes when chains may be rebuilt, and never patch function entries while hook callbacks are in flight, avoiding tears with the render thread
    if (g_resizeInProgress.load(std::memory_order_acquire) != 0) return;
    if (GetActiveRuntimeHookCallCount() != 0) return;
    const std::uint64_t entries = g_presentEntryCount.load(std::memory_order_relaxed);
    const bool presentProgressing =
        entries != g_lastIntegrityPresentEntries.load(std::memory_order_relaxed);
    g_lastIntegrityPresentEntries.store(entries, std::memory_order_relaxed);
    // Present 入口计数停滞且钩子自认已安装：限频输出完整性快照，把"钩子不在链上"的机制留进日志
    // Present entry counter stalled while hooks believe they are installed: emit a rate-limited integrity snapshot so the bypass mechanism is captured in the log
    if (!presentProgressing && IsSwapChainHooked() &&
        now >= g_swapChainSnapshotLogTick.load(std::memory_order_relaxed)) {
        g_swapChainSnapshotLogTick.store(now + 30000, std::memory_order_relaxed);
        LogWatchedSwapChainIntegritySnapshot();
    }
    for (const auto& sample : SnapshotSwapChainHooks()) {
        if (sample.key) VerifyWatchedSwapChainHook(sample, presentProgressing);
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
    return HasDrawableSwapChainHooks(
        g_dxgiSwapChainHookStatusMask.load(std::memory_order_acquire));
}

// 预热共享 GPU 绘制资源与合成着色器，避免首次打开菜单时卡顿。
// Prewarm shared GPU drawing resources and composite shaders to avoid first-open hitches.
void DxgiPresentHookEngine::Prewarm() noexcept {
    g_backend.PrewarmSharedResources();
    g_preFgBackend.PrewarmSharedResources();
}

// dxgi.dll 导出钩子状态掩码
// dxgi.dll export hook status mask
std::uint32_t DxgiPresentHookEngine::GetDxgiExportHookMask() const noexcept {
    return g_dxgiExportHookStatusMask.load(std::memory_order_acquire);
}

// Streamline 导出钩子状态掩码
// Streamline export hook status mask
std::uint32_t DxgiPresentHookEngine::GetStreamlineExportHookMask()
    const noexcept {
    return g_streamlineDxgiExportHookStatusMask.load(std::memory_order_acquire);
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
    return g_backend.GetColorMode();
}

// 获取 HDR 参考白电平亮度（nits）
// Get HDR reference paper white luminance (in nits)
float DxgiPresentHookEngine::GetPaperWhiteNits() const noexcept {
    return g_backend.GetPaperWhiteNits();
}

// 获取当前绑定的 DXGI 色彩空间；呈现后端未绑定时返回 -1
// Get the currently bound DXGI color space; -1 while the present backend is unbound
int DxgiPresentHookEngine::GetBoundColorSpace() const noexcept {
    return g_backend.GetBoundColorSpace();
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
    return g_backend.GetGameFrameBrightness();
}

void DxgiPresentHookEngine::SetAutoOpacityGameFrameDemand(bool wanted) noexcept {
    g_backend.SetAutoOpacityGameFrameDemand(wanted);
}

// 读取 Present 入口累计调用次数：为 0 表示我们的钩子从未进入调用链，非 0 而准备回调未执行表示内部提前返回
// Read the cumulative Present entry count: zero means our hook never entered the chain, while a non-zero count
// with no prepare-callback run means the overlay path returned early inside
std::uint64_t DxgiPresentHookEngine::GetPresentEntryCount() const noexcept {
    return g_presentEntryCount.load(std::memory_order_relaxed);
}

// 读取呈现后端绑定状态：只读取发布会话的标量，不触碰正在重建的 GPU 资源
// Read the present-backend binding state: only published scalars, never GPU resources being rebuilt
DxgiPresentHookEngine::BackendSnapshot DxgiPresentHookEngine::GetBackendSnapshot() const noexcept {
    BackendSnapshot snapshot;
    snapshot.bound = g_backend.IsBound();
    snapshot.d3d12 = g_backend.IsD3D12();
    snapshot.width = g_backend.GetWidth();
    snapshot.height = g_backend.GetHeight();
    snapshot.color_mode = g_backend.GetColorMode();
    snapshot.paper_white_nits = g_backend.GetPaperWhiteNits();
    snapshot.gpu_submit_failed = g_backend.IsGpuSubmitFailed();
    return snapshot;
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
    g_streamlineFactoryRetryAfterTick.store(0, std::memory_order_release);
    g_presentRendererResizeState.store(PresentRendererResizeState::Idle,
                                       std::memory_order_release);
    SetRuntimeHooksTeardownState(kRuntimeHooksTeardownStarted);
    StopModuleNotifications();
    std::lock_guard bootstrapLock(g_bootstrapMutex);

    // 消费者 → 提供者逆序卸载（对齐 CrimsonRoute UninstallPresentHooks）
    // Uninstall hooks in reverse consumer-to-provider order (aligned with CrimsonRoute UninstallPresentHooks)
    std::vector<FunctionHook*> runtimeHooks = {
        &g_createStreamlineDxgiFactory2ExportHook,
        &g_createStreamlineDxgiFactory1ExportHook,
        &g_createStreamlineDxgiFactoryExportHook,
        &g_createDxgiFactory2ExportHook,
        &g_createDxgiFactory1ExportHook,
        &g_createDxgiFactoryExportHook,
    };
    Resize1Hooks::AppendHooks(runtimeHooks);
    ResizeHooks::AppendHooks(runtimeHooks);
    ColorHooks::AppendHooks(runtimeHooks);
    Present1Hooks::AppendHooks(runtimeHooks);
    PresentHooks::AppendHooks(runtimeHooks);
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
        while (!g_preFgBackend.TryReleaseGpuResourcesWithoutWait() ||
               !g_backend.TryReleaseGpuResourcesWithoutWait()) {
            if (GetTickCount64() - gpuStart >= 5000) return false;
            Sleep(1);
        }
        g_preFgBackend.ReleaseAll();
        g_preFgRetryAfterTick = 0;
        g_backend.ReleaseAll();
    }
    {
        RetiredCaptures retired;
        std::lock_guard<std::mutex> lock(g_capturedD3D12QueueMutex);
        for (CapturedD3D12Queue& captured : g_capturedD3D12Queues) {
            retired.Take(captured);
        }
    }

    g_postFgNativePresentTick.store(0, std::memory_order_release);
    g_postFgNativeSwapChainIdentity.store(0, std::memory_order_release);
    g_postFgOverlayReady.store(false, std::memory_order_release);
    g_postFgLogged.store(false, std::memory_order_release);

    g_dxgiExportHookStatusMask.store(0, std::memory_order_release);
    g_streamlineDxgiExportHookStatusMask.store(0, std::memory_order_release);
    g_streamlineExportHookAttemptModule.store(nullptr,
                                              std::memory_order_release);
    g_streamlineUnavailableLoggedMask.store(0, std::memory_order_release);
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
    g_hasPreFgLayersCb = nullptr;
    g_closeCb = nullptr;
    g_preFgActiveLogged.store(false, std::memory_order_release);
    g_preFgFallbackLoggedMask.store(0, std::memory_order_release);

    SetRuntimeHooksTeardownState(kRuntimeHooksTornDown);

    if (g_streamlineRetained) { FreeLibrary(g_streamlineRetained); g_streamlineRetained = nullptr; }
    if (g_dxgiRetained) { FreeLibrary(g_dxgiRetained); g_dxgiRetained = nullptr; }
    g_nativeProbeAllowed = false;
    return true;
}

#ifdef CMM_UNIT_TESTS
namespace testing {

bool CheckWindowReplacement(IDXGISwapChain* chain, IDXGISwapChain* inner, HWND window) {
    const auto id = CanonicalComIdentityToken(chain);
    ResetCapturedSwapChains();
    const auto native = CanonicalComIdentityToken(inner);
    RegisterCapturedSwapChain(id, window);
    {
        std::lock_guard lock(g_capturedD3D12QueueMutex);
        g_capturedD3D12Queues[0].nativeSwapChainIdentity = native;
    }
    RestoreWatch(chain, id, g_captureRevision.load());
    RestoreWatch(inner, native, g_captureRevision.load());
    const auto before = SnapshotSwapChainHooks();
    if (before[0].key != chain || !before[0].slots.present) return false;
    if (before[1].key != inner || !before[1].slots.present ||
        !HoldCapturedChain(chain) || !HoldCapturedChain(inner)) return false;
    const auto first = BeginWindowReplacement(window);
    if (HoldCapturedChain(chain) || HoldCapturedChain(inner)) return false;
    if (!first || BeginWindowReplacement(window) || SnapshotSwapChainHooks()[0].key) return false;
    FinishWindowReplacement(first, false);
    RestoreWatch(chain, id, g_captureRevision.load());
    RestoreWatch(inner, native, g_captureRevision.load());
    const auto restored = SnapshotSwapChainHooks();
    if (restored[0].key != chain || restored[1].key != inner) return false;
    const auto second = BeginWindowReplacement(window);
    FinishWindowReplacement(second, true);
    return second && first != second && !CountCapturedSwapChainsForWindow(window) &&
           before[0].revision != g_captureRevision.load();
}

bool CheckSwapChainHookCache() {
    SwapChainHookCache cache;
    auto* outer = reinterpret_cast<IDXGISwapChain*>(1);
    auto* inner = reinterpret_cast<IDXGISwapChain*>(2);
    const SwapChainHookSlots slotsA{reinterpret_cast<const void*>(0x1000),
                                    nullptr, nullptr, nullptr, nullptr};
    const SwapChainHookSlots slotsB{reinterpret_cast<const void*>(0x2000),
                                    nullptr, nullptr, nullptr, nullptr};
    cache.Record(outer, outer, true, 0, slotsA);
    cache.Record(inner, outer, true, 0, slotsA);
    for (int i = 0; i < 10000; ++i) {
        const auto* hit = cache.Find(i % 2 ? outer : inner, outer);
        if (!hit || !hit->drawable) return false;
    }
    if (cache.Find(inner, inner)) return false;
    // 槽位目标变化必须能被比较出来，驱动后台校验补装
    // Slot-target changes must be detectable by comparison to drive background reinstallation
    if (cache.Find(outer, outer)->slots == slotsB) return false;
    if (!(cache.Find(outer, outer)->slots == slotsA)) return false;
    cache.Record(inner, outer, false, 10, slotsB);
    const auto* retry = cache.Find(inner, outer);
    return retry && !retry->drawable && retry->retryAfter == 1010 &&
           retry->slots == slotsB && cache.Find(outer, outer)->drawable &&
           cache.Find(outer, outer)->slots == slotsA;
}

// 测试入口：转发到内部的交换链钩子组合判定
// Test entry: forwards to the internal swap-chain hook combination predicate
bool HasDrawableSwapChainHooks(std::uint32_t mask) {
    return cmm::hook::HasDrawableSwapChainHooks(mask);
}

// 测试入口：转发到内部的窗口锁定规则
// Test entry: forwards to the internal window latch rule
bool ShouldReplaceOverlayGameWindow(HWND latched, HWND candidate,
                                    bool candidateCaptured) {
    return cmm::hook::ShouldReplaceOverlayGameWindow(latched, candidate,
                                                     candidateCaptured);
}

// 测试入口：清空捕获表
// Test entry: clear the capture table
void ResetCapturedSwapChains() {
    RetiredCaptures retired;
    std::lock_guard<std::mutex> lock(g_capturedD3D12QueueMutex);
    for (CapturedD3D12Queue& captured : g_capturedD3D12Queues)
        retired.Take(captured);
    g_nextCapturedD3D12QueueSlot = 0;
}

// 测试入口：按真实捕获路径的选槽规则登记一条交换链；指针只作占位标记，从不解引用
// Test entry: register a swap chain through the real capture slot rule; the pointer is only an occupancy marker and is never dereferenced
void RegisterCapturedSwapChain(std::uintptr_t identity, HWND outputWindow) {
    RetiredCaptures retired;
    std::lock_guard<std::mutex> lock(g_capturedD3D12QueueMutex);
    CapturedD3D12Queue* destination =
        ClaimCapturedD3D12QueueSlotLocked(identity, 0, 0, outputWindow, retired);
    retired.Take(*destination);
    destination->appSwapChain = reinterpret_cast<IDXGISwapChain*>(identity);
    destination->appSwapChainIdentity = identity;
    destination->outputWindow = outputWindow;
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

PresentTarget TestPresentTarget(IDXGISwapChain* chain, ID3D12CommandQueue* queue) {
    PresentTarget target;
    target.chain = chain;
    target.queue = queue;
    target.revision = g_captureRevision.load(std::memory_order_acquire);
    if (queue && SUCCEEDED(chain->QueryInterface(IID_PPV_ARGS(&target.chain3))))
        target.index = target.chain3->GetCurrentBackBufferIndex();
    return target;
}

PresentTarget TestResizeTarget(IDXGISwapChain3* chain, UINT count, IUnknown* const* queues) {
    const auto identity = CanonicalComIdentityToken(chain);
    if (CapturedPresentQueueOverride(identity) == -1) RegisterCapturedSwapChain(identity, nullptr);
    CaptureResizePresentQueues(chain, count, queues);
    return SelectPresentTarget(chain, identity);
}

bool CheckNativeQueue(IDXGISwapChain3* chain, ID3D12CommandQueue* initial,
                      IUnknown* const* queues, ID3D12CommandQueue* expected) {
    const auto identity = CanonicalComIdentityToken(chain);
    ResetCapturedSwapChains();
    {
        std::lock_guard lock(g_capturedD3D12QueueMutex);
        auto& pair = g_capturedD3D12Queues[0];
        pair.appSwapChainIdentity = 1;
        pair.nativeSwapChainIdentity = identity;
        pair.nativeCommandQueue = initial;
        initial->AddRef();
    }
    CaptureResizePresentQueues(chain, 2, queues);
    StoreResizePresentQueues(1, false, 2);
    const bool matches = SelectPresentTarget(chain, identity).queue.Get() == expected;
    ResetResizePresentQueues(chain);
    const bool restored = SelectPresentTarget(chain, identity).queue.Get() == initial;
    ResetCapturedSwapChains();
    return matches && restored;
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
