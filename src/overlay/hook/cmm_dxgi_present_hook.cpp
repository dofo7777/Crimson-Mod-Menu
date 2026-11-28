// DXGI Present 钩子引擎实现：钩住 factory 导出与 swap chain vtable，捕获游戏交换链并在 Present 时渲染叠加层
// DXGI Present hook engine: hooks factory exports and swap-chain vtables, captures the game swap chain, and renders the overlay during Present
#include "cmm_dxgi_present_hook.h"
#include "cmm_function_hooks.h"
#include "../../core/cmm_log.h"

#include <MinHook.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>

namespace cmm::hook {
namespace {

// 安全释放 COM 指针并置空，防止重复释放
// Safely release a COM pointer and null it out to prevent double release
template <typename T>
void SafeRelease(T** pp) {
    if (pp && *pp) {
        (*pp)->Release();
        *pp = nullptr;
    }
}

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
constexpr std::size_t kMaxPresentQueues = 8;

// 单条交换链的捕获记录：app/native/hook 三个身份、输出窗口与 D3D12 命令队列（创建期队列或逐缓冲队列）
// Capture record for one swap chain: app/native/hook identities, output window, and the D3D12 command queue(s)
struct CapturedD3D12Queue {
    IDXGISwapChain* appSwapChain = nullptr;
    IDXGISwapChain* nativeSwapChain = nullptr;
    IDXGISwapChain* hookSwapChain = nullptr;
    std::uintptr_t appSwapChainIdentity = 0;
    std::uintptr_t nativeSwapChainIdentity = 0;
    std::uintptr_t hookSwapChainIdentity = 0;
    HWND outputWindow = nullptr;
    ID3D12CommandQueue* commandQueue = nullptr;
    bool presentQueueOverrideObserved = false;
    UINT presentQueueCount = 0;
    std::array<ID3D12CommandQueue*, kMaxPresentQueues> presentQueues{};
};

// 释放并清空逐缓冲 present 队列数组
// Release and clear the per-back-buffer present queue array
void ReleaseCapturedPresentQueues(CapturedD3D12Queue* captured) {
    if (!captured) return;
    for (auto*& queue : captured->presentQueues) SafeRelease(&queue);
    captured->presentQueueCount = 0;
}

// 用规范化 COM 身份令牌判断 incoming 是否匹配捕获记录中的任一交换链
// Check via the canonical COM identity token whether `incoming` matches any swap chain in the record
bool CapturedSwapChainMatches(const CapturedD3D12Queue& captured,
                              IUnknown* incoming) {
    if (!incoming) return false;
    const std::uintptr_t identity = CanonicalComIdentityToken(incoming);
    return identity != 0 &&
        (captured.appSwapChainIdentity == identity ||
         captured.nativeSwapChainIdentity == identity ||
         captured.hookSwapChainIdentity == identity);
}

// 保护捕获表的互斥锁、环形槽位数组与下一个写入槽位下标
// Mutex guarding the capture table, the ring-buffer slot array, and the next write slot index
std::mutex g_capturedD3D12QueueMutex;
std::array<CapturedD3D12Queue, kMaxCapturedQueues> g_capturedD3D12Queues{};
std::size_t g_nextCapturedD3D12QueueSlot = 0;

// 为交换链挑选 present 队列：观察到逐缓冲覆盖时按当前后缓冲索引取队列，否则回退到创建期队列；返回前 AddRef
// Pick the present queue: use the per-back-buffer queue at the current back-buffer index when observed, else fall back to the creation-time queue; AddRef before returning
ID3D12CommandQueue* AcquireCapturedQueueForSwapChain(
    const CapturedD3D12Queue& captured, IDXGISwapChain* swapChain) {
    if (!swapChain) return nullptr;
    ID3D12CommandQueue* queue = nullptr;
    if (captured.presentQueueOverrideObserved) {
        IDXGISwapChain3* swapChain3 = nullptr;
        if (FAILED(swapChain->QueryInterface(
                __uuidof(IDXGISwapChain3),
                reinterpret_cast<void**>(&swapChain3))) ||
            !swapChain3) {
            return nullptr;
        }
        const UINT index = swapChain3->GetCurrentBackBufferIndex();
        swapChain3->Release();
        if (index >= captured.presentQueueCount ||
            index >= captured.presentQueues.size()) {
            return nullptr;
        }
        queue = captured.presentQueues[index];
    } else {
        queue = captured.commandQueue;
    }
    if (!queue || !QueueMatchesSwapChainDevice(swapChain, queue))
        return nullptr;
    queue->AddRef();
    return queue;
}

// 先按交换链身份查找捕获的 present 队列；身份不可用时按输出窗口做“唯一命中”回退
// Find the captured present queue by swap-chain identity first; fall back to a unique output-window match when identity is unavailable
ID3D12CommandQueue* FindCapturedPresentQueue(IDXGISwapChain* swapChain) {
    if (!swapChain) return nullptr;
    const std::uintptr_t identity = CanonicalComIdentityToken(swapChain);
    if (identity == 0) return nullptr;
    std::unique_lock<std::mutex> lock(g_capturedD3D12QueueMutex,
                                      std::try_to_lock);
    if (!lock.owns_lock()) return nullptr;

// 第一遍：按身份令牌精确匹配
// Pass 1: exact match on the identity token
    for (const CapturedD3D12Queue& captured : g_capturedD3D12Queues) {
        if (captured.appSwapChainIdentity == identity ||
            captured.nativeSwapChainIdentity == identity ||
            captured.hookSwapChainIdentity == identity) {
            return AcquireCapturedQueueForSwapChain(captured, swapChain);
        }
    }
    const HWND window = GetSwapChainWindow(swapChain);
    ID3D12CommandQueue* uniqueFallback = nullptr;
// 第二遍：按窗口回退，要求唯一命中，多候选则放弃
// Pass 2: window-based fallback requiring a unique hit; ambiguous matches are rejected
    for (const CapturedD3D12Queue& captured : g_capturedD3D12Queues) {
        if (!window || captured.outputWindow != window) continue;
        ID3D12CommandQueue* candidate =
            AcquireCapturedQueueForSwapChain(captured, swapChain);
        if (!candidate) continue;
        if (uniqueFallback) {
            candidate->Release();
            uniqueFallback->Release();
            return nullptr;
        }
        uniqueFallback = candidate;
    }
    return uniqueFallback;
}

// 释放一条捕获记录持有的队列引用并清空该槽位
// Release the queue references held by one capture record and clear the slot
void ClearCapturedD3D12Queue(CapturedD3D12Queue* captured) {
    if (!captured) return;
    SafeRelease(&captured->commandQueue);
    ReleaseCapturedPresentQueues(captured);
    *captured = {};
}

// 为新捕获的交换链选槽位（调用方持锁）：同一 HWND 同时只能有一条 flip 交换链，因此同窗口的旧记录与窗口已销毁的记录一律淘汰并释放队列引用
// Pick the slot for a newly captured swap chain (caller holds the lock): an HWND carries only one flip swap chain at a time, so older records for the same window and records whose window is gone are evicted and their queue references released
CapturedD3D12Queue* ClaimCapturedD3D12QueueSlotLocked(
    std::uintptr_t appSwapChainIdentity, std::uintptr_t nativeSwapChainIdentity,
    std::uintptr_t hookSwapChainIdentity, HWND outputWindow) {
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
            ClearCapturedD3D12Queue(&captured);
        }
    }
    if (!destination) {
        for (CapturedD3D12Queue& captured : g_capturedD3D12Queues) {
            if (!captured.appSwapChain && !captured.nativeSwapChain &&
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

// 写入 resize 后的逐缓冲队列（调用方持锁）：空集或无效集视为“无覆盖”，回退到创建期队列，而不是永远找不到队列
// Store the per-back-buffer queues after a resize (caller holds the lock): an empty or invalid set means "no override" and falls back to the creation queue instead of finding no queue forever
void StoreResizePresentQueuesLocked(
    CapturedD3D12Queue* captured, bool valid, UINT bufferCount,
    std::array<ID3D12CommandQueue*, kMaxPresentQueues>& verified) {
    if (!captured) return;
    ReleaseCapturedPresentQueues(captured);
    valid = valid && bufferCount != 0 && bufferCount <= verified.size();
    captured->presentQueueOverrideObserved = valid;
    if (!valid) return;
    captured->presentQueueCount = bufferCount;
    for (UINT index = 0; index < bufferCount; ++index) {
        captured->presentQueues[index] = verified[index];
        verified[index] = nullptr;
    }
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

// ===== 全局引擎状态 =====
// ===== Global engine state =====
// 叠加渲染后端实例
// Overlay render backend instance
PresentBackend g_backend;
std::mutex g_overlayRenderMutex;
std::mutex g_factoryHookMutex;
std::mutex g_gameSwapChainHookMutex;

// 注入的帧准备/渲染/请求关闭回调
// Injected frame-prepare, render, and request-close callbacks
HMODULE g_selfModule = nullptr;
PresentFramePrepareCallback g_prepareCb;
PresentRenderCallback g_renderCb;
PresentRequestCloseCallback g_closeCb;

// Present 钩子就绪标志、resize 计数与渲染器 resize 状态
// Present-hook ready flag, resize counter, and renderer resize state
std::atomic<int> g_presentHookReady{0};
std::atomic<int> g_resizeInProgress{0};
std::atomic<PresentRendererResizeState> g_presentRendererResizeState{
    PresentRendererResizeState::Idle};
std::atomic<HWND> g_overlayGameWindow{nullptr};
std::atomic<ULONGLONG> g_rendererRetryAfterTick{0};
std::atomic<bool> g_firstCaptureLogged{false};

// 各层钩子安装状态掩码（位含义见各安装处注释）
// Per-layer hook installation status masks (bit meanings documented at the install sites)
std::atomic<std::uint32_t> g_dxgiExportHookStatusMask{0};
std::atomic<std::uint32_t> g_streamlineDxgiExportHookStatusMask{0};
std::atomic<std::uint32_t> g_dxgiFactoryMethodHookStatusMask{0};
std::atomic<std::uint32_t> g_dxgiSwapChainHookStatusMask{0};
std::atomic<HRESULT> g_dxgiFactoryProbeResult{E_NOINTERFACE};
// 已尝试安装导出钩子的 sl.interposer.dll 模块句柄：同一模块失败后不再每 200ms 重试（避免反复创建探测 factory 与刷日志）
// sl.interposer.dll module handle whose export hooks were already attempted: after a failure the same module is not retried every 200 ms (no repeated probe factories and log lines)
std::atomic<HMODULE> g_streamlineExportHookAttemptModule{nullptr};

// SetColorSpace1 记录的颜色空间提示：目标交换链、颜色空间值与有效标志
// Color-space hint recorded from SetColorSpace1: target swap chain, color-space value, and validity flag
std::atomic<IDXGISwapChain*> g_presentColorSpaceHintSwapChain{nullptr};
std::atomic<int> g_presentColorSpaceHint{
    DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709};
std::atomic<int> g_presentColorSpaceHintValid{0};

// Present 钩子重入守卫（线程局部）/ Re-entry guard for the Present hooks (thread-local)
thread_local bool g_insideDxgiPresentHook = false;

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
FunctionHook g_presentEntryHook{};
FunctionHook g_present1EntryHook{};
FunctionHook g_resizeBuffersEntryHook{};
FunctionHook g_resizeBuffers1EntryHook{};
FunctionHook g_setColorSpaceEntryHook{};
FunctionHook g_createSwapChainEntryHook{};
FunctionHook g_createSwapChainForHwndEntryHook{};
FunctionHook g_createSwapChainForCoreWindowEntryHook{};
FunctionHook g_createSwapChainForCompositionEntryHook{};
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
CreateSwapChainFn g_originalCreateSwapChain = nullptr;
CreateSwapChainForHwndFn g_originalCreateSwapChainForHwnd = nullptr;
CreateSwapChainForCoreWindowFn g_originalCreateSwapChainForCoreWindow = nullptr;
CreateSwapChainForCompositionFn g_originalCreateSwapChainForComposition = nullptr;
DxgiPresentFn g_originalPresent = nullptr;
DxgiPresent1Fn g_originalPresent1 = nullptr;
DxgiResizeBuffersFn g_originalResizeBuffers = nullptr;
DxgiResizeBuffers1Fn g_originalResizeBuffers1 = nullptr;
DxgiSetColorSpaceFn g_originalSetColorSpace = nullptr;

// ===== Present 核心渲染与非阻塞状态维护 =====
// ===== Core Present rendering and non-blocking resize-state upkeep =====
// 在游戏 Present 之前渲染叠加层：按需绑定后端（D3D12 优先、D3D11 回退）并提交渲染
// Render the overlay before the game's Present: bind the backend on demand (D3D12 first, D3D11 fallback) and submit
 void RenderPresentOverlay(IDXGISwapChain* swapChain, UINT flags) {
    if (!swapChain || (flags & DXGI_PRESENT_TEST) != 0 ||
        g_presentHookReady.load(std::memory_order_acquire) == 0 ||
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

    const bool shouldDraw = g_prepareCb ? g_prepareCb(gameWindow) : false;
    const PresentRendererResizeState resizeStateBeforeLock =
        g_presentRendererResizeState.load(std::memory_order_acquire);
    if (!shouldDraw &&
        resizeStateBeforeLock == PresentRendererResizeState::Idle) {
        return;
    }
    if (IsIconic(gameWindow)) return;

    std::unique_lock<std::mutex> lock(g_overlayRenderMutex, std::try_to_lock);
    if (!lock.owns_lock()) return;

    const PresentRendererResizeState resizeState =
        g_presentRendererResizeState.load(std::memory_order_acquire);
// ReleaseForRetry：resize 可能重试，无等待地释放 GPU 资源后直接返回
// ReleaseForRetry: the resize may be retried, so release GPU resources without waiting and return
    if (resizeState == PresentRendererResizeState::ReleaseForRetry) {
        (void)g_backend.TryReleaseGpuResourcesWithoutWait();
        return;
    }
// RebindAfterSuccess：resize 已成功，释放旧资源、转回 Idle 后再重新绑定渲染
// RebindAfterSuccess: resize succeeded, release stale resources, return to Idle, then rebind and render
    if (resizeState == PresentRendererResizeState::RebindAfterSuccess) {
        if (!g_backend.TryReleaseGpuResourcesWithoutWait()) return;
        g_presentRendererResizeState.store(PresentRendererResizeState::Idle,
                                           std::memory_order_release);
    }
    if (!shouldDraw) return;

    const ULONGLONG now = GetTickCount64();
    if (now < g_rendererRetryAfterTick.load(std::memory_order_relaxed)) return;

    ID3D12CommandQueue* frameQueue = FindCapturedPresentQueue(swapChain);

    if (!g_backend.IsBound() || g_backend.GetBoundSwapChain() != swapChain) {
        const bool hintValid =
            g_presentColorSpaceHintValid.load(std::memory_order_acquire) != 0 &&
            g_presentColorSpaceHintSwapChain.load(std::memory_order_acquire) ==
                swapChain;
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
            SafeRelease(&frameQueue);
            g_rendererRetryAfterTick.store(now + 1000,
                                           std::memory_order_relaxed);
            return;
        }
    }

    const auto res = g_backend.RenderAndSubmit(swapChain, frameQueue,
                                               g_selfModule, g_renderCb);
    SafeRelease(&frameQueue);

    if (!res.keepOpen && g_closeCb) {
        g_closeCb();
// 渲染目标被重建：冷却 250ms 后重试绑定
// Render target was recreated: cool down 250ms before rebinding
    } else if (res.recreateTarget) {
        g_rendererRetryAfterTick.store(now + 250, std::memory_order_relaxed);
    }
}

// ===== SwapChain 钩子回调（对齐 CrimsonRoute） =====
// ===== SwapChain hook callbacks (aligned with CrimsonRoute) =====
// IDXGISwapChain::Present 钩子：非 TEST 时先渲染叠加层再调用原始 Present；thread_local 标志防止重入
// IDXGISwapChain::Present hook: render the overlay (unless the TEST flag is set), then call the original Present; a thread_local flag guards against re-entry
HRESULT STDMETHODCALLTYPE PresentHook(IDXGISwapChain* swapChain,
                                      UINT syncInterval, UINT flags) {
    ScopedRuntimeHookCall hookCall;
    const DxgiPresentFn original = g_originalPresent;
    if (g_insideDxgiPresentHook)
        return original ? original(swapChain, syncInterval, flags) : E_FAIL;
    g_insideDxgiPresentHook = true;
    if ((flags & DXGI_PRESENT_TEST) == 0) {
        RenderPresentOverlay(swapChain, flags);
    }
    const HRESULT result =
        original ? original(swapChain, syncInterval, flags) : E_FAIL;
    g_insideDxgiPresentHook = false;
    return result;
}

// IDXGISwapChain1::Present1 钩子：流程同 PresentHook
// IDXGISwapChain1::Present1 hook: same flow as PresentHook
HRESULT STDMETHODCALLTYPE Present1Hook(
    IDXGISwapChain1* swapChain, UINT syncInterval, UINT flags,
    const DXGI_PRESENT_PARAMETERS* parameters) {
    ScopedRuntimeHookCall hookCall;
    const DxgiPresent1Fn original = g_originalPresent1;
    if (g_insideDxgiPresentHook) {
        return original
            ? original(swapChain, syncInterval, flags, parameters)
            : E_FAIL;
    }
    g_insideDxgiPresentHook = true;
    if ((flags & DXGI_PRESENT_TEST) == 0) {
        RenderPresentOverlay(swapChain, flags);
    }
    const HRESULT result =
        original ? original(swapChain, syncInterval, flags, parameters)
                 : E_FAIL;
    g_insideDxgiPresentHook = false;
    return result;
}

// IDXGISwapChain3::SetColorSpace1 钩子：记录成功请求，颜色状态实际改变时才为已绑定链安排重绑。
// IDXGISwapChain3::SetColorSpace1 hook: record successful requests and rebind the bound chain only when its color state changes.
HRESULT STDMETHODCALLTYPE SetColorSpace1Hook(
    IDXGISwapChain3* swapChain, DXGI_COLOR_SPACE_TYPE colorSpace) {
    ScopedRuntimeHookCall hookCall;
    const DxgiSetColorSpaceFn original = g_originalSetColorSpace;
    const HRESULT result = original ? original(swapChain, colorSpace) : E_FAIL;
    if (swapChain && SUCCEEDED(result)) {
        const bool supported = IsSupportedPresentColorSpace(colorSpace);
        const bool sameChain = g_presentColorSpaceHintSwapChain.load(std::memory_order_acquire) == swapChain;
        const bool wasSupported = g_presentColorSpaceHintValid.load(std::memory_order_acquire) != 0;
        const bool hintChanged = !sameChain || wasSupported != supported ||
            (supported && g_presentColorSpaceHint.load(std::memory_order_acquire) != static_cast<int>(colorSpace));
        // 首次颜色通知也可能等于绑定时从缓冲格式推断的实际状态。
        // The first color notification may also match the effective state inferred from the buffer format at bind time.
        const bool changed = supported ? !g_backend.MatchesBoundColorSpace(swapChain, colorSpace) : hintChanged;
        // 切回前台时可能重复设置原有颜色空间；同值通知保留纹理、字体和命令槽，避免空帧。
        // Returning to the foreground may repeat the current color space; keep textures, fonts and command slots on identical notifications to avoid blank frames.
        // 失败请求不会改变 DXGI 状态，也不应覆盖之前已接受的提示。
        // Failed requests do not change DXGI state and must not overwrite the previously accepted hint.
        g_presentColorSpaceHintSwapChain.store(swapChain, std::memory_order_release);
        g_presentColorSpaceHint.store(static_cast<int>(colorSpace), std::memory_order_release);
        g_presentColorSpaceHintValid.store(supported ? 1 : 0, std::memory_order_release);
        if (changed && g_backend.GetBoundSwapChain() == swapChain) {
            g_presentRendererResizeState.store(
                PresentRendererResizeState::RebindAfterSuccess,
                std::memory_order_release);
        }
    }
    return result;
}

// resize 开始：仅跟踪游戏窗口的交换链，递增 resize 计数并进入 ReleaseForRetry
// Resize start: track only the game window's swap chain, bump the resize counter and enter ReleaseForRetry
bool BeginPresentResize(IDXGISwapChain* swapChain) {
    if (!swapChain ||
        g_presentHookReady.load(std::memory_order_acquire) == 0 ||
        !IsRuntimeHooksActive() ||
        GetSwapChainWindow(swapChain) !=
            g_overlayGameWindow.load(std::memory_order_acquire)) {
        return false;
    }
    g_resizeInProgress.fetch_add(1, std::memory_order_acq_rel);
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
    std::unique_lock<std::mutex> lock(g_overlayRenderMutex, std::try_to_lock);
    if (!lock.owns_lock()) return false;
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
    if (!swapChain || !presentQueues || bufferCount == 0) return;
    std::array<ID3D12CommandQueue*, kMaxPresentQueues> verified{};
    bool valid = bufferCount <= verified.size();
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
        verified[index] = queue;
    }
    if (!valid) {
        for (auto*& queue : verified) SafeRelease(&queue);
    }

    bool matched = false;
    {
        std::lock_guard<std::mutex> lock(g_capturedD3D12QueueMutex);
        for (CapturedD3D12Queue& captured : g_capturedD3D12Queues) {
            if (!CapturedSwapChainMatches(captured, swapChain)) continue;
            matched = true;
            StoreResizePresentQueuesLocked(&captured, valid, bufferCount,
                                           verified);
            break;
        }
    }
    for (auto*& queue : verified) SafeRelease(&queue);
    if (matched) {
        LogInfo("resize_buffers1_present_queues=%s; requested_count=%u; "
                "captured_count=%u; fallback_to_creation_queue=%d",
                valid ? "updated" : "unusable", bufferCount,
                valid ? bufferCount : 0u, valid ? 0 : 1);
    }
}

// 普通 ResizeBuffers 成功后，D3D12 交换链回到创建期队列：清除 ResizeBuffers1 留下的逐缓冲覆盖
// After a successful plain ResizeBuffers a D3D12 swap chain is back on its creation queue: drop the per-back-buffer override left by ResizeBuffers1
void ResetResizePresentQueues(IDXGISwapChain* swapChain) {
    if (!swapChain) return;
    std::array<ID3D12CommandQueue*, kMaxPresentQueues> none{};
    std::lock_guard<std::mutex> lock(g_capturedD3D12QueueMutex);
    for (CapturedD3D12Queue& captured : g_capturedD3D12Queues) {
        if (!CapturedSwapChainMatches(captured, swapChain)) continue;
        if (captured.presentQueueOverrideObserved)
            StoreResizePresentQueuesLocked(&captured, false, 0, none);
        break;
    }
}

// IDXGISwapChain::ResizeBuffers 钩子：调用前后维护非阻塞 resize 状态机
// IDXGISwapChain::ResizeBuffers hook: maintain the non-blocking resize state machine around the original call
HRESULT STDMETHODCALLTYPE ResizeBuffersHook(IDXGISwapChain* swapChain,
                                            UINT bufferCount, UINT width,
                                            UINT height, DXGI_FORMAT format,
                                            UINT flags) {
    ScopedRuntimeHookCall hookCall;
    const bool tracked = BeginPresentResize(swapChain);
    if (tracked) (void)TryReleasePresentRendererBeforeResize(swapChain);
    const DxgiResizeBuffersFn original = g_originalResizeBuffers;
    const HRESULT result =
        original ? original(swapChain, bufferCount, width, height, format, flags)
                 : E_FAIL;
    if (SUCCEEDED(result)) ResetResizePresentQueues(swapChain);
    if (tracked) {
        g_presentRendererResizeState.store(
            SUCCEEDED(result)
                ? PresentRendererResizeState::RebindAfterSuccess
                : (IsRetryableResizeFailure(result)
                       ? PresentRendererResizeState::ReleaseForRetry
                       : PresentRendererResizeState::Idle),
            std::memory_order_release);
    }
    FinishPresentResize(tracked);
    return result;
}

// IDXGISwapChain3::ResizeBuffers1 钩子：成功时额外捕获逐缓冲 present 队列
// IDXGISwapChain3::ResizeBuffers1 hook: on success also capture the per-back-buffer present queues
HRESULT STDMETHODCALLTYPE ResizeBuffers1Hook(
    IDXGISwapChain3* swapChain, UINT bufferCount, UINT width, UINT height,
    DXGI_FORMAT format, UINT flags, const UINT* nodeMasks,
    IUnknown* const* presentQueues) {
    ScopedRuntimeHookCall hookCall;
    const bool tracked = BeginPresentResize(swapChain);
    if (tracked) (void)TryReleasePresentRendererBeforeResize(swapChain);
    const DxgiResizeBuffers1Fn original = g_originalResizeBuffers1;
    const HRESULT result = original
        ? original(swapChain, bufferCount, width, height, format, flags,
                   nodeMasks, presentQueues)
        : E_FAIL;
    if (SUCCEEDED(result) && presentQueues && bufferCount != 0) {
        CaptureResizePresentQueues(swapChain, bufferCount, presentQueues);
    }
    if (tracked) {
        g_presentRendererResizeState.store(
            SUCCEEDED(result)
                ? PresentRendererResizeState::RebindAfterSuccess
                : (IsRetryableResizeFailure(result)
                       ? PresentRendererResizeState::ReleaseForRetry
                       : PresentRendererResizeState::Idle),
            std::memory_order_release);
    }
    FinishPresentResize(tracked);
    return result;
}

// ===== SwapChain vtable 钩子安装（原子批量安装与一致性校验，对齐 CrimsonRoute） =====
// ===== SwapChain vtable hook installation (atomic batch install with consistency checks, aligned with CrimsonRoute) =====
// 在真实交换链的 vtable 上批量安装 Present/ResizeBuffers 等钩子；目标被其他模块占用时放弃，避免钩子冲突
// Batch-install Present/ResizeBuffers/etc. hooks on the real swap chain's vtable; bail out if a target is owned by another module to avoid hook conflicts
bool InstallRealSwapChainHooks(IDXGISwapChain* swapChain) {
    if (!swapChain || !IsReadableImageMemory(swapChain, sizeof(void*)) ||
        !IsRuntimeHooksActive()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_gameSwapChainHookMutex);
    if (!IsRuntimeHooksActive()) return false;

// vtable 槽位：IDXGISwapChain::Present = 8
// vtable slot: IDXGISwapChain::Present = 8
    void* presentTarget = ReadVtableSlot(swapChain, 8);
    const auto presentTargetState =
        GetFunctionHookTargetState(&g_presentEntryHook, presentTarget);
    if (presentTargetState == FunctionHookTargetState::Different) {
        char existingMod[128]{};
        char newMod[128]{};
        LogWarn("swap_chain_present_target_mismatch=1; existing_module=%s; "
                "new_module=%s; alternate_swap_chain_hooked=0",
                HookModuleNameForAddress(g_presentEntryHook.target, existingMod,
                                         sizeof(existingMod)),
                HookModuleNameForAddress(presentTarget, newMod, sizeof(newMod)));
        return false;
    }

    IDXGISwapChain1* swapChain1 = nullptr;
    IDXGISwapChain3* swapChain3 = nullptr;
    swapChain->QueryInterface(__uuidof(IDXGISwapChain1),
                              reinterpret_cast<void**>(&swapChain1));
    swapChain->QueryInterface(__uuidof(IDXGISwapChain3),
                              reinterpret_cast<void**>(&swapChain3));
// vtable 槽位：IDXGISwapChain1::Present1 = 22；IDXGISwapChain3::SetColorSpace1 = 38，ResizeBuffers1 = 39；IDXGISwapChain::ResizeBuffers = 13
// vtable slots: IDXGISwapChain1::Present1 = 22; IDXGISwapChain3::SetColorSpace1 = 38, ResizeBuffers1 = 39; IDXGISwapChain::ResizeBuffers = 13
    void* present1Slot = ReadVtableSlot(swapChain1, 22);
    void* setColorSpaceSlot = ReadVtableSlot(swapChain3, 38);
    void* resizeBuffers1Slot = ReadVtableSlot(swapChain3, 39);
    void* resizeBuffersSlot = ReadVtableSlot(swapChain, 13);

    if (presentTargetState == FunctionHookTargetState::Matching) {
        const bool allTargetsMatch =
            GetFunctionHookTargetState(&g_resizeBuffersEntryHook,
                                       resizeBuffersSlot) ==
                FunctionHookTargetState::Matching &&
            (!present1Slot ||
             GetFunctionHookTargetState(&g_present1EntryHook, present1Slot) ==
                 FunctionHookTargetState::Matching) &&
            (!resizeBuffers1Slot ||
             GetFunctionHookTargetState(&g_resizeBuffers1EntryHook,
                                        resizeBuffers1Slot) ==
                 FunctionHookTargetState::Matching) &&
            (!setColorSpaceSlot ||
             GetFunctionHookTargetState(&g_setColorSpaceEntryHook,
                                        setColorSpaceSlot) ==
                 FunctionHookTargetState::Matching);
        SafeRelease(&swapChain3);
        SafeRelease(&swapChain1);
        if (!allTargetsMatch) {
            LogWarn("swap_chain_method_target_mismatch=1; "
                    "alternate_swap_chain_hooked=0");
        }
        return allTargetsMatch;
    }

    std::vector<FunctionHookRequest> requests{
        {&g_presentEntryHook, presentTarget, FunctionToPointer(&PresentHook),
         reinterpret_cast<PVOID*>(&g_originalPresent)},
        {&g_resizeBuffersEntryHook, resizeBuffersSlot,
         FunctionToPointer(&ResizeBuffersHook),
         reinterpret_cast<PVOID*>(&g_originalResizeBuffers)},
    };
    if (present1Slot) {
        requests.push_back({&g_present1EntryHook, present1Slot,
                            FunctionToPointer(&Present1Hook),
                            reinterpret_cast<PVOID*>(&g_originalPresent1)});
    }
    if (setColorSpaceSlot) {
        requests.push_back(
            {&g_setColorSpaceEntryHook, setColorSpaceSlot,
             FunctionToPointer(&SetColorSpace1Hook),
             reinterpret_cast<PVOID*>(&g_originalSetColorSpace)});
    }
    if (resizeBuffers1Slot) {
        requests.push_back(
            {&g_resizeBuffers1EntryHook, resizeBuffers1Slot,
             FunctionToPointer(&ResizeBuffers1Hook),
             reinterpret_cast<PVOID*>(&g_originalResizeBuffers1)});
    }
    SafeRelease(&swapChain3);
    SafeRelease(&swapChain1);

    const bool valid = std::all_of(
        requests.begin(), requests.end(),
        [](const FunctionHookRequest& request) {
            return request.target != nullptr;
        });
    const bool installed = valid && InstallFunctionHooks(requests);
// 安装成功：记录状态掩码 bit0=Present, bit1=Present1, bit2=ResizeBuffers, bit3=ResizeBuffers1, bit4=SetColorSpace1，并置位就绪标志
// On success record the status mask (bit0=Present, bit1=Present1, bit2=ResizeBuffers, bit3=ResizeBuffers1, bit4=SetColorSpace1) and set the ready flag
    if (installed) {
        std::uint32_t mask = 0x01u | 0x04u;
        if (present1Slot) mask |= 0x02u;
        if (resizeBuffers1Slot) mask |= 0x08u;
        if (setColorSpaceSlot) mask |= 0x10u;
        g_dxgiSwapChainHookStatusMask.store(mask, std::memory_order_release);
        g_presentHookReady.store(1, std::memory_order_release);
    }
    return installed;
}

// ===== SwapChain 捕获（严格按 CrimsonRoute 校验 D3D12 DIRECT 队列，防辅助 D3D11 链抢占） =====
// ===== Swap-chain capture (strictly requires a D3D12 DIRECT queue per CrimsonRoute so a helper D3D11 chain cannot hijack) =====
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

    IDXGISwapChain* nativeSwapChain =
        TryUnwrapStreamlineNativeInterface(swapChain);
    IDXGISwapChain* const hookSwapChain =
        nativeSwapChain ? nativeSwapChain : swapChain;
    if (!QueueMatchesSwapChainDevice(hookSwapChain, queue)) {
        LogWarn("present_capture_device_mismatch=1; "
                "factory_swap_chain_hooked=0; queue_captured=0");
        queue->Release();
        SafeRelease(&nativeSwapChain);
        return false;
    }

    const std::uintptr_t appSwapChainIdentity =
        CanonicalComIdentityToken(swapChain);
    const std::uintptr_t nativeSwapChainIdentity =
        CanonicalComIdentityToken(nativeSwapChain);
    const bool hooksInstalled = InstallRealSwapChainHooks(hookSwapChain);
    const std::uintptr_t hookSwapChainIdentity =
        CanonicalComIdentityToken(hookSwapChain);
    if (!hooksInstalled) {
        queue->Release();
        SafeRelease(&nativeSwapChain);
        return false;
    }

    const HWND captureWindow =
        outputWindow ? outputWindow : GetSwapChainWindow(hookSwapChain);
    HWND relatchedFrom = nullptr;
    bool relatched = false;
    {
        std::lock_guard<std::mutex> lock(g_capturedD3D12QueueMutex);
        CapturedD3D12Queue* destination = ClaimCapturedD3D12QueueSlotLocked(
            appSwapChainIdentity, nativeSwapChainIdentity,
            hookSwapChainIdentity, captureWindow);
        SafeRelease(&destination->commandQueue);
        ReleaseCapturedPresentQueues(destination);
        destination->presentQueueOverrideObserved = false;
        destination->appSwapChain = swapChain;
        destination->nativeSwapChain = nativeSwapChain;
        destination->hookSwapChain = hookSwapChain;
        destination->appSwapChainIdentity = appSwapChainIdentity;
        destination->nativeSwapChainIdentity = nativeSwapChainIdentity;
        destination->hookSwapChainIdentity = hookSwapChainIdentity;
        destination->outputWindow = captureWindow;
        destination->commandQueue = queue;
        // 首次锁定，或旧窗口已销毁/隐藏时改锁到新捕获的游戏窗口
        // Latch the first time, or re-latch to the newly captured game window when the old one was destroyed or hidden
        relatchedFrom = g_overlayGameWindow.load(std::memory_order_acquire);
        relatched =
            ShouldReplaceOverlayGameWindow(relatchedFrom, captureWindow, true) &&
            g_overlayGameWindow.compare_exchange_strong(
                relatchedFrom, captureWindow, std::memory_order_acq_rel);
        SafeRelease(&nativeSwapChain);
    }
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
// IDXGIFactory::CreateSwapChain 钩子：原始调用成功后捕获交换链
// IDXGIFactory::CreateSwapChain hook: capture the swap chain after the original call succeeds
HRESULT STDMETHODCALLTYPE CreateSwapChainHook(
    IDXGIFactory* factory, IUnknown* device, DXGI_SWAP_CHAIN_DESC* description,
    IDXGISwapChain** swapChain) {
    ScopedRuntimeHookCall hookCall;
    const HRESULT result = g_originalCreateSwapChain
        ? g_originalCreateSwapChain(factory, device, description, swapChain)
        : E_FAIL;
    if (SUCCEEDED(result) && swapChain && *swapChain) {
        CapturePresentSwapChain(
            device, *swapChain,
            description ? description->OutputWindow : nullptr);
    }
    return result;
}

// IDXGIFactory2::CreateSwapChainForHwnd 钩子：成功后按目标窗口捕获
// IDXGIFactory2::CreateSwapChainForHwnd hook: capture with the target window on success
HRESULT STDMETHODCALLTYPE CreateSwapChainForHwndHook(
    IDXGIFactory2* factory, IUnknown* device, HWND window,
    const DXGI_SWAP_CHAIN_DESC1* description,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen, IDXGIOutput* output,
    IDXGISwapChain1** swapChain) {
    ScopedRuntimeHookCall hookCall;
    const HRESULT result = g_originalCreateSwapChainForHwnd
        ? g_originalCreateSwapChainForHwnd(factory, device, window, description,
                                           fullscreen, output, swapChain)
        : E_FAIL;
    if (SUCCEEDED(result) && swapChain && *swapChain) {
        CapturePresentSwapChain(device, *swapChain, window);
    }
    return result;
}

// IDXGIFactory2::CreateSwapChainForCoreWindow 钩子：成功后捕获
// IDXGIFactory2::CreateSwapChainForCoreWindow hook: capture on success
HRESULT STDMETHODCALLTYPE CreateSwapChainForCoreWindowHook(
    IDXGIFactory2* factory, IUnknown* device, IUnknown* window,
    const DXGI_SWAP_CHAIN_DESC1* description, IDXGIOutput* output,
    IDXGISwapChain1** swapChain) {
    ScopedRuntimeHookCall hookCall;
    const HRESULT result = g_originalCreateSwapChainForCoreWindow
        ? g_originalCreateSwapChainForCoreWindow(factory, device, window,
                                                 description, output, swapChain)
        : E_FAIL;
    if (SUCCEEDED(result) && swapChain && *swapChain) {
        CapturePresentSwapChain(device, *swapChain, nullptr);
    }
    return result;
}

// IDXGIFactory2::CreateSwapChainForComposition 钩子：成功后捕获
// IDXGIFactory2::CreateSwapChainForComposition hook: capture on success
HRESULT STDMETHODCALLTYPE CreateSwapChainForCompositionHook(
    IDXGIFactory2* factory, IUnknown* device,
    const DXGI_SWAP_CHAIN_DESC1* description, IDXGIOutput* output,
    IDXGISwapChain1** swapChain) {
    ScopedRuntimeHookCall hookCall;
    const HRESULT result = g_originalCreateSwapChainForComposition
        ? g_originalCreateSwapChainForComposition(factory, device, description,
                                                  output, swapChain)
        : E_FAIL;
    if (SUCCEEDED(result) && swapChain && *swapChain) {
        CapturePresentSwapChain(device, *swapChain, nullptr);
    }
    return result;
}

// factory 创建返回后，按 vtable 槽位安装四个 CreateSwapChain* 钩子（跳过已匹配或被他模块占用的目标）
// After a factory is created, install the four CreateSwapChain* vtable hooks (skipping already-matching or foreign-owned targets)
bool InstallReturnedFactoryHooks(IUnknown* createdFactory) {
    if (!createdFactory || !IsRuntimeHooksActive()) return false;
    std::lock_guard<std::mutex> installLock(g_factoryHookMutex);
    if (!IsRuntimeHooksActive()) return false;

    IDXGIFactory* factory = nullptr;
    IDXGIFactory2* factory2 = nullptr;
    createdFactory->QueryInterface(__uuidof(IDXGIFactory),
                                   reinterpret_cast<void**>(&factory));
    createdFactory->QueryInterface(__uuidof(IDXGIFactory2),
                                   reinterpret_cast<void**>(&factory2));

// 单槽安装：目标为空跳过；已是本钩子视为成功；被其他模块占用则告警并放弃
// Install a single slot: skip null targets; already-matching counts as success; warn and bail if another module owns the target
    const auto install = [](FunctionHook* hook, void* target, void* replacement,
                            PVOID* original) {
        if (!target) return false;
        const auto targetState = GetFunctionHookTargetState(hook, target);
        if (targetState == FunctionHookTargetState::Matching) return true;
        if (targetState == FunctionHookTargetState::Different) {
            char existingMod[128]{};
            char newMod[128]{};
            LogWarn("factory_method_target_mismatch=1; existing_module=%s; "
                    "new_module=%s; alternate_factory_hooked=0",
                    HookModuleNameForAddress(hook->target, existingMod,
                                             sizeof(existingMod)),
                    HookModuleNameForAddress(target, newMod, sizeof(newMod)));
            return false;
        }
        return InstallFunctionHooks({{hook, target, replacement, original}});
    };

// factory vtable 槽位：IDXGIFactory::CreateSwapChain = 10
// factory vtable slot: IDXGIFactory::CreateSwapChain = 10
    const bool legacyInstalled = install(
        &g_createSwapChainEntryHook, ReadVtableSlot(factory, 10),
        FunctionToPointer(&CreateSwapChainHook),
        reinterpret_cast<PVOID*>(&g_originalCreateSwapChain));
// IDXGIFactory2 槽位：CreateSwapChainForHwnd = 15，CreateSwapChainForCoreWindow = 16，CreateSwapChainForComposition = 24
// IDXGIFactory2 slots: CreateSwapChainForHwnd = 15, CreateSwapChainForCoreWindow = 16, CreateSwapChainForComposition = 24
    const bool hwndInstalled = install(
        &g_createSwapChainForHwndEntryHook, ReadVtableSlot(factory2, 15),
        FunctionToPointer(&CreateSwapChainForHwndHook),
        reinterpret_cast<PVOID*>(&g_originalCreateSwapChainForHwnd));
    const bool coreWindowInstalled = install(
        &g_createSwapChainForCoreWindowEntryHook, ReadVtableSlot(factory2, 16),
        FunctionToPointer(&CreateSwapChainForCoreWindowHook),
        reinterpret_cast<PVOID*>(&g_originalCreateSwapChainForCoreWindow));
    const bool compositionInstalled = install(
        &g_createSwapChainForCompositionEntryHook, ReadVtableSlot(factory2, 24),
        FunctionToPointer(&CreateSwapChainForCompositionHook),
        reinterpret_cast<PVOID*>(&g_originalCreateSwapChainForComposition));

// factory 方法掩码：bit0=CreateSwapChain, bit1=ForHwnd, bit2=ForCoreWindow, bit3=ForComposition
// factory method mask: bit0=CreateSwapChain, bit1=ForHwnd, bit2=ForCoreWindow, bit3=ForComposition
    std::uint32_t mask =
        g_dxgiFactoryMethodHookStatusMask.load(std::memory_order_acquire);
    if (legacyInstalled) mask |= 0x01u;
    if (hwndInstalled) mask |= 0x02u;
    if (coreWindowInstalled) mask |= 0x04u;
    if (compositionInstalled) mask |= 0x08u;
    g_dxgiFactoryMethodHookStatusMask.store(mask, std::memory_order_release);

    SafeRelease(&factory2);
    SafeRelease(&factory);
    return legacyInstalled || hwndInstalled || coreWindowInstalled ||
        compositionInstalled;
}

// ===== DXGI / Streamline Factory 导出钩子 =====
// ===== DXGI / Streamline factory export hooks =====
// CreateDXGIFactory 导出钩子：转发原始调用，并在系统 DXGI 路径（Streamline 掩码为 0）上安装 factory 方法钩子
// CreateDXGIFactory export hook: forward to the original, and install factory method hooks on the system-DXGI path (when the Streamline mask is 0)
HRESULT WINAPI CreateDxgiFactoryHook(REFIID iid, void** factory) {
    ScopedRuntimeHookCall hookCall;
    const HRESULT result = g_originalCreateDxgiFactory
        ? g_originalCreateDxgiFactory(iid, factory)
        : E_FAIL;
    if (SUCCEEDED(result) && factory && *factory &&
        g_streamlineDxgiExportHookStatusMask.load(std::memory_order_acquire) ==
            0) {
        InstallReturnedFactoryHooks(reinterpret_cast<IUnknown*>(*factory));
    }
    return result;
}

// CreateDXGIFactory1 导出钩子：同上
// CreateDXGIFactory1 export hook: same as CreateDxgiFactoryHook
HRESULT WINAPI CreateDxgiFactory1Hook(REFIID iid, void** factory) {
    ScopedRuntimeHookCall hookCall;
    const HRESULT result = g_originalCreateDxgiFactory1
        ? g_originalCreateDxgiFactory1(iid, factory)
        : E_FAIL;
    if (SUCCEEDED(result) && factory && *factory &&
        g_streamlineDxgiExportHookStatusMask.load(std::memory_order_acquire) ==
            0) {
        InstallReturnedFactoryHooks(reinterpret_cast<IUnknown*>(*factory));
    }
    return result;
}

// CreateDXGIFactory2 导出钩子：同上
// CreateDXGIFactory2 export hook: same as CreateDxgiFactoryHook
HRESULT WINAPI CreateDxgiFactory2Hook(UINT flags, REFIID iid, void** factory) {
    ScopedRuntimeHookCall hookCall;
    const HRESULT result = g_originalCreateDxgiFactory2
        ? g_originalCreateDxgiFactory2(flags, iid, factory)
        : E_FAIL;
    if (SUCCEEDED(result) && factory && *factory &&
        g_streamlineDxgiExportHookStatusMask.load(std::memory_order_acquire) ==
            0) {
        InstallReturnedFactoryHooks(reinterpret_cast<IUnknown*>(*factory));
    }
    return result;
}

// Streamline（sl.interposer.dll）的 CreateDXGIFactory 导出钩子：转发后直接安装 factory 方法钩子
// Streamline's (sl.interposer.dll) CreateDXGIFactory export hook: forward, then install factory method hooks unconditionally
HRESULT WINAPI CreateStreamlineDxgiFactoryHook(REFIID iid, void** factory) {
    ScopedRuntimeHookCall hookCall;
    const HRESULT result = g_originalCreateStreamlineDxgiFactory
        ? g_originalCreateStreamlineDxgiFactory(iid, factory)
        : E_FAIL;
    if (SUCCEEDED(result) && factory && *factory) {
        InstallReturnedFactoryHooks(reinterpret_cast<IUnknown*>(*factory));
    }
    return result;
}

// Streamline 的 CreateDXGIFactory1 导出钩子
// Streamline's CreateDXGIFactory1 export hook
HRESULT WINAPI CreateStreamlineDxgiFactory1Hook(REFIID iid, void** factory) {
    ScopedRuntimeHookCall hookCall;
    const HRESULT result = g_originalCreateStreamlineDxgiFactory1
        ? g_originalCreateStreamlineDxgiFactory1(iid, factory)
        : E_FAIL;
    if (SUCCEEDED(result) && factory && *factory) {
        InstallReturnedFactoryHooks(reinterpret_cast<IUnknown*>(*factory));
    }
    return result;
}

// Streamline 的 CreateDXGIFactory2 导出钩子
// Streamline's CreateDXGIFactory2 export hook
HRESULT WINAPI CreateStreamlineDxgiFactory2Hook(UINT flags, REFIID iid,
                                                void** factory) {
    ScopedRuntimeHookCall hookCall;
    const HRESULT result = g_originalCreateStreamlineDxgiFactory2
        ? g_originalCreateStreamlineDxgiFactory2(flags, iid, factory)
        : E_FAIL;
    if (SUCCEEDED(result) && factory && *factory) {
        InstallReturnedFactoryHooks(reinterpret_cast<IUnknown*>(*factory));
    }
    return result;
}

// 安装 dxgi.dll（及已加载的 sl.interposer.dll）的 CreateDXGIFactory* 导出钩子，并做同提供者 factory 探测安装
// Install CreateDXGIFactory* export hooks on dxgi.dll (and sl.interposer.dll if loaded), then run the same-provider factory probe and install its method hooks
bool InstallDxgiFactoryExportHooks() {
    HMODULE dxgi = GetModuleHandleW(L"dxgi.dll");
    if (!dxgi) dxgi = LoadLibraryW(L"dxgi.dll");
    if (!dxgi) return false;

    const FARPROC create0 = GetProcAddress(dxgi, "CreateDXGIFactory");
    const FARPROC create1 = GetProcAddress(dxgi, "CreateDXGIFactory1");
    const FARPROC create2 = GetProcAddress(dxgi, "CreateDXGIFactory2");

// 导出函数安装：已安装则跳过，否则经 MinHook 安装并保存原函数指针
// Export install: skip if already installed, otherwise install via MinHook and save the original pointer
    const auto install = [](FunctionHook* hook, FARPROC target,
                            void* replacement, PVOID* original) {
        if (!target) return false;
        if (IsFunctionHookInstalled(hook)) return true;
        return InstallFunctionHooks(
            {{hook, reinterpret_cast<void*>(target), replacement, original}});
    };

    const bool create0Installed = install(
        &g_createDxgiFactoryExportHook, create0,
        FunctionToPointer(&CreateDxgiFactoryHook),
        reinterpret_cast<PVOID*>(&g_originalCreateDxgiFactory));
    const bool create1Installed = install(
        &g_createDxgiFactory1ExportHook, create1,
        FunctionToPointer(&CreateDxgiFactory1Hook),
        reinterpret_cast<PVOID*>(&g_originalCreateDxgiFactory1));
    const bool create2Installed = install(
        &g_createDxgiFactory2ExportHook, create2,
        FunctionToPointer(&CreateDxgiFactory2Hook),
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
    g_streamlineExportHookAttemptModule.store(streamline,
                                              std::memory_order_release);
    if (streamline) {
        const FARPROC sl0 = GetProcAddress(streamline, "CreateDXGIFactory");
        const FARPROC sl1 = GetProcAddress(streamline, "CreateDXGIFactory1");
        const FARPROC sl2 = GetProcAddress(streamline, "CreateDXGIFactory2");
        if (install(
                &g_createStreamlineDxgiFactoryExportHook, sl0,
                FunctionToPointer(&CreateStreamlineDxgiFactoryHook),
                reinterpret_cast<PVOID*>(
                    &g_originalCreateStreamlineDxgiFactory))) {
            streamlineExportMask |= 0x01u;
        }
        if (install(
                &g_createStreamlineDxgiFactory1ExportHook, sl1,
                FunctionToPointer(&CreateStreamlineDxgiFactory1Hook),
                reinterpret_cast<PVOID*>(
                    &g_originalCreateStreamlineDxgiFactory1))) {
            streamlineExportMask |= 0x02u;
        }
        if (install(
                &g_createStreamlineDxgiFactory2ExportHook, sl2,
                FunctionToPointer(&CreateStreamlineDxgiFactory2Hook),
                reinterpret_cast<PVOID*>(
                    &g_originalCreateStreamlineDxgiFactory2))) {
            streamlineExportMask |= 0x04u;
        }
    }
    g_streamlineDxgiExportHookStatusMask.store(streamlineExportMask,
                                               std::memory_order_release);
    if (streamline && streamlineExportMask == 0) {
        LogWarn("streamline_export_hooks_unavailable=1; "
                "retry_same_module=0");
    }

    // 同提供者 Factory 探测：优先 Streamline，无则系统 DXGI（只探测 Factory，不创建设备或交换链）
    // Same-provider factory probe: prefer Streamline, else system DXGI (probe the factory only; never create a device or swap chain)
    IDXGIFactory2* probeFactory = nullptr;
    HRESULT probeResult = E_NOINTERFACE;
    if (streamlineExportMask != 0) {
        if (g_originalCreateStreamlineDxgiFactory1) {
            probeResult = g_originalCreateStreamlineDxgiFactory1(
                __uuidof(IDXGIFactory2),
                reinterpret_cast<void**>(&probeFactory));
        } else if (g_originalCreateStreamlineDxgiFactory2) {
            probeResult = g_originalCreateStreamlineDxgiFactory2(
                0, __uuidof(IDXGIFactory2),
                reinterpret_cast<void**>(&probeFactory));
        } else if (g_originalCreateStreamlineDxgiFactory) {
            probeResult = g_originalCreateStreamlineDxgiFactory(
                __uuidof(IDXGIFactory2),
                reinterpret_cast<void**>(&probeFactory));
        }
    } else {
        probeResult = CreateDXGIFactory1(
            __uuidof(IDXGIFactory2), reinterpret_cast<void**>(&probeFactory));
    }
    g_dxgiFactoryProbeResult.store(probeResult, std::memory_order_release);
    if (SUCCEEDED(probeResult) && probeFactory) {
        InstallReturnedFactoryHooks(probeFactory);
        probeFactory->Release();
    }

    LogInfo("DXGI Present bootstrap hooks installed (dxgi_mask=0x%x, "
            "streamline_mask=0x%x, factory_method_mask=0x%x)",
            exportMask, streamlineExportMask,
            g_dxgiFactoryMethodHookStatusMask.load(std::memory_order_acquire));

    return g_dxgiFactoryMethodHookStatusMask.load(std::memory_order_acquire) !=
        0 ||
        exportMask != 0 || streamlineExportMask != 0;
}

} // namespace

// 单例访问
// Singleton accessor
DxgiPresentHookEngine& DxgiPresentHookEngine::Instance() {
    static DxgiPresentHookEngine s_instance;
    return s_instance;
}

// 启动钩子引擎：保存回调、重置状态、初始化 MinHook 并安装 factory 导出钩子
// Start the hook engine: store callbacks, reset state, initialize MinHook, and install factory export hooks
bool DxgiPresentHookEngine::Start(HMODULE selfModule,
                                  PresentFramePrepareCallback prepareCb,
                                  PresentRenderCallback renderCb,
                                  PresentRequestCloseCallback closeCb) {
    g_selfModule = selfModule;
    g_prepareCb = std::move(prepareCb);
    g_renderCb = std::move(renderCb);
    g_closeCb = std::move(closeCb);
    g_firstCaptureLogged.store(false, std::memory_order_release);
    g_presentRendererResizeState.store(PresentRendererResizeState::Idle,
                                       std::memory_order_release);
    g_rendererRetryAfterTick.store(0, std::memory_order_release);
    g_presentHookReady.store(0, std::memory_order_release);
    SetRuntimeHooksTeardownState(kRuntimeHooksActive);

    const MH_STATUS mhInit = MH_Initialize();
    if (mhInit != MH_OK && mhInit != MH_ERROR_ALREADY_INITIALIZED) {
        LogWarn("MH_Initialize failed: %d", static_cast<int>(mhInit));
        return false;
    }

    return InstallDxgiFactoryExportHooks();
}

// 轮询晚加载的 Streamline：sl.interposer.dll 新出现且其导出钩子未装时补装
// Poll for late-loaded Streamline: install its export hooks if sl.interposer.dll newly appeared and they are missing
void DxgiPresentHookEngine::PollLateLoadedStreamline() {
    if (!IsRuntimeHooksActive()) return;
    if (g_streamlineDxgiExportHookStatusMask.load(std::memory_order_acquire) !=
        0) {
        return;
    }
    // 每个模块句柄只尝试一次：导出缺失或安装失败时不再反复重跑整套安装
    // Try each module handle once: when exports are missing or the install failed, do not rerun the whole install again and again
    const HMODULE streamline = GetModuleHandleW(L"sl.interposer.dll");
    if (streamline &&
        streamline != g_streamlineExportHookAttemptModule.load(
                          std::memory_order_acquire)) {
        InstallDxgiFactoryExportHooks();
    }
}

// 获取已捕获的游戏窗口句柄
// Get the captured game window handle
HWND DxgiPresentHookEngine::GetCapturedGameWindow() const noexcept {
    return g_overlayGameWindow.load(std::memory_order_acquire);
}

// 交换链上是否已安装 Present 钩子
// Whether Present hooks are installed on a swap chain
bool DxgiPresentHookEngine::IsSwapChainHooked() const noexcept {
    return g_presentHookReady.load(std::memory_order_acquire) != 0;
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

// 停止钩子引擎：逆序卸载全部钩子、等待回调排空、释放后端与捕获表
// Stop the hook engine: uninstall all hooks in reverse order, drain in-flight callbacks, release the backend and capture table
void DxgiPresentHookEngine::Stop() {
    if (GetRuntimeHooksTeardownState() != kRuntimeHooksActive) return;

    g_presentHookReady.store(0, std::memory_order_release);
    g_presentRendererResizeState.store(PresentRendererResizeState::Idle,
                                       std::memory_order_release);
    SetRuntimeHooksTeardownState(kRuntimeHooksTeardownStarted);

    // 消费者 → 提供者逆序卸载（对齐 CrimsonRoute UninstallPresentHooks）
    // Uninstall hooks in reverse consumer-to-provider order (aligned with CrimsonRoute UninstallPresentHooks)
    const bool hooksRemoved = RemoveFunctionHooks({
        &g_resizeBuffers1EntryHook,
        &g_resizeBuffersEntryHook,
        &g_setColorSpaceEntryHook,
        &g_present1EntryHook,
        &g_presentEntryHook,
        &g_createSwapChainForCompositionEntryHook,
        &g_createSwapChainForCoreWindowEntryHook,
        &g_createSwapChainForHwndEntryHook,
        &g_createSwapChainEntryHook,
        &g_createStreamlineDxgiFactory2ExportHook,
        &g_createStreamlineDxgiFactory1ExportHook,
        &g_createStreamlineDxgiFactoryExportHook,
        &g_createDxgiFactory2ExportHook,
        &g_createDxgiFactory1ExportHook,
        &g_createDxgiFactoryExportHook,
    });
    if (!hooksRemoved) {
        LogError("runtime_hook_remove_failed=1; unload_safe=0");
    }

    const bool callbacksDrained = WaitForRuntimeHookCallsToDrain(5000);
    if (!callbacksDrained) {
        LogError("runtime_hook_callbacks_not_quiescent=1; active=%u; "
                 "unload_safe=0",
                 GetActiveRuntimeHookCallCount());
    }

    {
        std::lock_guard<std::mutex> lock(g_overlayRenderMutex);
        g_backend.ReleaseAll();
    }
    {
        std::lock_guard<std::mutex> lock(g_capturedD3D12QueueMutex);
        for (CapturedD3D12Queue& captured : g_capturedD3D12Queues) {
            SafeRelease(&captured.commandQueue);
            ReleaseCapturedPresentQueues(&captured);
            captured = {};
        }
    }

    g_dxgiExportHookStatusMask.store(0, std::memory_order_release);
    g_streamlineDxgiExportHookStatusMask.store(0, std::memory_order_release);
    g_streamlineExportHookAttemptModule.store(nullptr,
                                              std::memory_order_release);
    g_dxgiFactoryMethodHookStatusMask.store(0, std::memory_order_release);
    g_dxgiSwapChainHookStatusMask.store(0, std::memory_order_release);
    g_presentColorSpaceHintSwapChain.store(nullptr, std::memory_order_release);
    g_presentColorSpaceHint.store(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
                                  std::memory_order_release);
    g_presentColorSpaceHintValid.store(0, std::memory_order_release);
    g_overlayGameWindow.store(nullptr, std::memory_order_release);
    g_prepareCb = nullptr;
    g_renderCb = nullptr;
    g_closeCb = nullptr;

    SetRuntimeHooksTeardownState(kRuntimeHooksTornDown);

    if (hooksRemoved && callbacksDrained) {
        MH_Uninitialize();
    }
}

#ifdef CMM_UNIT_TESTS
namespace testing {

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
    std::lock_guard<std::mutex> lock(g_capturedD3D12QueueMutex);
    for (CapturedD3D12Queue& captured : g_capturedD3D12Queues)
        ClearCapturedD3D12Queue(&captured);
    g_nextCapturedD3D12QueueSlot = 0;
}

// 测试入口：按真实捕获路径的选槽规则登记一条交换链；指针只作占位标记，从不解引用
// Test entry: register a swap chain through the real capture slot rule; the pointer is only an occupancy marker and is never dereferenced
void RegisterCapturedSwapChain(std::uintptr_t identity, HWND outputWindow) {
    std::lock_guard<std::mutex> lock(g_capturedD3D12QueueMutex);
    CapturedD3D12Queue* destination =
        ClaimCapturedD3D12QueueSlotLocked(identity, 0, 0, outputWindow);
    ClearCapturedD3D12Queue(destination);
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
    std::array<ID3D12CommandQueue*, kMaxPresentQueues> verified{};
    std::lock_guard<std::mutex> lock(g_capturedD3D12QueueMutex);
    for (CapturedD3D12Queue& captured : g_capturedD3D12Queues) {
        if (identity == 0 || captured.appSwapChainIdentity != identity)
            continue;
        StoreResizePresentQueuesLocked(&captured, valid, bufferCount,
                                       verified);
        return;
    }
}

// 测试入口：读取记录当前使用的队列来源
// Test entry: read which queue source a record currently uses
int CapturedPresentQueueOverride(std::uintptr_t identity) {
    std::lock_guard<std::mutex> lock(g_capturedD3D12QueueMutex);
    for (const CapturedD3D12Queue& captured : g_capturedD3D12Queues) {
        if (identity != 0 && captured.appSwapChainIdentity == identity)
            return captured.presentQueueOverrideObserved ? 1 : 0;
    }
    return -1;
}

} // namespace testing
#endif

} // namespace cmm::hook
