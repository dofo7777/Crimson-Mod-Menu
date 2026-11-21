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

template <typename T>
void SafeRelease(T** pp) {
    if (pp && *pp) {
        (*pp)->Release();
        *pp = nullptr;
    }
}

template <typename Fn>
void* FunctionToPointer(Fn fn) noexcept {
    void* ptr = nullptr;
    static_assert(sizeof(ptr) == sizeof(fn));
    std::memcpy(&ptr, &fn, sizeof(ptr));
    return ptr;
}

void* ReadVtableSlot(void* instance, std::size_t index) {
    if (!instance || !IsReadableImageMemory(instance, sizeof(void*)))
        return nullptr;
    void** vtable = *reinterpret_cast<void***>(instance);
    if (!vtable || !IsReadableImageMemory(vtable + index, sizeof(void*)))
        return nullptr;
    return vtable[index];
}

// Streamline 公开原生接口解包（对齐 CrimsonRoute TryUnwrapStreamlineNativeInterface）
using SlGetNativeInterfaceFn = std::int32_t (*)(void*, void**);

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
constexpr std::size_t kMaxCapturedQueues = 8;
constexpr std::size_t kMaxPresentQueues = 8;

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

void ReleaseCapturedPresentQueues(CapturedD3D12Queue* captured) {
    if (!captured) return;
    for (auto*& queue : captured->presentQueues) SafeRelease(&queue);
    captured->presentQueueCount = 0;
}

bool CapturedSwapChainMatches(const CapturedD3D12Queue& captured,
                              IUnknown* incoming) {
    if (!incoming) return false;
    const std::uintptr_t identity = CanonicalComIdentityToken(incoming);
    return identity != 0 &&
        (captured.appSwapChainIdentity == identity ||
         captured.nativeSwapChainIdentity == identity ||
         captured.hookSwapChainIdentity == identity);
}

std::mutex g_capturedD3D12QueueMutex;
std::array<CapturedD3D12Queue, kMaxCapturedQueues> g_capturedD3D12Queues{};
std::size_t g_nextCapturedD3D12QueueSlot = 0;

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

ID3D12CommandQueue* FindCapturedPresentQueue(IDXGISwapChain* swapChain) {
    if (!swapChain) return nullptr;
    const std::uintptr_t identity = CanonicalComIdentityToken(swapChain);
    if (identity == 0) return nullptr;
    std::unique_lock<std::mutex> lock(g_capturedD3D12QueueMutex,
                                      std::try_to_lock);
    if (!lock.owns_lock()) return nullptr;

    for (const CapturedD3D12Queue& captured : g_capturedD3D12Queues) {
        if (captured.appSwapChainIdentity == identity ||
            captured.nativeSwapChainIdentity == identity ||
            captured.hookSwapChainIdentity == identity) {
            return AcquireCapturedQueueForSwapChain(captured, swapChain);
        }
    }
    const HWND window = GetSwapChainWindow(swapChain);
    ID3D12CommandQueue* uniqueFallback = nullptr;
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

// ===== 非阻塞 Resize 状态机（对齐 CrimsonRoute PresentRendererResizeState） =====
enum class PresentRendererResizeState : std::uint8_t {
    Idle = 0,
    ReleaseForRetry,
    RebindAfterSuccess
};

bool IsRetryableResizeFailure(HRESULT result) noexcept {
    return result == DXGI_ERROR_INVALID_CALL ||
        result == DXGI_ERROR_WAS_STILL_DRAWING;
}

// ===== 全局引擎状态 =====
PresentBackend g_backend;
std::mutex g_overlayRenderMutex;
std::mutex g_factoryHookMutex;
std::mutex g_gameSwapChainHookMutex;

HMODULE g_selfModule = nullptr;
PresentFramePrepareCallback g_prepareCb;
PresentRenderCallback g_renderCb;
PresentRequestCloseCallback g_closeCb;

std::atomic<int> g_presentHookReady{0};
std::atomic<int> g_resizeInProgress{0};
std::atomic<PresentRendererResizeState> g_presentRendererResizeState{
    PresentRendererResizeState::Idle};
std::atomic<HWND> g_overlayGameWindow{nullptr};
std::atomic<ULONGLONG> g_rendererRetryAfterTick{0};
std::atomic<bool> g_firstCaptureLogged{false};

std::atomic<std::uint32_t> g_dxgiExportHookStatusMask{0};
std::atomic<std::uint32_t> g_streamlineDxgiExportHookStatusMask{0};
std::atomic<std::uint32_t> g_dxgiFactoryMethodHookStatusMask{0};
std::atomic<std::uint32_t> g_dxgiSwapChainHookStatusMask{0};
std::atomic<HRESULT> g_dxgiFactoryProbeResult{E_NOINTERFACE};

std::atomic<IDXGISwapChain*> g_presentColorSpaceHintSwapChain{nullptr};
std::atomic<int> g_presentColorSpaceHint{
    DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709};
std::atomic<int> g_presentColorSpaceHintValid{0};

thread_local bool g_insideDxgiPresentHook = false;

// ===== 函数指针与 FunctionHook 槽（对齐 CrimsonRoute） =====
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
void RenderPresentOverlay(IDXGISwapChain* swapChain, UINT flags) {
    if (!swapChain || (flags & DXGI_PRESENT_TEST) != 0 ||
        g_presentHookReady.load(std::memory_order_acquire) == 0 ||
        !IsRuntimeHooksActive() ||
        g_resizeInProgress.load(std::memory_order_acquire) != 0) {
        return;
    }

    const HWND swapChainWindow = GetSwapChainWindow(swapChain);
    if (swapChainWindow && IsWindow(swapChainWindow)) {
        HWND expected = nullptr;
        g_overlayGameWindow.compare_exchange_strong(
            expected, swapChainWindow, std::memory_order_acq_rel);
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
    if (resizeState == PresentRendererResizeState::ReleaseForRetry) {
        (void)g_backend.TryReleaseGpuResourcesWithoutWait();
        return;
    }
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
    } else if (res.recreateTarget) {
        g_rendererRetryAfterTick.store(now + 250, std::memory_order_relaxed);
    }
}

// ===== SwapChain 钩子回调（对齐 CrimsonRoute） =====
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

HRESULT STDMETHODCALLTYPE SetColorSpace1Hook(
    IDXGISwapChain3* swapChain, DXGI_COLOR_SPACE_TYPE colorSpace) {
    ScopedRuntimeHookCall hookCall;
    const DxgiSetColorSpaceFn original = g_originalSetColorSpace;
    const HRESULT result = original ? original(swapChain, colorSpace) : E_FAIL;
    if (swapChain) {
        if (SUCCEEDED(result) && IsSupportedPresentColorSpace(colorSpace)) {
            g_presentColorSpaceHintSwapChain.store(swapChain,
                                                   std::memory_order_release);
            g_presentColorSpaceHint.store(static_cast<int>(colorSpace),
                                          std::memory_order_release);
            g_presentColorSpaceHintValid.store(1, std::memory_order_release);
        } else if (FAILED(result)) {
            g_presentColorSpaceHintValid.store(
                g_presentColorSpaceHintSwapChain.load(
                    std::memory_order_acquire) == swapChain
                    ? 1
                    : 0,
                std::memory_order_release);
        } else {
            g_presentColorSpaceHintValid.store(0, std::memory_order_release);
        }
        if (SUCCEEDED(result) && g_backend.GetBoundSwapChain() == swapChain) {
            g_presentRendererResizeState.store(
                PresentRendererResizeState::RebindAfterSuccess,
                std::memory_order_release);
        }
    }
    return result;
}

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

void FinishPresentResize(bool tracked) {
    if (tracked) g_resizeInProgress.fetch_sub(1, std::memory_order_acq_rel);
}

bool TryReleasePresentRendererBeforeResize(IDXGISwapChain* swapChain) {
    std::unique_lock<std::mutex> lock(g_overlayRenderMutex, std::try_to_lock);
    if (!lock.owns_lock()) return false;
    if (!g_backend.GetBoundSwapChain() ||
        g_backend.GetBoundSwapChain() != swapChain) {
        return true;
    }
    return g_backend.TryReleaseGpuResourcesWithoutWait();
}

void CaptureResizePresentQueues(IDXGISwapChain3* swapChain, UINT bufferCount,
                                IUnknown* const* presentQueues) {
    if (!swapChain || !presentQueues || bufferCount == 0) return;
    std::array<ID3D12CommandQueue*, kMaxPresentQueues> verified{};
    bool valid = bufferCount <= verified.size();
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
            ReleaseCapturedPresentQueues(&captured);
            captured.presentQueueOverrideObserved = true;
            if (valid) {
                captured.presentQueueCount = bufferCount;
                for (UINT index = 0; index < bufferCount; ++index) {
                    captured.presentQueues[index] = verified[index];
                    verified[index] = nullptr;
                }
            }
            break;
        }
    }
    for (auto*& queue : verified) SafeRelease(&queue);
    if (matched) {
        LogInfo("resize_buffers1_present_queues=%s; requested_count=%u; "
                "captured_count=%u; fallback_to_creation_queue=0",
                valid ? "updated" : "unusable", bufferCount,
                valid ? bufferCount : 0u);
    }
}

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
bool InstallRealSwapChainHooks(IDXGISwapChain* swapChain) {
    if (!swapChain || !IsReadableImageMemory(swapChain, sizeof(void*)) ||
        !IsRuntimeHooksActive()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(g_gameSwapChainHookMutex);
    if (!IsRuntimeHooksActive()) return false;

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

    {
        std::lock_guard<std::mutex> lock(g_capturedD3D12QueueMutex);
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
            if (!destination && !captured.appSwapChain &&
                !captured.nativeSwapChain && !captured.hookSwapChain) {
                destination = &captured;
            }
        }
        if (!destination) {
            destination = &g_capturedD3D12Queues[
                g_nextCapturedD3D12QueueSlot++ % g_capturedD3D12Queues.size()];
        }
        SafeRelease(&destination->commandQueue);
        ReleaseCapturedPresentQueues(destination);
        destination->presentQueueOverrideObserved = false;
        destination->appSwapChain = swapChain;
        destination->nativeSwapChain = nativeSwapChain;
        destination->hookSwapChain = hookSwapChain;
        destination->appSwapChainIdentity = appSwapChainIdentity;
        destination->nativeSwapChainIdentity = nativeSwapChainIdentity;
        destination->hookSwapChainIdentity = hookSwapChainIdentity;
        destination->outputWindow =
            outputWindow ? outputWindow : GetSwapChainWindow(hookSwapChain);
        destination->commandQueue = queue;
        if (destination->outputWindow && IsWindow(destination->outputWindow)) {
            HWND expected = nullptr;
            g_overlayGameWindow.compare_exchange_strong(
                expected, destination->outputWindow, std::memory_order_acq_rel);
        }
        SafeRelease(&nativeSwapChain);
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

    const bool legacyInstalled = install(
        &g_createSwapChainEntryHook, ReadVtableSlot(factory, 10),
        FunctionToPointer(&CreateSwapChainHook),
        reinterpret_cast<PVOID*>(&g_originalCreateSwapChain));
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

bool InstallDxgiFactoryExportHooks() {
    HMODULE dxgi = GetModuleHandleW(L"dxgi.dll");
    if (!dxgi) dxgi = LoadLibraryW(L"dxgi.dll");
    if (!dxgi) return false;

    const FARPROC create0 = GetProcAddress(dxgi, "CreateDXGIFactory");
    const FARPROC create1 = GetProcAddress(dxgi, "CreateDXGIFactory1");
    const FARPROC create2 = GetProcAddress(dxgi, "CreateDXGIFactory2");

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

    std::uint32_t exportMask = 0;
    if (create0Installed) exportMask |= 0x01u;
    if (create1Installed) exportMask |= 0x02u;
    if (create2Installed) exportMask |= 0x04u;
    g_dxgiExportHookStatusMask.store(exportMask, std::memory_order_release);

    std::uint32_t streamlineExportMask = 0;
    if (HMODULE streamline = GetModuleHandleW(L"sl.interposer.dll")) {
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

    // 同提供者 Factory 探测：优先 Streamline，无则系统 DXGI（只探测 Factory，不创建设备或交换链）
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

DxgiPresentHookEngine& DxgiPresentHookEngine::Instance() {
    static DxgiPresentHookEngine s_instance;
    return s_instance;
}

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

void DxgiPresentHookEngine::PollLateLoadedStreamline() {
    if (!IsRuntimeHooksActive()) return;
    if (g_streamlineDxgiExportHookStatusMask.load(std::memory_order_acquire) ==
            0 &&
        GetModuleHandleW(L"sl.interposer.dll") != nullptr) {
        InstallDxgiFactoryExportHooks();
    }
}

HWND DxgiPresentHookEngine::GetCapturedGameWindow() const noexcept {
    return g_overlayGameWindow.load(std::memory_order_acquire);
}

bool DxgiPresentHookEngine::IsSwapChainHooked() const noexcept {
    return g_presentHookReady.load(std::memory_order_acquire) != 0;
}

std::uint32_t DxgiPresentHookEngine::GetDxgiExportHookMask() const noexcept {
    return g_dxgiExportHookStatusMask.load(std::memory_order_acquire);
}

std::uint32_t DxgiPresentHookEngine::GetStreamlineExportHookMask()
    const noexcept {
    return g_streamlineDxgiExportHookStatusMask.load(std::memory_order_acquire);
}

std::uint32_t DxgiPresentHookEngine::GetFactoryMethodHookMask() const noexcept {
    return g_dxgiFactoryMethodHookStatusMask.load(std::memory_order_acquire);
}

std::uint32_t DxgiPresentHookEngine::GetSwapChainHookMask() const noexcept {
    return g_dxgiSwapChainHookStatusMask.load(std::memory_order_acquire);
}

void DxgiPresentHookEngine::Stop() {
    if (GetRuntimeHooksTeardownState() != kRuntimeHooksActive) return;

    g_presentHookReady.store(0, std::memory_order_release);
    g_presentRendererResizeState.store(PresentRendererResizeState::Idle,
                                       std::memory_order_release);
    SetRuntimeHooksTeardownState(kRuntimeHooksTeardownStarted);

    // 消费者 → 提供者逆序卸载（对齐 CrimsonRoute UninstallPresentHooks）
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

} // namespace cmm::hook
