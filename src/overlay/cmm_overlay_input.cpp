// cmm_overlay_input.cpp — 覆盖层输入子系统：游戏窗口子类化、IAT/XInput 输入屏蔽、剪贴板与 IME 文本输入
// cmm_overlay_input.cpp — Overlay input subsystem: game window subclassing, IAT/XInput input suppression, clipboard & IME text input
#include "cmm_overlay_input.h"
#include "cmm_key_icons.h"
#include "cmm_alt_f4_quit.h"
#include "cmm_close_escape_guard.h"
#include "cmm_cursor_clip_tracker.h"
#include "cmm_xinput_hook_table.h"
#include "hook/cmm_function_hooks.h"
#include "../core/cmm_log.h"
#include "../mod_discovery/cmm_registry.h"
#include "crimson_mod_menu.hpp"
#include "ui/cmm_ui_controller.h"
#include "ui/cmm_ui_theme.h"

#include <MinHook.h>
#include <windowsx.h>
#include <imm.h>
#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <vector>
#include <utility>

namespace cmm {
namespace {

// 自定义 WM_APP 消息：跨线程安全同步 IME 开关、候选窗位置、光标恢复与 TSF 卸载
// Custom WM_APP messages: cross-thread-safe IME state sync, candidate-window position sync, cursor restore and TSF detach
constexpr UINT kMsgSyncImeState  = WM_APP + 0x431;
constexpr UINT kMsgSyncImePos    = WM_APP + 0x432;
constexpr UINT kMsgRestoreCursor = WM_APP + 0x433;
constexpr UINT kMsgDetachTsf     = WM_APP + 0x434;
constexpr UINT kMsgVirtualKey    = WM_APP + 0x435;
constexpr UINT kMsgImeCandidate  = WM_APP + 0x436;
constexpr UINT kMsgVirtualIme    = WM_APP + 0x437;
constexpr UINT kMsgInputMethod = WM_APP + 0x438;
constexpr UINT kMsgBrowseImeCandidate = WM_APP + 0x43A;

// 把定长宽字符串切片转成 UTF-8（自动去掉结尾 NUL）
// Convert a fixed-length wide-char slice to UTF-8 (trailing NULs stripped)
std::string WideToUtf8Slice(const wchar_t* w, int chars) {
    if (!w || chars <= 0) return {};
    const int m = WideCharToMultiByte(CP_UTF8, 0, w, chars, nullptr, 0, nullptr, nullptr);
    if (m <= 0) return {};
    std::string out(static_cast<std::size_t>(m), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, chars, out.data(), m, nullptr, nullptr);
    while (!out.empty() && out.back() == '\0') out.pop_back();
    return out;
}

// 单个宽字符转 UTF-8
// Convert a single wide char to UTF-8
std::string WideCharToUtf8(wchar_t ch) {
    if (ch == 0) return {};
    return WideToUtf8Slice(&ch, 1);
}

// 判断是否为修饰键（Shift/Ctrl/Alt/Win，左右版本都算）
// Check whether vk is a modifier key (Shift/Ctrl/Alt/Win, either side)
bool IsModifierVk(UINT vk) {
    return vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT ||
           vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL ||
           vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU ||
           vk == VK_LWIN || vk == VK_RWIN;
}

// 在输入法激活时将 VK_PROCESSKEY (0xE5) 还原为真实的虚拟键码
// Resolve VK_PROCESSKEY (0xE5) back to the real virtual-key code when an IME is active
UINT ResolveProcessKeyVk(HWND hwnd, UINT vk, LPARAM lParam) {
    if (vk != VK_PROCESSKEY) return vk;
    UINT realVk = hwnd ? ImmGetVirtualKey(hwnd) : 0;
    if (realVk == 0 || realVk == VK_PROCESSKEY) {
        // 扩展键（方向键、Ins/Del/Home/End 等）需要 0xE0 前缀才能映射到正确的虚拟键码。
        // Extended keys (arrows, Ins/Del/Home/End and so on) need the 0xE0 prefix to map to the right virtual-key code.
        const HKL layout = GetKeyboardLayout(0);
        const UINT scancode = static_cast<UINT>((lParam >> 16) & 0xFF);
        const bool extended = (lParam & (1LL << 24)) != 0;
        realVk = MapVirtualKeyExW(extended ? (scancode | 0xE000u) : scancode, MAPVK_VSC_TO_VK_EX, layout);
        if (realVk == 0) {
            realVk = MapVirtualKeyExW(scancode, MAPVK_VSC_TO_VK, layout);
        }
    }
    return (realVk != 0 && realVk != VK_PROCESSKEY) ? realVk : vk;
}

// 引入公共绑定序列化函数
// Import public binding serialization function
using crimson::SerializeBinding;

// ===== 游戏 EXE IAT 输入屏蔽（只改写主模块自身导入槽） =====
// ===== Game EXE IAT input suppression (patch only the main module's own import slots) =====
using GetRawInputDataFn   = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using GetRawInputBufferFn = UINT(WINAPI*)(PRAWINPUT, PUINT, UINT);
using GetAsyncKeyStateFn  = SHORT(WINAPI*)(int);
using GetKeyStateFn       = SHORT(WINAPI*)(int);
using GetKeyboardStateFn  = BOOL(WINAPI*)(PBYTE);
using SetCursorPosFn      = BOOL(WINAPI*)(int, int);
using GetCursorPosFn      = BOOL(WINAPI*)(LPPOINT);
using ClipCursorFn        = BOOL(WINAPI*)(const RECT*);

// 保存游戏原始的 API 指针，供 Hook 透传调用
// Saved original API pointers for transparent forwarding from the hooks
GetRawInputDataFn   g_origGetRawInputData = nullptr;
GetRawInputBufferFn g_origGetRawInputBuffer = nullptr;
GetAsyncKeyStateFn  g_origGetAsyncKeyState = nullptr;
GetKeyStateFn       g_origGetKeyState = nullptr;
GetKeyboardStateFn  g_origGetKeyboardState = nullptr;
SetCursorPosFn      g_origSetCursorPos = nullptr;
GetCursorPosFn      g_origGetCursorPos = nullptr;
ClipCursorFn        g_origClipCursor = nullptr;
XInputGetStateFn    g_origXInputGetState = nullptr;

// 菜单打开时冻结游戏读取到的鼠标屏幕坐标，避免游戏轮询 GetCursorPos 感知鼠标移动。
// Freeze the cursor position reported to the game while the menu is open so polling GetCursorPos sees no mouse motion.
std::mutex g_frozenCursorMutex;
POINT g_frozenCursorPos{};
bool g_hasFrozenCursorPos = false;

// 菜单打开时置位：所有 Hook 在此时吞掉、清零游戏收到的输入
// Set while the menu is open: all hooks swallow/zero the input the game would receive
std::atomic<bool>         g_suppressGameInput{false};
// 所有关闭后键盘入口共享释放守卫；原始状态读取绕过本模块的游戏 IAT 屏蔽。
// All post-close keyboard paths share a release guard; physical reads bypass this module's game IAT suppression.
CloseEscapeGuard g_closeEscapeGuard;
// 菜单打开期间游戏光标裁剪的保存与恢复
// Saves and restores the game's cursor clip around the menu
CursorClipTracker g_cursorClip;
// 菜单开关键（如 F5）关闭菜单后同样隔离到松开；手柄关闭键另有守卫。
// The menu toggle key (e.g. F5) is likewise isolated until release after closing; gamepad closing buttons have their own guard.
CloseEscapeGuard g_closeToggleGuard;
ClosePadGuard g_closePadGuard;
// 菜单打开时被吞掉的 Alt+F4：菜单彻底关闭后再把同一次退出序列交还游戏。
// Alt+F4 swallowed while the menu is open: the same quit sequence goes back to the game once the menu has fully closed.
AltF4QuitGuard g_altF4Quit;
// 菜单打开前游戏已收到按下的键鼠，打开期间只放行它们的释放。
// Keys and buttons the game saw pressed before the menu opened; only their releases pass while it is open.
HeldGameInput g_heldGameInput;
thread_local bool g_nativeInputBypass = false;

// 绕过自身内联输入过滤的重入守卫（同时覆盖 IAT 与内联 Hook 调用下游其他模组钩子，以及宿主物理按键采样）。
// Re-entrancy guard that bypasses our inline input filter when calling downstream hooks or sampling unfiltered physical keys.
struct NativeInputBypass {
    bool previous = std::exchange(g_nativeInputBypass, true);
    ~NativeInputBypass() { g_nativeInputBypass = previous; }
};

bool ReadPhysicalKeyDown(UINT vk) {
    if (vk == 0 || vk > 0xFF) return false;
    NativeInputBypass bypass;
    const auto read = g_origGetAsyncKeyState ? g_origGetAsyncKeyState : &::GetAsyncKeyState;
    return (read(static_cast<int>(vk)) & 0x8000) != 0;
}

bool ReadPhysicalEscapeDown() {
    return ReadPhysicalKeyDown(VK_ESCAPE);
}

// 菜单打开时判断消息是否为需交给游戏的释放；WM_INPUT 先只读预览，游戏读取时再由 IAT Hook 清零其余内容。
// While the menu is open, decide whether a message is a release the game must get; WM_INPUT is only peeked here,
// and the IAT hook zeroes everything else when the game reads it.
bool ForwardsHeldRelease(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg != WM_INPUT) return g_heldGameInput.IsHeldRelease(msg, wParam, lParam);
    alignas(RAWINPUT) std::uint8_t buffer[sizeof(RAWINPUT)]{};
    UINT size = sizeof(buffer);
    const UINT read = ::GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, buffer, &size, sizeof(RAWINPUTHEADER));
    return read != static_cast<UINT>(-1) && g_heldGameInput.HasHeldRawRelease(buffer, read);
}

// 补发 Alt+F4：带 Alt 上下文的系统键按下与抬起，交给游戏自身的退出流程处理，宿主从不自行结束进程。
// Replay Alt+F4 as an Alt-context system key down and up so the game's own quit flow handles it; the host never ends the process itself.
void ReplayAltF4ToGame(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    const auto scan = static_cast<LPARAM>(MapVirtualKeyW(VK_F4, MAPVK_VK_TO_VSC)) << 16;
    // bit 29 标记 Alt 上下文；抬起消息另置 bit 30（先前按下）与 bit 31（状态转换）。
    // Bit 29 marks the Alt context; the key-up message also sets bit 30 (previously down) and bit 31 (transition).
    constexpr auto context = static_cast<LPARAM>(std::uintptr_t{1} << 29);
    PostMessageW(hwnd, WM_SYSKEYDOWN, VK_F4, 1 | scan | context);
    PostMessageW(hwnd, WM_SYSKEYUP, VK_F4, 1 | scan | context |
        static_cast<LPARAM>(std::uintptr_t{1} << 30) | static_cast<LPARAM>(std::uintptr_t{1} << 31));
}

// 内联 XInput 钩子（拦截所有 xinput1_4 / xinput1_3 / xinput9_1_0 动态调用与 XInputGetStateEx）
// Inline XInput hooks (intercept dynamic calls to xinput1_4 / xinput1_3 / xinput9_1_0 and XInputGetStateEx)
struct XInputModuleHook {
    // 被 Hook 的 xinput 模块句柄
    // Handle of the hooked xinput module
    HMODULE mod = nullptr;
    // 在 kXInputDlls 中的下标：决定本模块专用的 Detour 与跳板槽
    // Index in kXInputDlls: selects this module's own detours and trampoline slot
    std::size_t slot = 0;
    // 卸载时在途调用未排空：Hook 已禁用但不移除，跳板保持分配
    // In-flight calls did not drain on uninstall: the hook is disabled but not removed, its trampoline stays allocated
    bool retired = false;
    cmm::hook::FunctionHook stateHook{};
    cmm::hook::FunctionHook stateExHook{};
    XInputGetStateFn origState = nullptr;
    XInputGetStateFn origStateEx = nullptr;
};
// 游戏可能动态加载的全部 xinput DLL 名；下标即跳板表槽位
// All xinput DLL names the game may load dynamically; the index is the trampoline-table slot
constexpr const wchar_t* kXInputDlls[] = {
    L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll", L"xinputuap.dll"
};
static_assert(std::size(kXInputDlls) == XInputTrampolineTable::kSlots);
// 保护 g_xinputModuleHooks 的互斥锁与已安装模块列表（只用于安装/卸载，Hook 调用路径不取此锁）
// Mutex guarding g_xinputModuleHooks plus the list of hooked modules (install/uninstall only; the hook call path never takes it)
std::mutex g_xinputHookMutex;
std::vector<XInputModuleHook> g_xinputModuleHooks;
// 已尝试安装过内联钩子的模块句柄快照，避免打开菜单时每帧加锁检查
// Snapshot of module handles already processed for inline hooks so open-menu frames avoid locking every frame
std::array<std::atomic<HMODULE>, XInputTrampolineTable::kSlots> g_xinputObservedHandles{};
// 逐模块跳板与在途计数；未连接槽的降频轮询门
// Per-module trampolines with in-flight counting; poll gate for disconnected slots
XInputTrampolineTable g_xinputTrampolines;
XInputDisconnectedPollGate g_xinputPollGate;
// 卸载时等待在途跳板调用的上限
// Upper bound for waiting on in-flight trampoline calls during uninstall
constexpr DWORD kXInputHookDrainTimeoutMs = 500;
#ifdef CMM_UNIT_TESTS
std::atomic<XInputGetStateFn> g_testXInputReader{nullptr};
#endif

// 内联 Hook：只转发到本模块（Slot）自己的跳板，菜单打开时清零手柄状态
// Inline hook: forwards only to this module's (Slot) own trampoline and zeroes the gamepad state while the menu is open
template <std::size_t Slot, bool Ex>
DWORD WINAPI HookXInputGetStateInline(DWORD dwUserIndex, XINPUT_STATE* pState) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    DWORD res = ERROR_DEVICE_NOT_CONNECTED;
    // 无原函数时报告设备未连接
    // Report "device not connected" when no original function exists
    if (!g_xinputTrampolines.CallSlot(Slot, Ex, dwUserIndex, pState, &res)) return ERROR_DEVICE_NOT_CONNECTED;
    // 成功读取后清空 Gamepad，使游戏收不到任何手柄输入
    // Zero Gamepad after a successful read so the game receives no gamepad input
    if (res == ERROR_SUCCESS && pState && g_suppressGameInput.load(std::memory_order_acquire)) {
        std::memset(&pState->Gamepad, 0, sizeof(pState->Gamepad));
    } else if (res == ERROR_SUCCESS && pState) {
        g_closePadGuard.Filter(dwUserIndex, pState->Gamepad);
    }
    return res;
}

// 每个槽一对 Detour：XInputGetState 与 XInputGetStateEx（导出序号 100）
// One detour pair per slot: XInputGetState and XInputGetStateEx (export ordinal 100)
constexpr XInputGetStateFn kXInputStateDetours[XInputTrampolineTable::kSlots] = {
    &HookXInputGetStateInline<0, false>, &HookXInputGetStateInline<1, false>,
    &HookXInputGetStateInline<2, false>, &HookXInputGetStateInline<3, false>,
};
constexpr XInputGetStateFn kXInputStateExDetours[XInputTrampolineTable::kSlots] = {
    &HookXInputGetStateInline<0, true>, &HookXInputGetStateInline<1, true>,
    &HookXInputGetStateInline<2, true>, &HookXInputGetStateInline<3, true>,
};

// 枚举并钩住进程中已加载的所有 XInput DLL
// Enumerate and hook every XInput DLL already loaded in the process
void InstallXInputInlineHooks() {
    std::lock_guard<std::mutex> lock(g_xinputHookMutex);
    for (std::size_t slot = 0; slot < std::size(kXInputDlls); ++slot) {
        const wchar_t* dllName = kXInputDlls[slot];
        HMODULE mod = GetModuleHandleW(dllName);
        // 未加载则跳过
        // Skip when not loaded
        if (!mod) continue;
        // 下面检查是否重复安装（同一模块或同一槽只装一次）
        // Duplicate-install check below (one install per module and per slot)
        bool already = false;
        for (const auto& h : g_xinputModuleHooks) {
            if (h.mod == mod || h.slot == slot) { already = true; break; }
        }
        if (already) continue;

        XInputModuleHook entry{};
        entry.mod = mod;
        entry.slot = slot;
        void* pState = reinterpret_cast<void*>(GetProcAddress(mod, "XInputGetState"));
        // XInputGetStateEx 以序号 100 导出
        // XInputGetStateEx is exported as ordinal 100
        void* pStateEx = reinterpret_cast<void*>(GetProcAddress(mod, reinterpret_cast<LPCSTR>(100)));
        std::vector<cmm::hook::FunctionHookRequest> reqs;
        if (pState) {
            reqs.push_back({ &entry.stateHook, pState, reinterpret_cast<void*>(kXInputStateDetours[slot]),
                             reinterpret_cast<PVOID*>(&entry.origState) });
        }
        if (pStateEx && pStateEx != pState) {
            reqs.push_back({ &entry.stateExHook, pStateEx, reinterpret_cast<void*>(kXInputStateExDetours[slot]),
                             reinterpret_cast<PVOID*>(&entry.origStateEx) });
        }
        if (!reqs.empty() && cmm::hook::InstallFunctionHooks(reqs)) {
            g_xinputModuleHooks.push_back(entry);
            g_xinputTrampolines.Publish(slot, entry.origState, entry.origStateEx);
            cmm::LogInfo("Installed XInput inline hooks on %ls (state=%d, stateEx=%d)",
                         dllName, pState != nullptr ? 1 : 0, (pStateEx && pStateEx != pState) ? 1 : 0);
        }
        // 无论安装成功与否都记录该模块句柄，避免失败槽位在后续轮询中重复触发 MinHook 扫描
        // Record the module handle regardless of install outcome so a failing slot never retries MinHook scans repeatedly
        g_xinputObservedHandles[slot].store(mod, std::memory_order_release);
    }
}

// 移除所有 XInput 内联 Hook：先禁用、撤下跳板、等待在途调用排空，再移除（释放跳板）
// Remove all XInput inline hooks: disable, withdraw the trampolines, wait for in-flight calls to drain, then remove (freeing the trampolines)
void UninstallXInputInlineHooks() {
    std::lock_guard<std::mutex> lock(g_xinputHookMutex);
    std::vector<cmm::hook::FunctionHook*> toRemove;
    for (auto& h : g_xinputModuleHooks) {
        if (h.retired) continue;
        if (h.stateHook.installed) toRemove.push_back(&h.stateHook);
        if (h.stateExHook.installed) toRemove.push_back(&h.stateExHook);
    }
    if (!toRemove.empty() && !cmm::hook::DisableFunctionHooks(toRemove)) {
        // 禁用失败时 Hook 仍会被调用，保留跳板让游戏继续读到手柄
        // When disabling fails the hooks are still being called; keep the trampolines so the game still reads its pads
        cmm::LogWarn("xinput_hook_disable_failed=1; hooks_kept=1");
        return;
    }
    g_xinputTrampolines.ClearAll();
    if (!g_xinputTrampolines.WaitForCallsToDrain(kXInputHookDrainTimeoutMs)) {
        // 仍有调用在使用跳板：不移除已禁用的 Hook，跳板保持分配（少量内存泄漏，换取不执行已释放代码）
        // A call is still using a trampoline: keep the disabled hooks so their trampolines stay allocated (a small leak instead of running freed code)
        cmm::LogWarn("xinput_hook_calls_not_drained=1; active=%u; trampolines_retained=1",
                     g_xinputTrampolines.InFlightCalls());
        for (auto& h : g_xinputModuleHooks) h.retired = true;
        return;
    }
    if (!toRemove.empty() && !cmm::hook::RemoveFunctionHooks(toRemove)) return;
    std::erase_if(g_xinputModuleHooks, [](const XInputModuleHook& h) { return !h.retired; });
    for (auto& observed : g_xinputObservedHandles) observed.store(nullptr, std::memory_order_release);
}

// 读取真实手柄状态（绕过我们自己的 Hook，供菜单内部使用）；未连接的槽每秒只重试一次
// Read the real gamepad state, bypassing our own hooks (for the menu itself); disconnected slots are retried once per second
DWORD ReadXInputStateBypass(DWORD userIndex, XINPUT_STATE* outState) {
#ifdef CMM_UNIT_TESTS
    if (const XInputGetStateFn reader = g_testXInputReader.load(std::memory_order_acquire)) return reader(userIndex, outState);
#endif
    const ULONGLONG now = GetTickCount64();
    if (!g_xinputPollGate.ShouldPoll(userIndex, now)) return ERROR_DEVICE_NOT_CONNECTED;
    DWORD res = ERROR_DEVICE_NOT_CONNECTED;
    // 跳板在锁外调用，不阻塞游戏自己的 XInput 调用
    // The trampoline is called outside the lock, so the game's own XInput calls are never blocked
    if (!g_xinputTrampolines.CallFirstState(userIndex, outState, &res)) res = ::XInputGetState(userIndex, outState);
    g_xinputPollGate.Record(userIndex, res, now);
    return res;
}

// 记录一个被改写的 IAT 槽：槽地址、Hook 入口、原始函数
// One patched IAT slot: slot address, hook entry, original function
struct IatPatchSlot {
    void** slot = nullptr;
    void*  hook = nullptr;
    void*  original = nullptr;
};

// IAT 补丁表及其保护互斥锁
// IAT patch table and its guarding mutex
std::mutex                g_iatMutex;
std::vector<IatPatchSlot> g_iatSlots;

// GetRawInputData 的 IAT Hook：菜单打开时清零原始鼠标、键盘、HID 输入
// IAT hook of GetRawInputData: zero raw mouse, keyboard and HID input while the menu is open
UINT WINAPI HookGetRawInputData(HRAWINPUT hRawInput, UINT uiCommand, LPVOID pData, PUINT pcbSize, UINT cbSizeHeader) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    NativeInputBypass bypass;
    if (!g_origGetRawInputData) return static_cast<UINT>(-1);
    const UINT res = g_origGetRawInputData(hRawInput, uiCommand, pData, pcbSize, cbSizeHeader);
    if (res != static_cast<UINT>(-1) && uiCommand == RID_INPUT && pData) {
        // 菜单打开时只放行游戏已见按下的释放；关闭后先过关闭键守卫，再记录游戏实际收到的按下。
        // While open, only releases of presses the game saw pass; after closing, the closing-key guards run first,
        // then the presses the game actually received are recorded.
        if (g_suppressGameInput.load(std::memory_order_acquire)) {
            g_heldGameInput.FilterSuppressedRaw(pData, res);
        } else {
            const ULONGLONG now = GetTickCount64();
            g_closeEscapeGuard.FilterRawPacket(pData, res, false, now, ReadPhysicalEscapeDown());
            g_closeToggleGuard.FilterRawPacket(pData, res, false, now, ReadPhysicalKeyDown(g_closeToggleGuard.Key()));
            g_heldGameInput.ObserveRaw(pData, res);
        }
    }
    return res;
}

// 缓冲读取保持混合鼠标、键盘和 HID 记录；关闭后只中和关闭用的 Esc 周期。
// Buffered reads preserve mixed mouse, keyboard and HID records; after closing only the closing Esc cycle is neutralized.
UINT WINAPI HookGetRawInputBuffer(PRAWINPUT pData, PUINT pcbSize, UINT cbSizeHeader) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    NativeInputBypass bypass;
    if (!g_origGetRawInputBuffer) return static_cast<UINT>(-1);
    const UINT capacity = pcbSize ? *pcbSize : 0;
    const UINT res = g_origGetRawInputBuffer(pData, pcbSize, cbSizeHeader);
    if (g_suppressGameInput.load(std::memory_order_acquire))
        return g_heldGameInput.FilterSuppressedRawBuffer(pData, capacity, res);
    const ULONGLONG now = GetTickCount64();
    UINT count = g_closeEscapeGuard.FilterRawBuffer(pData, capacity, res, false, now, ReadPhysicalEscapeDown());
    count = g_closeToggleGuard.FilterRawBuffer(pData, capacity, count, false, now, ReadPhysicalKeyDown(g_closeToggleGuard.Key()));
    g_heldGameInput.ObserveRawBuffer(pData, capacity, count);
    return count;
}

// 读取真实状态以消耗旧按下位，再应用菜单屏蔽和关闭键释放守卫。
// Read real state to consume the old press bit, then apply menu suppression and the closing-key release guard.
SHORT WINAPI HookGetAsyncKeyState(int vKey) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    NativeInputBypass bypass;
    // 先读全局屏蔽再读守卫；关闭发布 false 前已 Arm，不能在两者之间漏掉一次查询。
    // Read global suppression before the guard; closure arms before publishing false, leaving no query gap between the two.
    const bool suppressAll = g_suppressGameInput.load(std::memory_order_acquire);
    const SHORT state = g_origGetAsyncKeyState ? g_origGetAsyncKeyState(vKey) : ::GetAsyncKeyState(vKey);
    const bool escape = vKey == VK_ESCAPE && g_closeEscapeGuard.SuppressState(GetTickCount64(), (state & 0x8000) != 0);
    const bool toggle = vKey != VK_ESCAPE && static_cast<UINT>(vKey) == g_closeToggleGuard.Key() &&
        g_closeToggleGuard.SuppressState(GetTickCount64(), (state & 0x8000) != 0);
    if (suppressAll) return 0;
    return escape || toggle ? 0 : state;
}

// GetKeyState 的队列状态不能用于判定物理释放，必须另外读取绕过 Hook 的异步状态。
// GetKeyState reports queued state, so physical release requires a separate asynchronous read that bypasses the hook.
SHORT WINAPI HookGetKeyState(int nVirtKey) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    NativeInputBypass bypass;
    if (g_suppressGameInput.load(std::memory_order_acquire)) return 0;
    if (nVirtKey == VK_ESCAPE && g_closeEscapeGuard.SuppressQueuedState(GetTickCount64(), ReadPhysicalEscapeDown())) return 0;
    if (nVirtKey != VK_ESCAPE && static_cast<UINT>(nVirtKey) == g_closeToggleGuard.Key() &&
        g_closeToggleGuard.SuppressQueuedState(GetTickCount64(), ReadPhysicalKeyDown(static_cast<UINT>(nVirtKey)))) return 0;
    return g_origGetKeyState ? g_origGetKeyState(nVirtKey) : ::GetKeyState(nVirtKey);
}

// 整张键盘状态表与逐键查询使用同一个隔离状态，防止绕过关闭 Esc 的屏蔽。
// The full keyboard-state table shares the per-key isolation state so it cannot bypass closing-Esc suppression.
BOOL WINAPI HookGetKeyboardState(PBYTE keys) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    NativeInputBypass bypass;
    const BOOL result = g_origGetKeyboardState ? g_origGetKeyboardState(keys) : ::GetKeyboardState(keys);
    if (result) {
        const ULONGLONG now = GetTickCount64();
        g_closeEscapeGuard.FilterKeyboardState(keys, g_suppressGameInput.load(std::memory_order_acquire),
                                               now, ReadPhysicalEscapeDown());
        g_closeToggleGuard.FilterKeyboardState(keys, false, now, ReadPhysicalKeyDown(g_closeToggleGuard.Key()));
    }
    return result;
}

// 菜单打开时吞掉游戏对光标位置的设置并假装成功
// Swallow the game's SetCursorPos and pretend success while the menu is open
BOOL WINAPI HookSetCursorPos(int X, int Y) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    NativeInputBypass bypass;
    if (g_suppressGameInput.load(std::memory_order_acquire)) return TRUE;
    return g_origSetCursorPos ? g_origSetCursorPos(X, Y) : ::SetCursorPos(X, Y);
}

// 菜单打开时冻结游戏通过 GetCursorPos 读取的坐标，不让游戏收到鼠标移动。
// Freeze GetCursorPos while the menu is open so the game receives no mouse movement.
BOOL WINAPI HookGetCursorPos(LPPOINT lpPoint) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    NativeInputBypass bypass;
    if (g_suppressGameInput.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(g_frozenCursorMutex);
        if (lpPoint && g_hasFrozenCursorPos) {
            *lpPoint = g_frozenCursorPos;
            return TRUE;
        }
    }
    const BOOL ok = g_origGetCursorPos ? g_origGetCursorPos(lpPoint) : ::GetCursorPos(lpPoint);
    if (ok && lpPoint && !g_suppressGameInput.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(g_frozenCursorMutex);
        g_frozenCursorPos = *lpPoint;
        g_hasFrozenCursorPos = true;
    }
    return ok;
}

// 菜单打开时阻止游戏把光标重新裁剪到游戏窗口；记录游戏最近要求的裁剪，关闭菜单时恢复
// Block the game from re-clipping the cursor to its window while the menu is open; record the game's latest requested clip and restore it on close
BOOL WINAPI HookClipCursor(const RECT* lpRect) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    NativeInputBypass bypass;
    return g_cursorClip.OnGameClip(lpRect, g_suppressGameInput.load(std::memory_order_acquire), [](const RECT* rect) {
        return g_origClipCursor ? g_origClipCursor(rect) : ::ClipCursor(rect);
    });
}

// IAT 版 XInputGetState Hook：成功读取后清零手柄状态
// IAT-version XInputGetState hook: zero the gamepad state after a successful read
DWORD WINAPI HookXInputGetState(DWORD dwUserIndex, XINPUT_STATE* pState) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    if (!g_origXInputGetState) return ERROR_DEVICE_NOT_CONNECTED;
    const DWORD res = g_origXInputGetState(dwUserIndex, pState);
    if (res == ERROR_SUCCESS && pState && g_suppressGameInput.load(std::memory_order_acquire)) {
        std::memset(&pState->Gamepad, 0, sizeof(pState->Gamepad));
    } else if (res == ERROR_SUCCESS && pState) {
        g_closePadGuard.Filter(dwUserIndex, pState->Gamepad);
    }
    return res;
}

// 内联钩子覆盖其他 DLL 与动态解析入口；宿主直接调用系统 API 时绕过游戏输入过滤。
// Inline hooks cover other DLLs and dynamically resolved calls; direct host calls bypass game-input filtering.
std::mutex g_nativeHookMutex;
std::atomic<bool> g_nativeHooksAccepting{false};
std::atomic<unsigned> g_nativeHookCalls{0};
std::uintptr_t g_inputHostBegin = 0, g_inputHostEnd = 0;

struct NativeInputCall {
    cmm::hook::ScopedRuntimeHookCall runtime;
    NativeInputCall() { g_nativeHookCalls.fetch_add(1); }
    ~NativeInputCall() { g_nativeHookCalls.fetch_sub(1); }
};

template<auto Filter, class R, class... Args>
struct NativeInputHook {
    using Fn = R(WINAPI*)(Args...);
    static inline cmm::hook::FunctionHook hook;
    static inline Fn target = nullptr, trampoline = nullptr;
    static R WINAPI Detour(Args... args) {
        NativeInputCall call;
        const auto caller = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
        const bool accepting = g_nativeHooksAccepting.load();
        if (!accepting || g_nativeInputBypass || (caller >= g_inputHostBegin && caller < g_inputHostEnd)) {
            NativeInputBypass bypass;
            return (accepting ? trampoline : target)(args...);
        }
        NativeInputBypass bypass;
        return Filter(args...);
    }
    static cmm::hook::FunctionHookRequest Request(HMODULE user32, const char* name, Fn& original) {
        target = reinterpret_cast<Fn>(GetProcAddress(user32, name));
        if (!original) original = target;
        return {&hook, reinterpret_cast<void*>(target), reinterpret_cast<void*>(&Detour), reinterpret_cast<void**>(&trampoline)};
    }
};
using NativeRawData = NativeInputHook<&HookGetRawInputData, UINT, HRAWINPUT, UINT, LPVOID, PUINT, UINT>;
using NativeRawBuffer = NativeInputHook<&HookGetRawInputBuffer, UINT, PRAWINPUT, PUINT, UINT>;
using NativeAsyncKey = NativeInputHook<&HookGetAsyncKeyState, SHORT, int>;
using NativeKey = NativeInputHook<&HookGetKeyState, SHORT, int>;
using NativeKeyboard = NativeInputHook<&HookGetKeyboardState, BOOL, PBYTE>;
using NativeCursor = NativeInputHook<&HookSetCursorPos, BOOL, int, int>;
using NativeClip = NativeInputHook<&HookClipCursor, BOOL, const RECT*>;

std::vector<cmm::hook::FunctionHook*> NativeInputHooks() {
    return {&NativeRawData::hook, &NativeRawBuffer::hook, &NativeAsyncKey::hook, &NativeKey::hook,
            &NativeKeyboard::hook, &NativeCursor::hook, &NativeClip::hook};
}
void InstallNativeInputHooks() {
    std::lock_guard lock(g_nativeHookMutex);
    for (const auto* hook : NativeInputHooks()) if (hook->installed) return;
    HMODULE host = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&InstallNativeInputHooks), &host)) return;
    const auto* base = reinterpret_cast<const std::uint8_t*>(host);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    g_inputHostBegin = reinterpret_cast<std::uintptr_t>(base);
    g_inputHostEnd = g_inputHostBegin + nt->OptionalHeader.SizeOfImage;
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;
    const std::vector<cmm::hook::FunctionHookRequest> requests{
        NativeRawData::Request(user32, "GetRawInputData", g_origGetRawInputData),
        NativeRawBuffer::Request(user32, "GetRawInputBuffer", g_origGetRawInputBuffer),
        NativeAsyncKey::Request(user32, "GetAsyncKeyState", g_origGetAsyncKeyState),
        NativeKey::Request(user32, "GetKeyState", g_origGetKeyState),
        NativeKeyboard::Request(user32, "GetKeyboardState", g_origGetKeyboardState),
        NativeCursor::Request(user32, "SetCursorPos", g_origSetCursorPos),
        NativeClip::Request(user32, "ClipCursor", g_origClipCursor)};
    g_nativeHooksAccepting.store(true);
    if (!cmm::hook::InstallFunctionHooks(requests)) {
        const auto hooks = NativeInputHooks();
        const bool retained = std::any_of(hooks.begin(), hooks.end(), [](const auto* hook) { return hook->installed; });
        g_nativeHooksAccepting.store(retained);
        cmm::LogWarn("Native keyboard and mouse hook installation failed");
    }
}
void UninstallNativeInputHooks() {
    std::lock_guard lock(g_nativeHookMutex);
    auto hooks = NativeInputHooks();
    std::erase_if(hooks, [](const auto* hook) { return !hook->installed; });
    if (hooks.empty()) return;
    if (!cmm::hook::DisableFunctionHooks(hooks)) return;
    // 先撤下入口再停止使用跳板；迟到调用改走已恢复的系统入口。
    // Disable entries before withdrawing trampolines; late calls use the restored system entry.
    g_nativeHooksAccepting.store(false);
    const auto start = GetTickCount64();
    while (g_nativeHookCalls.load() && GetTickCount64() - start < 500) Sleep(1);
    if (g_nativeHookCalls.load()) {
        cmm::LogWarn("native_input_calls_not_drained=1; trampolines_retained=1");
        return;
    }
    cmm::hook::RemoveFunctionHooks(hooks);
}

// 仅替换游戏 EXE 自己的 IAT 槽，使用 std::atomic_ref 原子替换并校验原值（对齐 CrimsonRoute PatchManualRouteInputImport）
// Patch only the game EXE's own IAT slot, atomically swap via std::atomic_ref with original-value validation (aligned with CrimsonRoute PatchManualRouteInputImport)
bool PatchIatSlot(void** slot, void* hook, void* original) {
    if (!slot || !hook || !original) return false;
    for (const auto& existing : g_iatSlots) {
        // 已补丁过
        // Already patched
        if (existing.slot == slot) return true;
    }
    std::atomic_ref<void*> importSlot(slot[0]);
    // 别人已换成我们的 Hook
    // Already points at our hook
    if (importSlot.load(std::memory_order_acquire) == hook) return true;
    // 原值不符，放弃本次补丁
    // Unexpected original value, abort this patch
    if (importSlot.load(std::memory_order_acquire) != original) return false;
    DWORD oldProt = 0;
    // 改为可写，便于写入新跳转
    // Make the slot writable so the new jump can be stored
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) return false;
    if (importSlot.load(std::memory_order_acquire) != original) {
        // 防止保护期间被别处改写：再次校验原值
        // Re-check under the write lock to avoid races
        DWORD ignored = 0;
        VirtualProtect(slot, sizeof(void*), oldProt, &ignored);
        return false;
    }
    importSlot.store(hook, std::memory_order_release);
    DWORD ignored = 0;
    if (!VirtualProtect(slot, sizeof(void*), oldProt, &ignored)) {
        // 恢复保护失败时回滚为原函数
        // Roll back to the original function if re-protecting failed
        importSlot.store(original, std::memory_order_release);
        VirtualProtect(slot, sizeof(void*), oldProt, &ignored);
        return false;
    }
    // 刷新指令缓存，让新跳转立即生效
    // Flush the instruction cache so the new jump takes effect immediately
    FlushInstructionCache(GetCurrentProcess(), slot, sizeof(void*));
    g_iatSlots.push_back({ slot, hook, original });
    return true;
}

} // namespace

// 模组读取与菜单内部共享同一套未屏蔽物理按键入口。
// Mod reads share the menu's unfiltered physical key entry point.
int OverlayInput::ReadKeyDown(std::uint32_t virtualKey) {
    return ReadPhysicalKeyDown(virtualKey) ? 1 : 0;
}

// 手柄采样复用宿主跳板生命周期与断连降频；失败时返回清零的状态。
// Gamepad reads reuse host trampoline lifetime handling and disconnected polling limits; failures return a cleared state.
int OverlayInput::ReadGamepad(std::uint32_t index, CrimsonGamepadState* state) {
    if (!state || state->struct_size != sizeof(*state)) return 0;
    *state = {};
    state->struct_size = sizeof(*state);
    if (index >= XUSER_MAX_COUNT) return 0;
    NativeInputBypass bypass;
    XINPUT_STATE physical{};
    if (ReadXInputStateBypass(index, &physical) != ERROR_SUCCESS) return 0;
    state->packet = physical.dwPacketNumber;
    state->buttons = physical.Gamepad.wButtons;
    state->left_trigger = physical.Gamepad.bLeftTrigger;
    state->right_trigger = physical.Gamepad.bRightTrigger;
    state->left_x = physical.Gamepad.sThumbLX;
    state->left_y = physical.Gamepad.sThumbLY;
    state->right_x = physical.Gamepad.sThumbRX;
    state->right_y = physical.Gamepad.sThumbRY;
    return 1;
}

// 单例访问
// Singleton access
OverlayInput& OverlayInput::Instance() {
    static auto* s_instance = new OverlayInput;
    return *s_instance;
}

// 读取系统剪贴板中的 Unicode 文本并转为 UTF-8
// Read CF_UNICODETEXT from the system clipboard and convert it to UTF-8
std::string OverlayInput::ReadClipboardUtf8(HWND owner) {
    if (!OpenClipboard(owner)) return {};
    std::string out;
    if (HANDLE hData = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* w = static_cast<const wchar_t*>(GlobalLock(hData))) {
            const auto count = GlobalSize(hData) / sizeof(wchar_t);
            const auto end = std::find(w, w + count, L'\0');
            out = WideToUtf8Slice(w, static_cast<int>(end - w));
            GlobalUnlock(hData);
        }
    }
    CloseClipboard();
    return out;
}

// 把 UTF-8 文本写入系统剪贴板（CF_UNICODETEXT）
// Write UTF-8 text to the system clipboard (CF_UNICODETEXT)
bool OverlayInput::WriteClipboardUtf8(HWND owner, const std::string& utf8) {
    std::string windowsText;
    for (std::size_t i = 0; i < utf8.size(); ++i) {
        if (utf8[i] == '\n' && (i == 0 || utf8[i - 1] != '\r')) windowsText += '\r';
        windowsText += utf8[i];
    }
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, windowsText.data(), static_cast<int>(windowsText.size()), nullptr, 0);
    if (n <= 0) return false;
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, static_cast<SIZE_T>(n + 1) * sizeof(wchar_t));
    if (!memory) return false;
    auto* dst = static_cast<wchar_t*>(GlobalLock(memory));
    if (!dst) { GlobalFree(memory); return false; }
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, windowsText.data(), static_cast<int>(windowsText.size()), dst, n);
    dst[n] = L'\0';
    GlobalUnlock(memory);
    if (!OpenClipboard(owner)) { GlobalFree(memory); return false; }
    const bool copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory);
    CloseClipboard();
    if (!copied) GlobalFree(memory);
    return copied;
}

// 解析游戏 EXE 的 PE 导入表，把输入相关 API 的 IAT 槽换成我们的 Hook
// Parse the game EXE's PE import table and swap input-related IAT slots to our hooks
void OverlayInput::InstallGameInputSuppression() {
    std::lock_guard<std::mutex> lock(g_iatMutex);
    InstallNativeInputHooks();
    InstallXInputInlineHooks();
    // 幂等：已安装则直接返回
    // Idempotent: return immediately if already installed
    if (!g_iatSlots.empty()) return;

    HMODULE exe = GetModuleHandleW(nullptr);
    if (!exe) return;
    auto* base = reinterpret_cast<std::uint8_t*>(exe);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    // 非法 DOS 头直接放弃
    // Invalid DOS header: give up
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) return;
    const std::size_t ntOffset = static_cast<std::size_t>(dos->e_lfanew);
    // e_lfanew 上限 16MB，防御越界
    // Sanity cap of 16MB on e_lfanew against out-of-bounds access
    if (ntOffset > 16u * 1024u * 1024u) return;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + ntOffset);
    // 仅支持 PE32+（64 位）
    // PE32+ (64-bit) only
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return;
    const std::size_t imageSize = nt->OptionalHeader.SizeOfImage;
    // 镜像比 NT 头还小则防御越界
    // Guard against OOB when the image is smaller than the NT headers
    if (imageSize < ntOffset + sizeof(*nt)) return;

    // 校验 [offset, offset+length) 是否完整落在镜像范围内
    // Check that [offset, offset+length) lies fully inside the image
    const auto rangeInsideImage = [imageSize](std::size_t offset, std::size_t length) {
        return offset <= imageSize && length <= imageSize - offset;
    };
    // RVA 版范围校验（先防 64->32 截断，再查范围）
    // RVA bounds check (guard against 64->32 truncation, then range check)
    const auto rvaInsideImage = [&](std::uint64_t rva, std::size_t length) {
        return rva <= std::numeric_limits<std::size_t>::max() &&
            rangeInsideImage(static_cast<std::size_t>(rva), length);
    };
    // 取 RVA 处的有界 C 字符串：必须在镜像内遇到 NUL
    // Bounded C-string at an RVA: must hit a NUL inside the image
    const auto boundedCString = [&](std::uint64_t rva) -> const char* {
        if (!rvaInsideImage(rva, 1)) return nullptr;
        const std::size_t offset = static_cast<std::size_t>(rva);
        const char* text = reinterpret_cast<const char*>(base + offset);
        return std::memchr(text, '\0', imageSize - offset) ? text : nullptr;
    };

    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress == 0 || dir.Size < sizeof(IMAGE_IMPORT_DESCRIPTOR) ||
        !rvaInsideImage(dir.VirtualAddress, dir.Size)) {
        // 无导入表或导入表越界
        // No import table, or the import table is out of bounds
        return;
    }

    auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
    const std::size_t descriptorCount = dir.Size / sizeof(IMAGE_IMPORT_DESCRIPTOR);
    for (std::size_t descriptorIndex = 0; descriptorIndex < descriptorCount; ++descriptorIndex, ++desc) {
        // 导入描述符数组以全零项结尾
        // The descriptor array ends with an all-zero entry
        if (desc->Name == 0) break;
        const char* importedModuleName = boundedCString(desc->Name);
        if (!importedModuleName || !desc->OriginalFirstThunk || !desc->FirstThunk ||
            !rvaInsideImage(desc->OriginalFirstThunk, sizeof(IMAGE_THUNK_DATA64)) ||
            !rvaInsideImage(desc->FirstThunk, sizeof(IMAGE_THUNK_DATA64))) {
            continue;
        }
        const std::size_t nameOffset = desc->OriginalFirstThunk;
        const std::size_t importOffset = desc->FirstThunk;
        // thunk 数量受命名表与 IAT 两侧剩余空间的较小值限制
        // Thunk count is capped by the smaller remaining space on the name and IAT sides
        const std::size_t maximumThunks = std::min(
            (imageSize - nameOffset) / sizeof(IMAGE_THUNK_DATA64),
            (imageSize - importOffset) / sizeof(IMAGE_THUNK_DATA64));
        auto* names = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + nameOffset);
        auto* imports = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + importOffset);
        for (std::size_t thunkIndex = 0; thunkIndex < maximumThunks; ++thunkIndex, ++names, ++imports) {
            // thunk 数组以 0 结尾
            // The thunk array ends with a 0 entry
            if (names->u1.AddressOfData == 0) break;
            // 按序号导入的不处理
            // Skip ordinal-based imports
            if (IMAGE_SNAP_BY_ORDINAL64(names->u1.Ordinal)) continue;
            const std::uint64_t nameRva = names->u1.AddressOfData;
            // Hint/Name 表至少要有 WORD + NUL 的空间
            // The Hint/Name entry needs room for at least a WORD + NUL
            if (!rvaInsideImage(nameRva, sizeof(WORD) + 1)) continue;
            // 跳过 2 字节 Hint，取函数名字符串
            // Skip the 2-byte Hint and take the function-name string
            const char* fnName = boundedCString(nameRva + offsetof(IMAGE_IMPORT_BY_NAME, Name));
            if (!fnName) continue;
            auto** slot = reinterpret_cast<void**>(&imports->u1.Function);

            // 按函数名匹配要屏蔽的输入 API，逐个改写其 IAT 槽
            // Match input APIs by name and patch their IAT slots one by one
            if (std::strcmp(fnName, "GetRawInputData") == 0) {
                // 首次遇到时保存原始函数指针（若已被换成我们的 Hook 则跳过）
                // Save the original pointer on first encounter (skip if it already is our hook)
                if (!g_origGetRawInputData && *slot != reinterpret_cast<void*>(&HookGetRawInputData))
                    std::memcpy(&g_origGetRawInputData, slot, sizeof(void*));
                if (g_origGetRawInputData)
                    PatchIatSlot(slot, reinterpret_cast<void*>(&HookGetRawInputData), reinterpret_cast<void*>(g_origGetRawInputData));
            } else if (std::strcmp(fnName, "GetRawInputBuffer") == 0) {
                if (!g_origGetRawInputBuffer && *slot != reinterpret_cast<void*>(&HookGetRawInputBuffer))
                    std::memcpy(&g_origGetRawInputBuffer, slot, sizeof(void*));
                if (g_origGetRawInputBuffer)
                    PatchIatSlot(slot, reinterpret_cast<void*>(&HookGetRawInputBuffer), reinterpret_cast<void*>(g_origGetRawInputBuffer));
            } else if (std::strcmp(fnName, "GetAsyncKeyState") == 0) {
                if (!g_origGetAsyncKeyState && *slot != reinterpret_cast<void*>(&HookGetAsyncKeyState))
                    std::memcpy(&g_origGetAsyncKeyState, slot, sizeof(void*));
                if (g_origGetAsyncKeyState)
                    PatchIatSlot(slot, reinterpret_cast<void*>(&HookGetAsyncKeyState), reinterpret_cast<void*>(g_origGetAsyncKeyState));
            } else if (std::strcmp(fnName, "GetKeyState") == 0) {
                if (!g_origGetKeyState && *slot != reinterpret_cast<void*>(&HookGetKeyState))
                    std::memcpy(&g_origGetKeyState, slot, sizeof(void*));
                if (g_origGetKeyState)
                    PatchIatSlot(slot, reinterpret_cast<void*>(&HookGetKeyState), reinterpret_cast<void*>(g_origGetKeyState));
            } else if (std::strcmp(fnName, "GetKeyboardState") == 0) {
                if (!g_origGetKeyboardState && *slot != reinterpret_cast<void*>(&HookGetKeyboardState))
                    std::memcpy(&g_origGetKeyboardState, slot, sizeof(void*));
                if (g_origGetKeyboardState)
                    PatchIatSlot(slot, reinterpret_cast<void*>(&HookGetKeyboardState), reinterpret_cast<void*>(g_origGetKeyboardState));
            } else if (std::strcmp(fnName, "SetCursorPos") == 0) {
                if (!g_origSetCursorPos && *slot != reinterpret_cast<void*>(&HookSetCursorPos))
                    std::memcpy(&g_origSetCursorPos, slot, sizeof(void*));
                if (g_origSetCursorPos)
                    PatchIatSlot(slot, reinterpret_cast<void*>(&HookSetCursorPos), reinterpret_cast<void*>(g_origSetCursorPos));
            } else if (std::strcmp(fnName, "GetCursorPos") == 0) {
                if (!g_origGetCursorPos && *slot != reinterpret_cast<void*>(&HookGetCursorPos))
                    std::memcpy(&g_origGetCursorPos, slot, sizeof(void*));
                if (g_origGetCursorPos)
                    PatchIatSlot(slot, reinterpret_cast<void*>(&HookGetCursorPos), reinterpret_cast<void*>(g_origGetCursorPos));
            } else if (std::strcmp(fnName, "ClipCursor") == 0) {
                if (!g_origClipCursor && *slot != reinterpret_cast<void*>(&HookClipCursor))
                    std::memcpy(&g_origClipCursor, slot, sizeof(void*));
                if (g_origClipCursor)
                    PatchIatSlot(slot, reinterpret_cast<void*>(&HookClipCursor), reinterpret_cast<void*>(g_origClipCursor));
            } else if (std::strcmp(fnName, "XInputGetState") == 0) {
                if (!g_origXInputGetState && *slot != reinterpret_cast<void*>(&HookXInputGetState))
                    std::memcpy(&g_origXInputGetState, slot, sizeof(void*));
                if (g_origXInputGetState)
                    PatchIatSlot(slot, reinterpret_cast<void*>(&HookXInputGetState), reinterpret_cast<void*>(g_origXInputGetState));
            }
        }
    }
    // 同时装好内联 XInput Hook
    // Also install the inline XInput hooks
    InstallXInputInlineHooks();
    LogInfo("Installed game EXE IAT input suppression (%zu slots)", g_iatSlots.size());
}

// 卸载输入屏蔽：先关开关，再移 XInput Hook，最后逐个恢复 IAT 槽
// Uninstall input suppression: clear the flag, remove XInput hooks, then restore each IAT slot
void OverlayInput::UninstallGameInputSuppression() {
    // 先停止吞输入
    // Stop swallowing input first
    g_suppressGameInput.store(false, std::memory_order_release);
    g_closeEscapeGuard.Reset();
    g_closeToggleGuard.Reset();
    g_closePadGuard.Reset();
    g_heldGameInput.Reset();
    UninstallXInputInlineHooks();
    UninstallNativeInputHooks();
    std::lock_guard<std::mutex> lock(g_iatMutex);
    std::vector<IatPatchSlot> remaining;
    for (const auto& s : g_iatSlots) {
        if (!s.slot) {
            remaining.push_back(s);
            continue;
        }
        std::atomic_ref<void*> importSlot(s.slot[0]);
        if (importSlot.load(std::memory_order_acquire) != s.hook) {
            // 后装 Hook 可能仍把本 Mod 入口保存为下一跳，保留记录避免悬空指针
            // A later-installed hook may still hold our entry as its trampoline; keep the record to avoid a dangling pointer
            remaining.push_back(s);
            continue;
        }
        DWORD oldProt = 0;
        if (!VirtualProtect(s.slot, sizeof(void*), PAGE_READWRITE, &oldProt)) {
            // 改不了保护属性就保留记录
            // Keep the record if the protection cannot be changed
            remaining.push_back(s);
            continue;
        }
        // 原子写回原函数
        // Atomically write the original function back
        importSlot.store(s.original, std::memory_order_release);
        DWORD ignored = 0;
        VirtualProtect(s.slot, sizeof(void*), oldProt, &ignored);
        FlushInstructionCache(GetCurrentProcess(), s.slot, sizeof(void*));
    }
    g_iatSlots.swap(remaining);
}

// IAT 槽 Hook 入口与诊断位：日志按这张表把已改写槽归位
// IAT slot hook entry and diagnostics bit: the log maps patched slots through this table
struct IatDiagnosticBit {
    void* hook;
    std::uint32_t bit;
};

// 只读快照：取已发布的 IAT / XInput / 子类状态，安装锁串行化但不阻塞 Hook 调用路径
// Read-only snapshot: published IAT, XInput and subclass state under install locks that never block the hook call path
OverlayInput::InputHookDiagnostics OverlayInput::ReadHookDiagnostics() {
    // 函数内静态表：函数指针属于运行期值，不能写成常量表达式
    // Function-local static table: function pointers are runtime values and cannot form a constant expression
    static const IatDiagnosticBit kIatDiagnosticBits[] = {
        {reinterpret_cast<void*>(&HookGetRawInputData), 0x001u},
        {reinterpret_cast<void*>(&HookGetRawInputBuffer), 0x002u},
        {reinterpret_cast<void*>(&HookGetAsyncKeyState), 0x004u},
        {reinterpret_cast<void*>(&HookGetKeyState), 0x008u},
        {reinterpret_cast<void*>(&HookGetKeyboardState), 0x010u},
        {reinterpret_cast<void*>(&HookSetCursorPos), 0x020u},
        {reinterpret_cast<void*>(&HookGetCursorPos), 0x040u},
        {reinterpret_cast<void*>(&HookClipCursor), 0x080u},
        {reinterpret_cast<void*>(&HookXInputGetState), 0x100u},
    };
    InputHookDiagnostics out{};
    {
        std::lock_guard<std::mutex> lock(g_iatMutex);
        out.iatSlots = static_cast<std::uint32_t>(g_iatSlots.size());
        for (const auto& slot : g_iatSlots) {
            for (const auto& known : kIatDiagnosticBits) {
                if (slot.hook != known.hook) continue;
                out.iatMask |= known.bit;
                break;
            }
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_xinputHookMutex);
        out.xinputModules = static_cast<std::uint32_t>(g_xinputModuleHooks.size());
    }
    {
        std::lock_guard<std::mutex> lock(m_subclassMutex);
        for (const auto& record : m_subclasses) {
            if (record.inChain.load(std::memory_order_acquire)) ++out.subclassWindows;
        }
    }
    return out;
}

bool OverlayInput::IsSafeToUnload() {
    if (!m_tsfDetached.load(std::memory_order_acquire)) return false;
    for (const auto& slot : m_subclasses)
        if (slot.inChain.load(std::memory_order_acquire) && IsWindow(slot.hwnd.load(std::memory_order_acquire))) return false;
    std::scoped_lock lock(g_iatMutex, g_xinputHookMutex, g_nativeHookMutex);
    for (const auto* hook : NativeInputHooks()) if (hook->installed) return false;
    return g_iatSlots.empty() && g_xinputModuleHooks.empty();
}

// 把游戏窗口子类化，并安装输入屏蔽
// Subclass the game window and install input suppression
void OverlayInput::AttachToWindow(HWND gameHwnd) {
    if (!gameHwnd || !IsWindow(gameHwnd)) return;
    // 关闭已开始：不再子类化
    // Shutdown has started: never subclass again
    if (m_shuttingDown.load(std::memory_order_acquire)) return;
    // 已附加到同一窗口则直接返回
    // Already attached to this window
    if (m_attachedHwnd.load(std::memory_order_acquire) == gameHwnd) return;

    if (GetWindowLongPtrW(gameHwnd, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(&SubclassWndProc) &&
        !FindSubclass(gameHwnd)) return;

    // 先摘掉旧窗口
    // Detach the previous window first
    DetachFromWindow();

    SubclassRecord* record = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_subclassMutex);
        record = FindSubclass(gameHwnd);
        if (!record) {
            // 复用空槽或已销毁窗口的槽
            // Reuse an empty slot or the slot of a destroyed window
            for (auto& slot : m_subclasses) {
                const HWND owner = slot.hwnd.load(std::memory_order_acquire);
                if (owner && IsWindow(owner)) continue;
                slot.passThrough.store(true, std::memory_order_release);
                slot.inChain.store(false, std::memory_order_release);
                slot.original.store(nullptr, std::memory_order_release);
                slot.hwnd.store(gameHwnd, std::memory_order_release);
                record = &slot;
                break;
            }
        }
    }

    bool attached = false;
    if (!record) {
        LogWarn("No free WndProc subclass slot for game window 0x%p", gameHwnd);
    } else if (record->inChain.load(std::memory_order_acquire)) {
        // 上次因别的子类压在上面而未能摘除，我们仍在链中：复用保存的原窗口过程，不再重复子类化
        // We could not unhook last time because another subclass sat above ours, so we are still in the chain:
        // reuse the stored original instead of subclassing again (which would chain back to ourselves)
        attached = record->original.load(std::memory_order_acquire) != nullptr;
    } else {
        // 先发布原窗口过程再安装子类，窗口线程的第一条消息就能转发；若期间链被改动则以返回值修正
        // Publish the original before installing the subclass so the window thread's first message can forward;
        // if the chain changed in between, the returned previous value fixes it up
        const LONG_PTR current = GetWindowLongPtrW(gameHwnd, GWLP_WNDPROC);
        record->original.store(reinterpret_cast<WNDPROC>(current), std::memory_order_release);
        const LONG_PTR prev = SetWindowLongPtrW(gameHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&OverlayInput::SubclassWndProc));
        if (prev != 0) {
            if (prev != current) record->original.store(reinterpret_cast<WNDPROC>(prev), std::memory_order_release);
            record->inChain.store(true, std::memory_order_release);
            attached = true;
        } else {
            LogWarn("SetWindowLongPtrW failed for game window 0x%p (err=%lu)", gameHwnd, GetLastError());
        }
    }
    if (attached) {
        record->passThrough.store(false, std::memory_order_release);
        m_attachedHwnd.store(gameHwnd, std::memory_order_release);
        LogInfo("Attached WndProc subclass to game window 0x%p", gameHwnd);
        LogGameWindow(gameHwnd, "attach");
    }

    InstallGameInputSuppression();
}

OverlayInput::SubclassRecord* OverlayInput::FindSubclass(HWND hwnd) noexcept {
    if (!hwnd) return nullptr;
    for (auto& slot : m_subclasses) {
        if (slot.hwnd.load(std::memory_order_acquire) == hwnd) return &slot;
    }
    return nullptr;
}

// 摘除子类并卸载输入屏蔽
// Remove the subclass and uninstall input suppression
void OverlayInput::DetachFromWindow() {
    const bool restoreUi = IsMenuOpen() || IsTextEditing();
    // 先撤下附加窗口再关闭菜单：关闭时不再投递异步恢复消息（摘除子类后它们会落到游戏 WndProc），改为下面同步执行
    // Unpublish the window before closing the menu: closing then posts no async restore messages (after unhooking they
    // would land in the game's WndProc); they run synchronously below instead
    HWND hwnd = m_attachedHwnd.exchange(nullptr, std::memory_order_acq_rel);
    SetMenuOpen(false);
    if (IsTextEditing()) SetTextEditing(false, false);
    if (hwnd && IsWindow(hwnd)) {
        m_tsfDetached.store(false, std::memory_order_release);
        // 在窗口线程上直接恢复 IME/光标并卸载 TSF，否则同步发送到窗口线程，确保在摘除子类前完成
        // Restore IME/cursor and detach TSF directly on the window thread, otherwise send them synchronously so they
        // finish before the subclass is removed
        if (GetWindowThreadProcessId(hwnd, nullptr) == GetCurrentThreadId()) {
            if (restoreUi) {
                SyncImeOnWindowThread(hwnd);
                SubclassRecord* record = FindSubclass(hwnd);
                RestoreCursorOnWindowThread(hwnd, record ? record->original.load(std::memory_order_acquire) : nullptr);
            }
            TsfImeManager::Instance().DetachOnWindowThread();
            m_tsfDetached.store(true, std::memory_order_release);
        } else {
            if (restoreUi) {
                SendMessageTimeoutW(hwnd, kMsgSyncImeState, 0, 0, SMTO_ABORTIFHUNG, 100, nullptr);
                SendMessageTimeoutW(hwnd, kMsgRestoreCursor, 0, 0, SMTO_ABORTIFHUNG, 100, nullptr);
            }
            if (!SendMessageTimeoutW(hwnd, kMsgDetachTsf, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, nullptr)) {
                if (auto* record = FindSubclass(hwnd)) record->passThrough.store(true, std::memory_order_release);
                UninstallGameInputSuppression();
                return;
            }
        }
    }
    if (SubclassRecord* record = FindSubclass(hwnd)) {
        // 先切换为纯转发，再尝试摘除；原窗口过程一直保留，供仍在途或仍经由别的子类到达的消息使用
        // Switch to pure pass-through first, then try to unhook; the original stays stored for messages still in
        // flight or still arriving through another subclass
        record->passThrough.store(true, std::memory_order_release);
        if (IsWindow(hwnd) && record->inChain.load(std::memory_order_acquire)) {
            const LONG_PTR cur = GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
            // 仅当 WndProc 仍是我们的才恢复，避免覆盖别人后装的子类
            // Restore only if WndProc is still ours, so we don't clobber someone else's subclass
            if (cur == reinterpret_cast<LONG_PTR>(&OverlayInput::SubclassWndProc)) {
                const WNDPROC original = record->original.load(std::memory_order_acquire);
                if (original && SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(original)) != 0) {
                    record->inChain.store(false, std::memory_order_release);
                }
            } else {
                LogWarn("Another WndProc subclass sits above ours on window 0x%p; staying in the chain as pass-through", hwnd);
            }
        }
    }
    UninstallGameInputSuppression();
}

// 打开/关闭菜单：同步全局屏蔽标志并处理光标与内部状态
// Open/close the menu: sync the global suppression flag and handle cursor & internal state
void OverlayInput::SetMenuOpen(bool open) {
    // 先建立关闭守卫，再发布菜单关闭和游戏输入放行，消除转换期间的泄漏窗口。
    // Arm the closing guard before publishing menu closure and releasing game input, eliminating the transition leak window.
    if (!open && m_menuOpen.load(std::memory_order_acquire)) {
        const ULONGLONG now = GetTickCount64();
        g_closeEscapeGuard.Arm(now, ReadPhysicalEscapeDown());
        // 开关键与手柄键可能同样在关闭后仍按住；它们的按下游戏从未见过，松开前继续隔离。
        // The toggle key and gamepad buttons may also still be held after closing; the game never saw those presses,
        // so they stay isolated until released.
        const UINT toggleKey = m_toggleKeyCode.load(std::memory_order_acquire);
        if (toggleKey != 0u && toggleKey != VK_ESCAPE && toggleKey <= 0xFFu)
            g_closeToggleGuard.Arm(now, ReadPhysicalKeyDown(toggleKey), toggleKey);
        else
            g_closeToggleGuard.Reset();
        for (DWORD user = 0; user < XUSER_MAX_COUNT; ++user) {
            XINPUT_STATE state{};
            if (ReadXInputStateBypass(user, &state) != ERROR_SUCCESS) state = {};
            g_closePadGuard.Arm(user, state.Gamepad);
        }
    }
    if (open && !m_menuOpen.load(std::memory_order_acquire)) {
        // 屏蔽开始前保存游戏当前的光标裁剪（仅游戏在前台时；等于整个虚拟屏幕即未裁剪）
        // Save the game's current cursor clip before suppression starts (only while the game is foreground; the whole virtual screen means no clip)
        const HWND hwnd = m_attachedHwnd.load(std::memory_order_acquire);
        RECT current{};
        const int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int top = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const RECT virtualScreen{ left, top, left + GetSystemMetrics(SM_CXVIRTUALSCREEN), top + GetSystemMetrics(SM_CYVIRTUALSCREEN) };
        const bool saveClip = hwnd && GetForegroundWindow() == hwnd && GetClipCursor(&current);
        g_cursorClip.BeginMenu(saveClip ? &current : nullptr, virtualScreen);
        NativeInputBypass bypass;
        POINT pt{};
        if (g_origGetCursorPos ? g_origGetCursorPos(&pt) : ::GetCursorPos(&pt)) {
            std::lock_guard<std::mutex> lock(g_frozenCursorMutex);
            g_frozenCursorPos = pt;
            g_hasFrozenCursorPos = true;
        }
    }
    if (!open) {
        std::lock_guard<std::mutex> lock(g_frozenCursorMutex);
        g_hasFrozenCursorPos = false;
    }
    if (open) g_suppressGameInput.store(true, std::memory_order_release);
    const bool prev = m_menuOpen.exchange(open, std::memory_order_acq_rel);
    // 菜单打开期间游戏收不到输入
    // The game receives no input while the menu is open
    g_suppressGameInput.store(open, std::memory_order_release);

    if (open && !prev) {
        // 刚打开：重置输入状态并释放光标（实际隐藏光标由窗口线程 WM_SETCURSOR 执行，避免跨线程调用 SetCursor）
        // Just opened: reset input state and free clip rect (actual cursor hiding runs on the window thread via WM_SETCURSOR)
        Reset();
        ::ClipCursor(nullptr);
    } else if (!open && prev) {
        // 刚关闭：释放守卫已经生效；退出编辑与录制，并通知窗口线程恢复光标。
        // Just closed: the release guard is already active; leave editing/capture and ask the window thread to restore the cursor.
        SetTextEditing(false, false);
        m_capturingKeybind.store(false, std::memory_order_release);
        Reset();
        // 恢复游戏最近要求的光标裁剪（菜单期间被吞掉的请求或打开时保存的裁剪），仅当游戏窗口仍在前台
        // Restore the game's latest requested cursor clip (a request swallowed while open, or the clip saved at open), only while the game window is still foreground
        const HWND clipWindow = m_attachedHwnd.load(std::memory_order_acquire);
        g_cursorClip.EndMenu(clipWindow && GetForegroundWindow() == clipWindow, [](const RECT& clip) { ::ClipCursor(&clip); });
        if (HWND hwnd = m_attachedHwnd.load(std::memory_order_acquire); hwnd && IsWindow(hwnd)) {
            PostMessageW(hwnd, kMsgRestoreCursor, 0, 0);
        }
    }
}

// 清空所有待处理的输入事件与瞬时状态
// Clear all pending input events and transient state
void OverlayInput::Reset() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_virtualGamepadActive = false;
    m_holdKeys.store(0);
    m_editModifiers.store(0);
    ClearTextShortcutGuards();
    m_holdPad.store(0);
    m_pendingActions.clear();
    m_shortcutPressCount = 0;
    m_mouseState.clickEffect = {};
    m_mouseState.leftClicked = false;
    m_mouseState.leftReleased = false;
    m_lastTextClickTick = 0;
    m_textClickCount = 0;
    m_mouseState.rightClicked = false;
    m_mouseState.moved = false;
    m_mouseState.wheelDelta = 0.0f;
    m_textEvents = {};
    m_pendingHighSurrogate = 0;
    m_keybindResult = {};
    m_lastNavDir = 0;
    m_navHoldStartTick = 0;
    m_lastNavRepeatTick = 0;
    // 重置轮询防抖时间戳，避免单元测试中上一次轮询残留导致 120ms 防重复窗口误阻塞 Toggle 动作
    // Reset poll debounce timestamps so unit tests are never blocked by a 120 ms dedup window left by a previous polling call
    m_lastPollToggleTick.store(0, std::memory_order_release);
    m_lastPollEscTick.store(0, std::memory_order_release);
    m_lastWndProcToggleTick.store(0, std::memory_order_release);
    m_lastWndProcEscTick.store(0, std::memory_order_release);
}

// 压入一个菜单动作（队列上限 32，防止未消费时无限增长）
// Push a menu action (queue capped at 32 to avoid unbounded growth when unconsumed)
// 多行保存只认 Tab 与 Start；单行还允许 Enter，换行不能延续保存计时。
// Multiline saving accepts Tab and Start only; single-line edits also accept Enter, so newlines cannot sustain a save hold.
unsigned OverlayInput::HeldTextConfirmSources() const noexcept {
    const auto keys=m_holdKeys.load();
    return ((keys&4u) && !m_textMultiline.load() ? 64u : 0u) |
        ((keys&16u) ? 128u : 0u) | ((m_holdPad.load()&XINPUT_GAMEPAD_START) ? 2u : 0u);
}

unsigned OverlayInput::HeldActionSources(OverlayAction action) const noexcept {
    const unsigned key = action == OverlayAction::SaveSettings ? 1u : action == OverlayAction::ResetDefault ? 2u : action == OverlayAction::Activate ? 12u : action == OverlayAction::BackOrClose ? 32u : 0u;
    // [GameHTML] settingsview.html:217-224：A 应用与 X 选择分离；虚拟键盘保留 A 输入与 Start 确认。
    // [GameHTML] settingsview.html:217-224: separate A Apply from X Select; the virtual keyboard retains A input and Start confirmation.
    const bool editing = m_textEditing.load(std::memory_order_acquire);
    const unsigned savePad = editing ? XINPUT_GAMEPAD_START : XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_START;
    const unsigned activatePad = editing ? XINPUT_GAMEPAD_A : XINPUT_GAMEPAD_X;
    const unsigned pad = action == OverlayAction::SaveSettings ? savePad : action == OverlayAction::ResetDefault ? XINPUT_GAMEPAD_Y : action == OverlayAction::Activate ? activatePad : action == OverlayAction::BackOrClose ? XINPUT_GAMEPAD_B : 0u;
    return ((m_holdKeys.load() & key) ? 1u : 0u) | ((m_holdPad.load() & pad) ? 2u : 0u);
}

void OverlayInput::PushAction(OverlayAction action) {
    if (action == OverlayAction::None) return;
    std::lock_guard<std::mutex> lock(m_mutex);
    // 32 为动作队列软上限
    // 32 is the soft cap of the action queue
    if (m_pendingActions.size() < 32u) {
        m_pendingActions.push_back(action);
    }
}

// 取出并清空全部待处理动作
// Drain and clear all pending actions
std::vector<OverlayAction> OverlayInput::ConsumePendingActions() {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<OverlayAction> out;
    out.swap(m_pendingActions);
    return out;
}

bool OverlayInput::HasPendingMenuToggle() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return std::find(m_pendingActions.begin(), m_pendingActions.end(), OverlayAction::ToggleOpen) != m_pendingActions.end();
}

std::vector<OverlayInput::ShortcutPress> OverlayInput::ConsumeShortcutPresses() {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<ShortcutPress> result(m_shortcutPresses.begin(), m_shortcutPresses.begin() + m_shortcutPressCount);
    m_shortcutPressCount = 0;
    return result;
}

// 取出并移除队首动作（没有则返回 None）
// Pop and remove the front action (returns None when empty)
OverlayAction OverlayInput::ConsumePendingAction() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_pendingActions.empty()) return OverlayAction::None;
    const OverlayAction first = m_pendingActions.front();
    m_pendingActions.erase(m_pendingActions.begin());
    return first;
}

// 读取鼠标状态并清掉一次性事件标志（moved/clicked/released/wheel）
// Read the mouse state and clear one-shot event flags (moved/clicked/released/wheel)
MouseState OverlayInput::GetMouseStateAndClearEvents() {
    std::lock_guard<std::mutex> lock(m_mutex);
    MouseState copy = m_mouseState;
    m_mouseState.clickEffect = {};
    m_mouseState.moved = false;
    m_mouseState.leftClicked = false;
    m_mouseState.leftReleased = false;
    m_mouseState.rightClicked = false;
    m_mouseState.wheelDelta = 0.0f;
    return copy;
}

// 进入/退出文本编辑模式（单行或多行），并清空 IME 中间态
// Enter/leave text-editing mode (single- or multi-line) and clear IME intermediate state
void OverlayInput::SetTextEditing(bool editing, bool multiline) {
    m_textEditing.store(editing, std::memory_order_release);
    m_editSession.fetch_add(1, std::memory_order_acq_rel);
    m_textMultiline.store(multiline, std::memory_order_release);
    // 新编辑会话不得继承上一次组合键的字母保护与修饰键残留。
    // A new edit session must not inherit the previous shortcut's letter guard or modifier residue.
    m_editModifiers.store(0, std::memory_order_release);
    ClearTextShortcutGuards();
    TsfImeManager::Instance().SetEditingActive(editing);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_textEvents = {};
        m_imeComp.clear();
        m_imeCursorPos = -1;
        m_imeActive = false;
        m_imePendingCommit.clear();
        m_pendingHighSurrogate = 0;
    }
    // 关键崩溃修复：绝不在 Present 渲染线程跨线程调用 ImmGetContext / ImmAssociateContext！
    // Critical crash fix: never call ImmGetContext / ImmAssociateContext cross-thread from the Present render thread!
    // 统一通过 PostMessageW 交由游戏窗口所属线程在 SubclassWndProc 内安全同步 IME 状态。
    // Always route via PostMessageW so the game window's own thread syncs IME state safely inside SubclassWndProc.
    {
        HWND hwnd = m_attachedHwnd.load(std::memory_order_acquire);
        if (hwnd && IsWindow(hwnd)) {
            PostMessageW(hwnd, kMsgSyncImeState, editing ? 1 : 0, 0);
        }
    }
}

bool OverlayInput::QueueVirtualKey(UINT key, wchar_t fallback, bool shift) {
    const HWND window = GetAttachedWindow();
    if (!window || !IsTextEditing()) return false;
    const WPARAM packed = (static_cast<WPARAM>(m_editSession.load()) << 32) |
        (static_cast<WPARAM>(fallback) << 16) | (shift ? 0x100 : 0) | key;
    return PostMessageW(window, kMsgVirtualKey, packed, 0) != FALSE;
}

bool OverlayInput::QueueVirtualCharacter(wchar_t character) {
    const HWND window = GetAttachedWindow();
    if (!window) return false;
    const HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(window, nullptr));
    const SHORT mapped = VkKeyScanExW(character, layout);
    const UINT key = mapped == -1 ? 0 : LOBYTE(mapped);
    return QueueVirtualKey(key, character, mapped != -1 && (HIBYTE(mapped) & 1));
}

void OverlayInput::SelectImeCandidate(std::uint32_t absoluteIndex) {
    PostMessageW(GetAttachedWindow(), kMsgImeCandidate, absoluteIndex, m_editSession.load());
}

void OverlayInput::BrowseImeCandidate(std::uint32_t absoluteIndex, bool previous) {
    // 索引与翻页方向随编辑会话投递到窗口线程，避免跨线程访问 TSF COM 对象。
    // Post the index and paging direction with the edit session to avoid accessing TSF COM objects across threads.
    const WPARAM packed = absoluteIndex | (static_cast<WPARAM>(previous) << 32);
    PostMessageW(GetAttachedWindow(), kMsgBrowseImeCandidate, packed, m_editSession.load());
}

void OverlayInput::SelectInputMethod(std::uint32_t id) {
    PostMessageW(GetAttachedWindow(), kMsgInputMethod, id, m_editSession.load());
}

void OverlayInput::RefreshInputMethods() {
    PostMessageW(GetAttachedWindow(), kMsgInputMethod, UINT_MAX, m_editSession.load());
}

void OverlayInput::SetVirtualImeEnabled(bool enabled) {
    m_virtualImeEnabled.store(enabled, std::memory_order_release);
    PostMessageW(GetAttachedWindow(), kMsgVirtualIme, enabled, m_editSession.load());
}

void OverlayInput::ProcessVirtualKeyOnWindowThread(HWND window, UINT key, wchar_t fallback, bool shift) {
    // 窗口线程已完成子类分流时，TSF 文档关联与按键都发生在同一窗口线程，不依赖帧率或焦点时序。
    // Once the window-thread subclass owns the event, its TSF document and key run on that same thread without frame timing or focus-order dependence.
    const bool connected = VirtualImeEnabled() && TsfImeManager::Instance().IsAttached();
    if (connected && key && (GetForegroundWindow() != window || GetFocus() != window)) return;
    const auto session = m_editSession.load();
    auto update = [this, session](const std::wstring& preedit, LONG caret, const std::wstring& committed, bool active) {
        if (!IsTextEditing() || session != m_editSession.load()) return;
        std::lock_guard<std::mutex> lock(m_mutex);
        m_imeComp = WideToUtf8Slice(preedit.data(), static_cast<int>(preedit.size()));
        m_imeCursorPos = caret;
        m_imeActive = active;
        if (!committed.empty()) m_textEvents.keyEvents.push_back({TextKeyAction::InsertText, false, false,
            WideToUtf8Slice(committed.data(), static_cast<int>(committed.size()))});
    };
    bool composing = false;
    { std::lock_guard<std::mutex> lock(m_mutex); composing = m_imeActive; }
    if (key == VK_PRIOR || key == VK_NEXT) {
        if (TsfImeManager::Instance().ChangeCandidatePageOnWindowThread(key == VK_PRIOR ? -1 : 1)) return;
        const auto candidates = TsfImeManager::Instance().GetSnapshot();
        if (!candidates.fromTsf && candidates.visible) {
            if (HIMC imc = ImmGetContext(window)) {
                const auto size = static_cast<std::uint32_t>(candidates.candidates.size());
                const auto start = key == VK_PRIOR ? (candidates.pageStart > size ? candidates.pageStart - size : 0)
                    : std::min(candidates.pageStart + size, candidates.totalCount - 1);
                ImmNotifyIME(imc, NI_SETCANDIDATE_PAGESTART, 0, start);
                ImmReleaseContext(window, imc);
            }
            return;
        }
    }
    if (composing && !connected) {
        if (key == VK_RETURN || key == VK_TAB || key == VK_SPACE || key == VK_ESCAPE) {
            const auto candidates = TsfImeManager::Instance().GetSnapshot();
            if (key != VK_ESCAPE && candidates.visible && TsfImeManager::Instance().SelectCandidateOnWindowThread(candidates.pageStart + candidates.selectedInPage, session)) return;
            if (HIMC imc = ImmGetContext(window)) {
                ImmNotifyIME(imc, NI_COMPOSITIONSTR, key == VK_ESCAPE ? CPS_CANCEL : CPS_COMPLETE, 0);
                ImmReleaseContext(window, imc);
            }
            return;
        }
    }
    const UINT imeKey = key == VK_TAB && composing ? VK_RETURN : key;
    if (connected && TsfImeManager::Instance().ProcessVirtualKey(window, imeKey, shift, update, session)) return;
    if (fallback) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_textEvents.keyEvents.push_back({TextKeyAction::InsertText, false, false, WideCharToUtf8(fallback)});
    } else if (key != VK_PRIOR && key != VK_NEXT) {
        HandleWin32Message(window, WM_KEYDOWN, key, 0);
    }
}

// 更新输入框光标的客户端坐标与行高，必要时通知窗口线程刷新候选窗位置
// Update the text caret's client position and line height; notify the window thread to refresh the candidate window when needed
void OverlayInput::SetImeCaretClientPos(int clientX, int clientY, int lineHeight) {
    const int prevX = m_imeCaretX.exchange(clientX, std::memory_order_relaxed);
    const int prevY = m_imeCaretY.exchange(clientY, std::memory_order_relaxed);
    // 行高下限 16px，防止候选窗贴顶
    // Line-height floor of 16px so the candidate window doesn't stick to the top
    m_imeLineH.store(std::max(16, lineHeight), std::memory_order_relaxed);
    // 移动超过 2px 才标脏，避免频繁 PostMessage
    // Mark dirty only when moved more than 2px, to avoid spamming PostMessage
    if (m_textEditing.load(std::memory_order_acquire) &&
        (std::abs(prevX - clientX) > 2 || std::abs(prevY - clientY) > 2)) {
        m_imePosDirty.store(true, std::memory_order_release);
        HWND hwnd = m_attachedHwnd.load(std::memory_order_acquire);
        if (hwnd && IsWindow(hwnd)) {
            PostMessageW(hwnd, kMsgSyncImePos, 0, 0);
        }
    }
}

// 在游戏窗口所属线程上同步 IME 开关状态（同时激活 TSF UI-Less 并在游戏解绑 IMM 时临时恢复默认上下文）
// Sync the IME open state on the game window's own thread (also activates TSF UI-Less and temporarily restores default IMM context if detached)
void OverlayInput::SyncImeOnWindowThread(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    const bool open = m_textEditing.load(std::memory_order_acquire);

    // 激活或暂停 TSF UI-Less 候选词监听（微软拼音 / 搜狗 / 微信 / Rime 全屏兼容核心）
    // Activate or pause TSF UI-Less candidate sink (core fullscreen compatibility for MS Pinyin / Sogou / WeChat / Rime)
    if (open) {
        TsfImeManager::Instance().EnsureAttachedOnWindowThread(hwnd);
    }
    TsfImeManager::Instance().SetEditingActive(open);
    if (!open) TsfImeManager::Instance().EndVirtualInputOnWindowThread();

    HIMC imc = ImmGetContext(hwnd);
    if (!imc && open) {
        // 部分游戏启动时会调用 ImmAssociateContext(hwnd, nullptr) 彻底关闭输入法；编辑期间临时恢复默认上下文
        // Some games detach IMM at startup via ImmAssociateContext(hwnd, nullptr); temporarily restore default context while editing
        if (ImmAssociateContextEx(hwnd, nullptr, IACE_DEFAULT)) {
            m_restoredDefaultImc = true;
            imc = ImmGetContext(hwnd);
        }
    }
    if (imc) {
        if (!open) {
            // 关闭编辑时取消正在进行的组合串
            // Cancel any ongoing composition when editing ends
            ImmNotifyIME(imc, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
        }
        ImmSetOpenStatus(imc, open ? TRUE : FALSE);
        if (open) {
            UpdateImeCandidatePositionOnWindowThread(hwnd);
        }
        ImmReleaseContext(hwnd, imc);
    }
    if (!open && m_restoredDefaultImc) {
        // 退出编辑后恢复游戏原本的无 IMM 状态，避免影响游戏常规按键
        // Restore the game's original detached IMM state after editing ends so gameplay keys stay unaffected
        ImmAssociateContextEx(hwnd, nullptr, 0);
        m_restoredDefaultImc = false;
    }
}

// 在窗口线程上把组合窗、候选窗移动到输入光标处
// Move the composition and candidate windows to the caret on the window thread
void OverlayInput::UpdateImeCandidatePositionOnWindowThread(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    const int x = m_imeCaretX.load(std::memory_order_relaxed);
    const int y = m_imeCaretY.load(std::memory_order_relaxed);
    const int h = m_imeLineH.load(std::memory_order_relaxed);
    TsfImeManager::Instance().SetVirtualCaretOnWindowThread({x, y, x + 2, y + h});
    HIMC imc = ImmGetContext(hwnd);
    if (!imc) return;

    COMPOSITIONFORM cf{};
    cf.dwStyle = CFS_POINT;
    // 组合窗跟随光标，放在文字基线下方
    // Composition window follows the caret, just below the text baseline
    cf.ptCurrentPos = { x, y + h };
    ImmSetCompositionWindow(imc, &cf);

    CANDIDATEFORM cand{};
    cand.dwIndex = 0;
    cand.dwStyle = CFS_EXCLUDE;
    cand.ptCurrentPos = { x, y + h };
    cand.rcArea = { x, y, x + 2, y + h + 4 };
    ImmSetCandidateWindow(imc, &cand);
    ImmReleaseContext(hwnd, imc);
    m_imePosDirty.store(false, std::memory_order_release);

    HWND imeWnd = ImmGetDefaultIMEWnd(hwnd);
    if (imeWnd && IsWindow(imeWnd)) {
        // 强制把系统 IME 候选窗置于最顶层，防止在全屏/无边框游戏中被底层画面遮挡
        // Force system IME candidate window to topmost to prevent it from being obscured in fullscreen/borderless mode
        SetWindowPos(imeWnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

// 处理文本编辑态下的 IME 消息；返回 true 表示该消息已被消费
// Handle IME messages in text-editing mode; returns true when the message was consumed
bool OverlayInput::HandleImeMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* outResult) {
    if (!m_textEditing.load(std::memory_order_acquire)) return false;
    switch (msg) {
        case WM_IME_SETCONTEXT: {
            // 隐藏系统默认组合浮窗（我们自己在输入框内渲染带下划线的组合串），但保留候选词列表窗
            // Hide the system composition window (we render the underlined composition string inside the input box ourselves), but keep the candidate list
            const LPARAM filtered = lParam & ~static_cast<LPARAM>(ISC_SHOWUICOMPOSITIONWINDOW);
            if (outResult) *outResult = DefWindowProcW(hwnd, msg, wParam, filtered);
            return true;
        }
        case WM_IME_STARTCOMPOSITION: {
            { std::lock_guard<std::mutex> lock(m_mutex); m_imeActive = true; }
            UpdateImeCandidatePositionOnWindowThread(hwnd);
            if (outResult) *outResult = 0;
            return true;
        }
        case WM_IME_COMPOSITION: {
            // 组合过程中持续让候选窗跟随光标
            // Keep the candidate window following the caret during composition
            UpdateImeCandidatePositionOnWindowThread(hwnd);
            HIMC imc = ImmGetContext(hwnd);
            if (imc) {
                std::lock_guard<std::mutex> lock(m_mutex);
                // 组合串内光标位置为 UTF-16 代码单元偏移。
                // Composition caret offsets count UTF-16 code units.
                if (lParam & GCS_CURSORPOS) {
                    const LONG pos = ImmGetCompositionStringW(imc, GCS_CURSORPOS, nullptr, 0);
                    m_imeCursorPos = (pos >= 0) ? static_cast<int>(pos) : -1;
                }
                // 确定上屏的结果串，追加到待提交缓冲
                // Final result string: append it to the pending-commit buffer
                if (lParam & GCS_RESULTSTR) {
                    const LONG bytes = ImmGetCompositionStringW(imc, GCS_RESULTSTR, nullptr, 0);
                    // 超长结果串不再整段丢弃：读完整串后在码点边界截断到 2047 个 UTF-16 单元
                    // Overlong results are no longer dropped: read the full string, then truncate to 2047 UTF-16 units at a code-point boundary
                    if (bytes > 0 && bytes <= (1 << 20)) {
                        std::wstring w(static_cast<std::size_t>(bytes) / sizeof(wchar_t), L'\0');
                        ImmGetCompositionStringW(imc, GCS_RESULTSTR, w.data(), static_cast<DWORD>(bytes));
                        if (w.size() > 2047) {
                            w.resize(2047);
                            if (w.back() >= 0xd800 && w.back() <= 0xdbff) w.pop_back();
                        }
                        const auto committed = WideToUtf8Slice(w.data(), static_cast<int>(w.size()));
                        m_imePendingCommit += committed;
                        m_textEvents.keyEvents.push_back({TextKeyAction::InsertText, false, false, committed});
                    }
                    m_imeComp.clear();
                    m_imeActive = false;
                }
                if (lParam & GCS_COMPSTR) {
                    const LONG bytes = ImmGetCompositionStringW(imc, GCS_COMPSTR, nullptr, 0);
                    // 4096 字节上限，防御异常超长的组合串
                    // 4096-byte cap against abnormally long composition strings
                    if (bytes > 0 && bytes < 4096) {
                        std::wstring w(static_cast<std::size_t>(bytes) / sizeof(wchar_t), L'\0');
                        ImmGetCompositionStringW(imc, GCS_COMPSTR, w.data(), static_cast<DWORD>(bytes));
                        m_imeComp = WideToUtf8Slice(w.data(), static_cast<int>(w.size()));
                    } else {
                        m_imeComp.clear();
                    }
                    m_imeActive = !m_imeComp.empty();
                }
                ImmReleaseContext(hwnd, imc);
            }
            if (outResult) *outResult = 0;
            return true;
        }
        case WM_IME_ENDCOMPOSITION: {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_imeActive = false;
            m_imeComp.clear();
            m_imeCursorPos = -1;
            if (outResult) *outResult = 0;
            return true;
        }
        case WM_IME_CHAR: {
            // 已由 GCS_RESULTSTR 处理，避免重复插入字符
            // Already handled via GCS_RESULTSTR, to avoid inserting the character twice
            if (outResult) *outResult = 0;
            return true;
        }
        case WM_IME_NOTIFY: {
            // 纯 IMM32 输入法兜底：当 TSF 未提供候选词时，尝试通过 ImmGetCandidateListW 采集
            // Pure-IMM32 fallback: when TSF has not provided candidates, try reading via ImmGetCandidateListW
            if (wParam == IMN_CLOSECANDIDATE) {
                if (!TsfImeManager::Instance().HasActiveTsfCandidates()) {
                    TsfImeManager::Instance().ClearSnapshot();
                }
            } else if ((wParam == IMN_OPENCANDIDATE || wParam == IMN_CHANGECANDIDATE) &&
                       !TsfImeManager::Instance().HasActiveTsfCandidates()) {
                HIMC imc = ImmGetContext(hwnd);
                if (imc) {
                    const DWORD bytes = ImmGetCandidateListW(imc, 0, nullptr, 0);
                    if (bytes >= sizeof(CANDIDATELIST) && bytes <= 65536u) {
                        std::vector<std::uint8_t> buf(bytes, 0);
                        auto* cl = reinterpret_cast<CANDIDATELIST*>(buf.data());
                        if (ImmGetCandidateListW(imc, 0, cl, bytes) > 0 && cl->dwCount > 0) {
                            ImeCandidateSnapshot snap{};
                            const std::uint32_t pageSize = cl->dwPageSize > 0 ? cl->dwPageSize : 9u;
                            const std::uint32_t pageStart = std::min(static_cast<std::uint32_t>(cl->dwPageStart),
                                                                     static_cast<std::uint32_t>(cl->dwCount));
                            // dwOffset 数组只读取缓冲区内实际存在的项，防止异常 dwCount 越界读取
                            // Only read dwOffset entries that actually lie inside the buffer, so a bogus dwCount cannot read out of bounds
                            const std::uint32_t offsetSlots = static_cast<std::uint32_t>(
                                (bytes - offsetof(CANDIDATELIST, dwOffset)) / sizeof(DWORD));
                            const std::uint32_t pageEnd = std::min({static_cast<std::uint32_t>(cl->dwCount),
                                                                   pageStart + std::min(pageSize, 16u), offsetSlots});
                            for (std::uint32_t i = pageStart; i < pageEnd; ++i) {
                                const DWORD off = cl->dwOffset[i];
                                if (off < bytes) {
                                    const auto* ws = reinterpret_cast<const wchar_t*>(buf.data() + off);
                                    const std::size_t maxChars = (bytes - off) / sizeof(wchar_t);
                                    const std::size_t len = wcsnlen(ws, maxChars);
                                    snap.candidates.push_back(WideToUtf8Slice(ws, static_cast<int>(len)));
                                }
                            }
                            snap.totalCount = cl->dwCount;
                            snap.pageStart = pageStart;
                            snap.pageCount = std::max<std::uint32_t>(1u, (static_cast<std::uint32_t>(cl->dwCount) + pageSize - 1u) / pageSize);
                            snap.pageIndex = pageStart / pageSize;
                            snap.selectedInPage = (cl->dwSelection >= pageStart && cl->dwSelection < pageEnd)
                                ? (cl->dwSelection - pageStart) : 0u;
                            snap.visible = !snap.candidates.empty();
                            snap.fromTsf = false;
                            TsfImeManager::Instance().SetImmFallbackSnapshot(snap);
                        }
                    }
                    ImmReleaseContext(hwnd, imc);
                }
            }
            if (outResult) *outResult = DefWindowProcW(hwnd, msg, wParam, lParam);
            return true;
        }
        default:
            return false;
    }
}

// 取出并清空文本编辑事件，同时附带当前 IME 组合状态
// Drain text-edit events and attach the current IME composition state
OverlayInput::TextEditEvents OverlayInput::ConsumeTextEditEvents() {
    std::lock_guard<std::mutex> lock(m_mutex);
    TextEditEvents out = std::move(m_textEvents);
    m_textEvents = {};
    out.imeComposition = m_imeComp;
    out.imeCursorPos = m_imeCursorPos;
    out.imeActive = m_imeActive;
    out.imeCandidates = TsfImeManager::Instance().GetSnapshot();
    if (!m_imePendingCommit.empty()) {
        out.imeCommitted = m_imePendingCommit;
        m_imePendingCommit.clear();
        m_pendingHighSurrogate = 0;
    }
    return out;
}

// 开始按键录制（键盘或手柄模式），清空旧结果
// Start keybind capture (keyboard or gamepad mode) and clear the previous result
void OverlayInput::StartKeybindCapture(KeybindCaptureMode mode,const BindingFilter& filter) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_captureFilter=filter;
    m_keybindResult = {};
    m_capturePadPeakMask = 0;
    m_capturePadArmed = false;
    m_captureStartTick = GetTickCount64();
    m_pendingModifierVk.store(0, std::memory_order_release);
    m_captureMode.store(mode, std::memory_order_release);
    m_capturingKeybind.store(true, std::memory_order_release);
}

// 取消按键录制
// Cancel keybind capture
bool OverlayInput::AcceptsCapturedBinding(bool gamepad,std::uint32_t code) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return (gamepad==(m_captureMode.load()==KeybindCaptureMode::GamepadOnly)) && m_captureFilter.Allows(gamepad,code);
}

// 写入录制结果并结束按键录制
// Store the capture result and end keybind capture
void OverlayInput::FinishKeybindCapture(KeybindCaptureResult result) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_keybindResult = std::move(result);
    m_capturingKeybind.store(false, std::memory_order_release);
}

// 录制键鼠绑定：切换到键鼠设备，按需读取修饰键；过滤器拒绝时继续录制，否则写入结果并结束录制
// Capture a keyboard/mouse binding: switch to the keyboard/mouse device and read modifiers if asked; keep capturing when the filter rejects it, otherwise store the result and end capture
void OverlayInput::CaptureKeyboardMouseBinding(UINT code, bool withModifiers) {
    m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
    crimson::Binding b{};
    b.gamepad = false;
    b.code = code;
    if (withModifiers) {
        // 修饰键位掩码：1=Ctrl，2=Alt，4=Shift（高位置位表示按下）
        // Modifier bitmask: 1=Ctrl, 2=Alt, 4=Shift (high bit set means pressed)
        if ((::GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) b.modifiers |= 1;
        if ((::GetAsyncKeyState(VK_MENU) & 0x8000) != 0)    b.modifiers |= 2;
        if ((::GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0)   b.modifiers |= 4;
    }
    if (!AcceptsCapturedBinding(b.gamepad,b.code)) return;
    auto binding = SerializeBinding(b);
    if (withModifiers && !binding.empty()) m_capturedKeyboardPress.Arm(code);
    FinishKeybindCapture({ true, false, std::move(binding) });
}

void OverlayInput::CancelKeybindCapture() {
    m_pendingModifierVk.store(0, std::memory_order_release);
    m_capturingKeybind.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> lock(m_mutex);
    m_capturePadPeakMask = 0;
}

// 取出并清空录制结果
// Drain and clear the capture result
KeybindCaptureResult OverlayInput::ConsumeKeybindCaptureResult() {
    std::lock_guard<std::mutex> lock(m_mutex);
    KeybindCaptureResult out = std::move(m_keybindResult);
    m_keybindResult = {};
    return out;
}

// 游戏窗口的子类化 WndProc：分流自定义消息，并在菜单打开时吞掉输入
// Subclassed WndProc of the game window: handle custom messages and swallow input while the menu is open
LRESULT CALLBACK OverlayInput::SubclassWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    cmm::hook::ScopedRuntimeHookCall hookCall;
    auto& self = OverlayInput::Instance();

    // 已解除（或因上方另有子类而无法摘除）的窗口：原样转发全部消息，不做任何拦截
    // Detached window (or one we could not unhook because another subclass sits above us): forward every message unchanged
    SubclassRecord* const record = self.FindSubclass(hwnd);
    const WNDPROC original = record ? record->original.load(std::memory_order_acquire) : nullptr;
    if (msg == kMsgDetachTsf || msg == WM_NCDESTROY) {
        TsfImeManager::Instance().DetachOnWindowThread();
        self.m_tsfDetached.store(true, std::memory_order_release);
        if (msg == kMsgDetachTsf) return 1;
    }
    if (!record || record->passThrough.load(std::memory_order_acquire)) {
        const LRESULT result = original ? CallWindowProcW(original, hwnd, msg, wParam, lParam)
                                        : DefWindowProcW(hwnd, msg, wParam, lParam);
        if (record && msg == WM_NCDESTROY) {
            // 窗口销毁后释放记录，避免句柄值被复用时误判仍在链中
            // Release the record once the window is destroyed so a reused handle value is not mistaken as still chained
            record->inChain.store(false, std::memory_order_release);
            record->hwnd.store(nullptr, std::memory_order_release);
        }
        return result;
    }

    // 键盘字符与按键消息携带了会话标记，来源不匹配时只吞掉迟到消息。
    // Character and key messages carry a session tag; mismatched origins swallow stale messages only.
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYUP ||
         msg == WM_CHAR) &&
        ShouldSwallowVirtualImeInput(GetMessageExtraInfo(), self.m_textEditing.load(), self.m_editSession.load())) {
        return 0;
    }

    // 窗口线程内安全同步 IME 开关与候选窗位置
    // Safely sync IME state and candidate-window position on the window thread
    if (msg == kMsgVirtualKey) {
        if (self.IsTextEditing() && static_cast<unsigned>(wParam >> 32) == self.m_editSession.load())
            self.ProcessVirtualKeyOnWindowThread(hwnd, static_cast<UINT>(wParam & 0xFF),
                static_cast<wchar_t>((wParam >> 16) & 0xFFFF), (wParam & 0x100) != 0);
        return 0;
    }
    if (msg == kMsgBrowseImeCandidate) {
        if (self.IsTextEditing() && static_cast<unsigned>(lParam) == self.m_editSession.load()) {
            self.ProcessVirtualKeyOnWindowThread(hwnd, (wParam >> 32) ? VK_PRIOR : VK_NEXT, 0, false);
        }
        return 0;
    }
    if (msg == kMsgImeCandidate) {
        if (self.IsTextEditing() && static_cast<unsigned>(lParam) == self.m_editSession.load()) {
            const auto candidates = TsfImeManager::Instance().GetSnapshot();
            if (!candidates.visible || wParam < candidates.pageStart ||
                wParam - candidates.pageStart >= candidates.candidates.size()) {
                return 0;
            }
            if (!TsfImeManager::Instance().SelectCandidateOnWindowThread(static_cast<std::uint32_t>(wParam), self.m_editSession.load()) && !candidates.fromTsf) {
                if (HIMC imc = ImmGetContext(hwnd)) {
                    // IMM32 的选择与提交是两个步骤；完成组合后由正常 WM_IME_COMPOSITION 交付文本。
                    // IMM32 selection and commit are separate; normal WM_IME_COMPOSITION delivers the completed text.
                    if (ImmNotifyIME(imc,NI_SELECTCANDIDATESTR,0,static_cast<DWORD>(wParam)))
                        ImmNotifyIME(imc,NI_COMPOSITIONSTR,CPS_COMPLETE,0);
                    ImmReleaseContext(hwnd, imc);
                }
            }
        }
        return 0;
    }
    if (msg == kMsgInputMethod) {
        if (!self.IsTextEditing() || static_cast<unsigned>(lParam) != self.m_editSession.load()) return 0;
        auto& ime = TsfImeManager::Instance();
        ime.EnsureAttachedOnWindowThread(hwnd);
        if (wParam == UINT_MAX) ime.RefreshInputMethodsOnWindowThread();
        else ime.ActivateInputMethodOnWindowThread(static_cast<std::uint32_t>(wParam));
        for (const auto& profile : ime.GetInputMethods()) if (profile.active) self.m_virtualImeEnabled.store(profile.ime);
        if (wParam != UINT_MAX && self.VirtualImeEnabled()) self.ProcessVirtualKeyOnWindowThread(hwnd, 0, 0, false);
        return 0;
    }
    if (msg == WM_INPUTLANGCHANGE || msg == kMsgSystemInputMethodChanged) {
        auto& ime = TsfImeManager::Instance();
        ime.RefreshInputMethodsOnWindowThread();
        for (const auto& profile : ime.GetInputMethods()) if (profile.active) self.m_virtualImeEnabled.store(profile.ime);
        if (msg == kMsgSystemInputMethodChanged) return 0;
    }
    if (msg == kMsgVirtualIme) {
        if (!self.IsTextEditing() || static_cast<unsigned>(lParam) != self.m_editSession.load()) return 0;
        if (!wParam) TsfImeManager::Instance().EndVirtualInputOnWindowThread();
        else {
            TsfImeManager::Instance().EnsureAttachedOnWindowThread(hwnd);
            self.m_virtualImeEnabled.store(TsfImeManager::Instance().ActivateInstalledImeOnWindowThread());
            if (self.VirtualImeEnabled()) self.ProcessVirtualKeyOnWindowThread(hwnd, 0, 0, false);
        }
        return 0;
    }
    if (msg == kMsgSyncImeState) {
        TsfImeManager::Instance().EndVirtualInputOnWindowThread();
        self.SyncImeOnWindowThread(hwnd);
        if (self.IsTextEditing()) {
            auto& ime = TsfImeManager::Instance();
            ime.RefreshInputMethodsOnWindowThread();
            for (const auto& profile : ime.GetInputMethods()) if (profile.active) self.m_virtualImeEnabled.store(profile.ime);
            if (self.VirtualImeEnabled()) self.ProcessVirtualKeyOnWindowThread(hwnd, 0, 0, false);
        }
        return 0;
    }
    // 候选窗位置脏标记：在窗口线程刷新候选窗
    // Candidate-window position dirty flag: refresh it on the window thread
    if (msg == kMsgSyncImePos) {
        if (self.m_imePosDirty.load(std::memory_order_acquire)) {
            self.UpdateImeCandidatePositionOnWindowThread(hwnd);
        }
        return 0;
    }

    if (msg == kMsgRestoreCursor) {
        self.RestoreCursorOnWindowThread(hwnd, original);
        return 0;
    }

    // 关闭用的 Esc 必须先经过守卫，即使用户把 Esc 本身配置成菜单开关键。
    // Closing Esc must reach the guard first, even when Esc itself is configured as the menu toggle.
    if (!self.IsMenuOpen() && wParam == VK_ESCAPE &&
        g_closeEscapeGuard.SuppressMessage(msg, wParam, lParam, GetTickCount64(), ReadPhysicalEscapeDown())) {
        return 0;
    }
    // 关闭用的开关键自动重复与释放同样吞掉，直到松开后的新按下。
    // Auto-repeats and the release of a closing toggle key are swallowed too, until a fresh press after release.
    if (!self.IsMenuOpen() && wParam != VK_ESCAPE && wParam == g_closeToggleGuard.Key() &&
        g_closeToggleGuard.SuppressMessage(msg, wParam, lParam, GetTickCount64(), ReadPhysicalKeyDown(static_cast<UINT>(wParam)))) {
        return 0;
    }

    // 可配置开关热键随时可开关模组菜单（默认 F5）
    // The configurable toggle hotkey can open/close the mod menu at any time (default F5)
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && self.MatchesToggleKey(static_cast<UINT>(wParam))) {
        // bit 30 表示按键重复，忽略重复按下
        // bit 30 marks key auto-repeat; ignore repeats
        // 文本编辑时，会输入字符的开关键（如 M）交给输入框，不关闭菜单。
        // While editing text, a toggle key that types a character (such as M) goes to the text field and does not close the menu.
        if ((lParam & (1LL << 30)) == 0 && !self.IsCapturingKeybind() && !self.ToggleBindingTypesText()) {
            const ULONGLONG now = GetTickCount64();
            self.m_lastWndProcToggleTick.store(now, std::memory_order_release);
            // 若 120ms 内已由轮询兜底派发过 ToggleOpen，则避免重复触发
            // Skip if fallback polling already dispatched ToggleOpen within 120 ms
            if (now - self.m_lastPollToggleTick.load(std::memory_order_acquire) > 120) {
                self.SetActiveDevice(InputDevice::KeyboardMouse);
                self.PushAction(OverlayAction::ToggleOpen);
            }
            return 0;
        }
    }

    // 菜单打开时接管 Alt+F4：吞掉退出序列，关闭菜单，菜单彻底关闭后再把同一次序列交还游戏。
    // Take over Alt+F4 while the menu is open: swallow the quit sequence, close the menu, then hand the same sequence back
    // to the game once the menu has fully closed.
    if (self.IsMenuOpen() && !self.IsCapturingKeybind() && AltF4QuitGuard::IsAltF4Sequence(msg, wParam, lParam)) {
        // 只对首次按下发起请求；系统自动重复保持吞掉，不重复关闭菜单。
        // Only the first press starts the request; auto-repeat stays swallowed and never closes the menu twice.
        if (msg == WM_SYSKEYDOWN && (lParam & (1LL << 30)) == 0) {
            g_altF4Quit.Intercept(GetTickCount64());
            self.PushAction(OverlayAction::QuitGame);
        }
        return 0;
    }

    // 轮盘触发键由每帧轮询识别；菜单关闭时吞掉其按键消息，避免游戏收到同一次按键。
    // The radial trigger key is detected by per-frame polling; swallow its key messages while closed so the game never sees the press.
    if (!self.IsMenuOpen() && !self.IsCapturingKeybind() &&
        (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYUP) &&
        self.MatchesRadialKey(static_cast<UINT>(wParam))) {
        return 0;
    }

    // 菜单打开前游戏已收到按下的键鼠，其释放（窗口消息或原始输入）照常交给游戏，避免关闭后卡键。
    // Releases of keys and buttons the game saw pressed before the menu opened (window message or raw input) still reach
    // the game, so nothing stays stuck after closing.
    if (self.IsMenuOpen() && !ForwardsHeldRelease(msg, wParam, lParam)) {
        if (msg == WM_SETCURSOR) {
            // 菜单内隐藏系统光标：先保存当前光标供恢复，渲染层绘制自定义光标
            // Hide the system cursor while the menu is open: save it for later restore; the renderer draws its own cursor
            if (!self.m_savedCursor) {
                self.m_savedCursor = ::GetCursor();
            }
            ::SetCursor(nullptr);
            return TRUE;
        }
        if (msg == WM_INPUT) {
            // 前台原始输入必须交给默认窗口过程清理，游戏窗口过程仍不接收该输入。
            // Foreground raw input needs default-window cleanup without delivering it to the game's window procedure.
            return GET_RAWINPUT_CODE_WPARAM(wParam) == RIM_INPUT ? DefWindowProcW(hwnd, msg, wParam, lParam) : 0;
        }
        // 文本编辑态下的 IME 消息与 VK_PROCESSKEY（0xE5）必须交由 DefWindowProcW 驱动系统输入法
        // In text-editing mode, IME messages and VK_PROCESSKEY (0xE5) must go to DefWindowProcW to drive the system IME
        if (self.IsTextEditing()) {
            if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_CHAR)
                self.SetActiveDevice(InputDevice::KeyboardMouse);
            LRESULT imeRes = 0;
            // 先记录真实修饰键状态，再分流 IME；任何实际按键上的 Ctrl 组合都不得交给输入法处理。
            // Record real modifier state before IME dispatch; no Ctrl combination on a real key may reach the IME.
            const UINT rawVk = static_cast<UINT>(wParam);
            const UINT effectiveKey = rawVk == VK_PROCESSKEY ? ResolveProcessKeyVk(hwnd, rawVk, lParam) : rawVk;
            // 先记录真实修饰键状态，再分流 IME；任何 Ctrl 编辑快捷键都不得交给输入法处理。
            // Record real modifier state before IME dispatch; Ctrl editing shortcuts must not reach the IME.
            self.UpdateEditModifiers(hwnd, msg, wParam, lParam);
            const bool altGrLetter = rawVk == VK_PROCESSKEY &&
                effectiveKey >= 'A' && effectiveKey <= 'Z' &&
                ((self.m_editModifiers.load(std::memory_order_acquire) & 48u) != 0u ||
                 msg == WM_SYSKEYDOWN || (lParam & (1LL << 29)) != 0);
            const bool isKeyDown = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
            const bool isKeyUp = msg == WM_KEYUP || msg == WM_SYSKEYUP;
            const bool ctrlShortcut = !IsModifierVk(effectiveKey) && !altGrLetter &&
                ((isKeyDown && self.IsCtrlShortcutDown()) ||
                 (isKeyUp && self.HasActiveShortcutForKey(effectiveKey)));
            if (!ctrlShortcut && !altGrLetter &&
                self.HandleImeMessage(hwnd, msg, wParam, lParam, &imeRes)) {
                return imeRes;
            }
            if (rawVk == VK_PROCESSKEY && (isKeyDown || isKeyUp) && !ctrlShortcut && !altGrLetter) {
                // 普通输入法按键交由系统输入法处理。
                // Ordinary IME keys continue to the system IME.
                return DefWindowProcW(hwnd, msg, wParam, lParam);
            }
        }
        if (self.HandleWin32Message(hwnd, msg, wParam, lParam)) {
            // 已被菜单消费
            // Consumed by the menu
            return 0;
        }
        // 其余键鼠消息直接吞掉，不传给游戏
        // Swallow all remaining key/mouse messages so the game never receives them
        switch (msg) {
            case WM_KEYDOWN:
            case WM_KEYUP:
            case WM_SYSKEYDOWN:
            case WM_SYSKEYUP:
            case WM_CHAR:
            case WM_MOUSEMOVE:
            case WM_LBUTTONDOWN:
            case WM_LBUTTONUP:
            case WM_LBUTTONDBLCLK:
            case WM_RBUTTONDOWN:
            case WM_RBUTTONUP:
            case WM_MBUTTONDOWN:
            case WM_MBUTTONUP:
            case WM_XBUTTONDOWN:
            case WM_XBUTTONUP:
            case WM_MOUSEWHEEL:
            case WM_MOUSEHWHEEL:
                return 0;
            default:
                break;
        }
    }

    g_heldGameInput.ObserveMessage(msg, wParam, lParam);
    // 未被消费的消息转发给原 WndProc
    // Forward unconsumed messages to the original WndProc
    const LRESULT result = original ? CallWindowProcW(original, hwnd, msg, wParam, lParam)
                                    : DefWindowProcW(hwnd, msg, wParam, lParam);
    if (msg == WM_NCDESTROY) {
        record->passThrough.store(true, std::memory_order_release);
        record->inChain.store(false, std::memory_order_release);
        record->hwnd.store(nullptr, std::memory_order_release);
    }
    return result;
}

// 恢复菜单打开前保存的光标，并通知原 WndProc 刷新光标
// Restore the cursor saved before the menu opened, and notify the original WndProc to refresh it
void OverlayInput::RestoreCursorOnWindowThread(HWND hwnd, WNDPROC original) {
    // 若菜单已重新打开，则忽略尚未处理的恢复光标请求。
    // Ignore a pending cursor restoration if the menu has already reopened.
    if (IsMenuOpen()) return;
    if (GetCapture() == hwnd) ReleaseCapture();
    HCURSOR restore = m_savedCursor ? m_savedCursor : LoadCursorW(nullptr, IDC_ARROW);
    m_savedCursor = nullptr;
    ::SetCursor(restore);
    if (original) {
        CallWindowProcW(original, hwnd, WM_SETCURSOR,
                        reinterpret_cast<WPARAM>(hwnd), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
    }
}

// Ctrl 快捷键优先读取窗口消息记录的修饰键状态；若消息漏记，则兜底读取物理键状态（排除 AltGr）。
// Ctrl shortcuts prefer window-message modifier state; when a press message was missed, fall back to physical key state (excluding AltGr).
bool OverlayInput::IsCtrlShortcutDown() const noexcept {
    const unsigned mods = m_editModifiers.load(std::memory_order_acquire);
    if ((mods & 48u) != 0u) return false;
    if ((mods & 3u) != 0u) return true;
    const auto asyncDown = [](int vk) {
        return (g_origGetAsyncKeyState ? g_origGetAsyncKeyState(vk) : ::GetAsyncKeyState(vk)) & 0x8000;
    };
    return !asyncDown(VK_MENU) && asyncDown(VK_CONTROL) != 0;
}

bool OverlayInput::HasActiveShortcutForKey(UINT vk) const noexcept {
    if (vk < 'A' || vk > 'Z') return false;
    const unsigned bit = 1u << (vk - 'A');
    return ((m_textShortcutActive.load(std::memory_order_acquire) |
             m_imeShortcutGuard.load(std::memory_order_acquire)) & bit) != 0u;
}

// 按窗口消息顺序记录修饰键与长按状态；IME 分流前调用，保证真实按键优先于异步键盘表。
// Record modifiers and holds in window-message order before IME dispatch, so real keys take precedence over asynchronous keyboard tables.
void OverlayInput::UpdateEditModifiers(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg != WM_KEYDOWN && msg != WM_SYSKEYDOWN && msg != WM_KEYUP && msg != WM_SYSKEYUP) return;
    // 输入法激活时按键也可能以 VK_PROCESSKEY 到达，先还原真实键码再记录。
    // Under an active IME a key can also arrive as VK_PROCESSKEY, so resolve the real key code before recording.
    const UINT rawVk = static_cast<UINT>(wParam);
    const UINT effVk = rawVk == VK_PROCESSKEY ? ResolveProcessKeyVk(hwnd, rawVk, lParam) : rawVk;
    const auto asyncDown = [](int vk) {
        return (g_origGetAsyncKeyState ? g_origGetAsyncKeyState(vk) : ::GetAsyncKeyState(vk)) & 0x8000;
    };
    const bool rightControl = effVk == VK_RCONTROL || (effVk == VK_CONTROL && (lParam & (1LL << 24)));
    const unsigned controlBit = rightControl ? 2u : 1u;
    const unsigned previousModifiers = m_editModifiers.load(std::memory_order_acquire);
    const bool physicalAlt = asyncDown(VK_MENU);
    const bool altGrRelease = physicalAlt &&
        (effVk == VK_CONTROL || effVk == VK_LCONTROL || effVk == VK_RCONTROL) &&
        (msg == WM_KEYUP || msg == WM_SYSKEYUP);
    const bool rightShift = effVk == VK_RSHIFT ||
        (effVk == VK_SHIFT && MapVirtualKeyW((lParam >> 16) & 0xff, MAPVK_VSC_TO_VK_EX) == VK_RSHIFT);
    // Alt 单独记录（16=左，32=右），AltGr 会附带伪造的左 Ctrl，不能当作 Ctrl 快捷键。
    // Alt is tracked separately (16=left, 32=right); AltGr adds a fake left Ctrl and must not act as a Ctrl shortcut.
    const bool rightAlt = effVk == VK_RMENU || (effVk == VK_MENU && (lParam & (1LL << 24)));
    const unsigned modifier =
        (effVk == VK_CONTROL || effVk == VK_LCONTROL || effVk == VK_RCONTROL) ? (rightControl ? 2u : 1u) :
        (effVk == VK_SHIFT || effVk == VK_LSHIFT || effVk == VK_RSHIFT) ? (rightShift ? 8u : 4u) :
        (effVk == VK_MENU || effVk == VK_LMENU || effVk == VK_RMENU) ? (rightAlt ? 32u : 16u) : 0u;
    const bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
    // 输入法只以 VK_PROCESSKEY 表达字母；伪键码不得覆盖此前 Ctrl 状态。
    // The IME expresses letters as VK_PROCESSKEY; its pseudo key must preserve the preceding Ctrl state.
    const bool imeLetter = rawVk == VK_PROCESSKEY && (effVk >= 'A' && effVk <= 'Z');
    // 输入法伪字母松键不影响修饰位；真实 Alt 松键负责结束 AltGr 状态。
    // IME pseudo-letter release leaves modifier bits intact; the real Alt release ends the AltGr state.
    // AltGr 松开时清除合成 Ctrl，避免下一次真实 Ctrl+A 被误认成 AltGr 字符。
    // Clear synthetic Ctrl when AltGr releases so the next real Ctrl+A is not mistaken for an AltGr character.
    if (altGrRelease) {
        m_editModifiers.store(ReleaseSyntheticAltGrControl(previousModifiers, msg == WM_SYSKEYUP,
            physicalAlt, controlBit), std::memory_order_release);
    } else if (!imeLetter && modifier != 0u) {
        if (down) m_editModifiers.fetch_or(modifier);
        else m_editModifiers.fetch_and(~modifier);
    }
    const unsigned bit = rawVk == VK_SPACE ? 1u : rawVk == 'R' ? 2u : rawVk == VK_RETURN ? 4u :
        rawVk == 'F' ? 8u : rawVk == VK_TAB ? 16u : rawVk == VK_ESCAPE ? 32u : 0u;
    if (down) m_holdKeys.fetch_or(bit);
    else m_holdKeys.fetch_and(~bit);
}

unsigned OverlayInput::ReleaseSyntheticAltGrControl(unsigned modifiers, bool systemMessage,
                                                    bool physicalAlt, unsigned controlBit) noexcept {
    // 系统菜单键松键代表 Windows 合成的 AltGr Ctrl；普通按键松键只清除其自身位。
    // A system-menu key release represents Windows' synthetic AltGr Ctrl; an ordinary release clears only its own bit.
    if (systemMessage && physicalAlt) return modifiers & ~controlBit;
    return modifiers & ~(controlBit | 0x10u);
}

bool OverlayInput::AcceptTextShortcut(UINT key) noexcept {
    if (key < 'A' || key > 'Z') return false;
    const unsigned bit = 1u << (key - 'A');
    // 同字母按下后，之前的按键已结束；自动重复仍由在按保护拒绝。
    // A new press of the same letter ends its previous key while auto-repeat remains rejected by the press guard.
    m_textShortcutReleased.fetch_and(~bit, std::memory_order_acq_rel);
    return (m_textShortcutActive.fetch_or(bit, std::memory_order_acq_rel) & bit) == 0u;
}

void OverlayInput::ClearTextShortcutGuards() noexcept {
    m_textShortcutActive.store(0u, std::memory_order_release);
    m_imeShortcutGuard.store(0u, std::memory_order_release);
    m_textShortcutReleased.store(0u, std::memory_order_release);
    m_imeShortcutReleased.store(0u, std::memory_order_release);
    m_imeShortcutCompleted.store(0u, std::memory_order_release);
}

bool OverlayInput::ConsumeTextShortcutCharacter(wchar_t character) noexcept {
    // 只吞掉已处理且已松开的组合键字符；其他字符到达时结束残留保护。
    // Swallow a character only from a handled, released shortcut; any other character ends residual guards.
    const wchar_t letter = character >= L'a' && character <= L'z' ? static_cast<wchar_t>(character - L'a' + L'A') : character;
    if (letter >= L'A' && letter <= L'Z') {
        const unsigned bit = 1u << (letter - L'A');
        if ((m_textShortcutReleased.fetch_and(~bit, std::memory_order_acq_rel) & bit) != 0u) {
            m_imeShortcutGuard.fetch_and(~bit, std::memory_order_acq_rel);
            m_imeShortcutReleased.fetch_and(~bit, std::memory_order_acq_rel);
            m_imeShortcutCompleted.fetch_and(~bit, std::memory_order_acq_rel);
            return true;
        }
    }
    m_textShortcutReleased.store(0u, std::memory_order_release);
    return false;
}

bool OverlayInput::ConsumeImeShortcutCharacter(wchar_t character) noexcept {
    // 输入法伪字符清除对应的已执行和已松键保护；其他字符结束保护阶段。
    // An IME character clears its consumed and released guards; another character ends the guard phase.
    const wchar_t letter = character >= L'a' && character <= L'z' ? static_cast<wchar_t>(character - L'a' + L'A') : character;
    if (letter >= L'A' && letter <= L'Z') {
        const unsigned bit = 1u << (letter - L'A');
        const unsigned guarded = m_imeShortcutGuard.fetch_and(~bit, std::memory_order_acq_rel);
        const unsigned released = m_imeShortcutReleased.fetch_and(~bit, std::memory_order_acq_rel);
        if (((guarded | released) & bit) != 0u) {
            if ((m_imeShortcutCompleted.fetch_and(~bit, std::memory_order_acq_rel) & bit) != 0u) {
                // 若字符在按键松开前已到达并被吞掉，同步清掉在按标记，防止松键时再次触发保护。
                // If the character arrived before key release and was swallowed, clear the active bit so release does not re-arm the guard.
                m_textShortcutActive.fetch_and(~bit, std::memory_order_acq_rel);
                return true;
            }
            return !IsCtrlShortcutDown();
        }
    }
    m_imeShortcutReleased.store(0u, std::memory_order_release);
    return false;
}

// 菜单打开时的消息处理入口；返回 true 表示消息已被消费
// Message handler while the menu is open; returns true when the message was consumed
bool OverlayInput::HandleWin32Message(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    (void)hwnd;
    // [GameHTML] clickeffectpanel.html:69-73 #ClickEffect 独立于控件拾取；在编辑、录制和弹窗消费之前记录按下。
    // [GameHTML] clickeffectpanel.html:69-73 #ClickEffect is independent of picking; capture presses before editors, binding capture and modals consume them.
    if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK ||
        msg == WM_RBUTTONDOWN || msg == WM_RBUTTONDBLCLK) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_mouseState.clickEffect = {static_cast<float>(GET_X_LPARAM(lParam)),
                                   static_cast<float>(GET_Y_LPARAM(lParam)), GetTickCount64(), true};
    }
    // 松开、失焦即时撤销计时；事件队列仍只接收首次按下。
    // Release or focus loss immediately cancels holds; the action queue still accepts only initial presses.
    if (msg == WM_KILLFOCUS || (msg == WM_ACTIVATEAPP && !wParam)) {
        m_holdKeys.store(0);
        m_editModifiers.store(0);
        ClearTextShortcutGuards();
        m_holdPad.store(0);
        std::lock_guard<std::mutex> lock(m_mutex);
        m_mouseState.leftDown = false;
        m_pendingActions.clear();
        m_shortcutPressCount = 0;
        m_mouseState.clickEffect = {};
    }
    // 未聚焦输入框时清空输入法补发的延迟 Ctrl 状态，避免下一次聚焦把普通字母当成组合键。
    // Clear Ctrl state left by delayed IME messages while the editor is unfocused so the next plain letter is not treated as a shortcut.
    if (!m_textEditing.load(std::memory_order_acquire) &&
        (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYUP)) {
        m_editModifiers.store(0, std::memory_order_release);
        ClearTextShortcutGuards();
    }
    UpdateEditModifiers(hwnd, msg, wParam, lParam);

    // 1. 快捷键录制模式（键盘与手柄严格互斥）
    // 1. Keybind capture mode (keyboard and gamepad are strictly exclusive)
    if (m_capturingKeybind.load(std::memory_order_acquire)) {
        const KeybindCaptureMode mode = m_captureMode.load(std::memory_order_acquire);
        if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
            const UINT vk = ResolveProcessKeyVk(hwnd, static_cast<UINT>(wParam), lParam);

            // Esc 取消录制（键盘与手柄录制模式均支持按 Esc 取消）
            // Esc cancels capture (both keyboard and gamepad capture modes support Esc to cancel)
            if (vk == VK_ESCAPE) {
                m_pendingModifierVk.store(0, std::memory_order_release);
                FinishKeybindCapture({ false, true, {} });
                return true;
            }

            // 手柄绑定控件绝不接受普通键盘按键
            // The gamepad binding control never accepts ordinary keyboard keys
            if (mode == KeybindCaptureMode::GamepadOnly) {
                return true;
            }

            // 忽略自动重复：按住启动录制的 Enter/F 不能被录成新绑定，只接受新的按下。
            // Ignore auto-repeat: the held Enter/F that started capture must not be recorded; only fresh presses count.
            if ((lParam & (1LL << 30)) != 0) return true;

            // Delete/Back 清除当前绑定
            // Delete/Back clears the current binding
            if (vk == VK_DELETE || vk == VK_BACK) {
                m_pendingModifierVk.store(0, std::memory_order_release);
                FinishKeybindCapture({ true, false, {} });
                return true;
            }

            // 修饰键按下：暂存为待定修饰键，若松开前未按其他键，则作为单独按键录制
            // Modifier pressed: record as pending modifier; if released without another key, captured alone
            if (IsModifierVk(vk)) {
                UINT normalized = vk;
                if (vk == VK_LSHIFT || vk == VK_RSHIFT) normalized = VK_SHIFT;
                else if (vk == VK_LCONTROL || vk == VK_RCONTROL) normalized = VK_CONTROL;
                else if (vk == VK_LMENU || vk == VK_RMENU) normalized = VK_MENU;
                m_pendingModifierVk.store(normalized, std::memory_order_release);
                return true;
            }

            // 伴随其他普通按键按下，清空单独修饰键的待定状态
            // When another regular key is pressed with modifiers, clear pending standalone modifier
            m_pendingModifierVk.store(0, std::memory_order_release);
            CaptureKeyboardMouseBinding(vk, true);
            return true;
        }

        // 鼠标中键按下：录制为鼠标中键绑定（VK_MBUTTON = 4）
        // Middle mouse button pressed: record as middle-click binding (VK_MBUTTON = 4)
        if (msg == WM_MBUTTONDOWN && mode != KeybindCaptureMode::GamepadOnly) {
            m_pendingModifierVk.store(0, std::memory_order_release);
            CaptureKeyboardMouseBinding(VK_MBUTTON, true);
            return true;
        }

        // 鼠标侧键按下：录制为鼠标侧键 X1/X2 绑定（VK_XBUTTON1 = 5, VK_XBUTTON2 = 6）
        // Side mouse button pressed: record as side buttons X1/X2 binding (VK_XBUTTON1 = 5, VK_XBUTTON2 = 6)
        if (msg == WM_XBUTTONDOWN && mode != KeybindCaptureMode::GamepadOnly) {
            m_pendingModifierVk.store(0, std::memory_order_release);
            const WORD btn = GET_XBUTTON_WPARAM(wParam);
            CaptureKeyboardMouseBinding((btn == XBUTTON2) ? VK_XBUTTON2 : VK_XBUTTON1, true);
            return true;
        }

        // 松开修饰键：若此时仍处于待定状态，说明玩家单独按下了该修饰键（例如单独 Shift）
        // Release modifier: if still pending, the user pressed the modifier alone (such as standalone Shift)
        if (msg == WM_KEYUP || msg == WM_SYSKEYUP) {
            const UINT pending = m_pendingModifierVk.exchange(0, std::memory_order_acq_rel);
            if (pending != 0 && mode != KeybindCaptureMode::GamepadOnly) {
                CaptureKeyboardMouseBinding(pending, false);
                return true;
            }
            return true;
        }

        // 字符消息直接吞掉，避免产生额外的字符输入
        // Swallow WM_CHAR to prevent extraneous character typing
        if (msg == WM_CHAR) return true;
        // 鼠标消息（移动、左键按下/抬起、右键按下/抬起、滚轮）继续落入下方常规分支，更新鼠标状态以便点击底部按键提示栏或绑定
        // Mouse messages (move, left down/up, right down/up, wheel) fall through to the regular branch below to update mouse state for keyguide clicks or bindings
    }

    // 2. 文本行内编辑模式（单行 / 多行 + 完整光标、剪贴板、防双重退格）
    // 2. Inline text-editing mode (single/multi-line + full caret, clipboard, double-backspace guard)
    if (m_textEditing.load(std::memory_order_acquire)) {
        if (msg == WM_UNICHAR) {
            if (wParam == UNICODE_NOCHAR) return true;
            // Ctrl 快捷键期间输入法不得把按键当成字符上屏。
            // While a Ctrl shortcut is held the IME must not commit the key as typed text.
            if (ConsumeImeShortcutCharacter(static_cast<wchar_t>(wParam))) return true;
            // Unicode 标量上限为 0x10FFFF；窗口消息中的单字符不应携带代理项。
            // Unicode scalars end at 0x10FFFF; a single character in a window message must not carry a surrogate.
            if (wParam < 0x20 || wParam > 0x10FFFF || (wParam >= 0xd800 && wParam <= 0xdfff)) return true;
            wchar_t units[2]{};
            int count = 1;
            if (wParam > 0xffff) {
                // 标准 UTF-16 编码：高项保留 20 位标量的高 10 位，低项保留低 10 位。
                // Standard UTF-16 encoding: the high unit holds the upper ten scalar bits and the low unit holds ten bits.
                const auto scalar = static_cast<std::uint32_t>(wParam - 0x10000u);
                units[0] = static_cast<wchar_t>(0xd800u + (scalar >> 10));
                units[1] = static_cast<wchar_t>(0xdc00 + (scalar & 0x3ff)); count = 2;
            } else units[0] = static_cast<wchar_t>(wParam);
            const auto text = WideToUtf8Slice(units, count);
            std::lock_guard<std::mutex> lock(m_mutex);
            m_pendingHighSurrogate = 0;
            m_textEvents.appendedUtf8 += text;
            m_textEvents.keyEvents.push_back({TextKeyAction::InsertText, false, false, text});
            return true;
        }
        if (msg == WM_COPY || msg == WM_CUT || msg == WM_PASTE || msg == WM_UNDO || msg == WM_CLEAR) {
            std::lock_guard<std::mutex> lock(m_mutex);
            const auto action = msg == WM_COPY ? TextKeyAction::Copy : msg == WM_CUT ? TextKeyAction::Cut : msg == WM_PASTE ? TextKeyAction::Paste : msg == WM_UNDO ? TextKeyAction::Undo : TextKeyAction::Delete;
            m_textEvents.keyEvents.push_back({action});
            return true;
        }
        if (msg == WM_CHAR) {
            // Ctrl 快捷键期间输入法不得把按键当成字符插入。
            // While a Ctrl shortcut is held the IME must not insert the key as typed text.
            // 字符分流依据消息记录的 AltGr、Ctrl 与已处理字母的保护，不读取异步物理状态。
            // Character dispatch uses AltGr and Ctrl recorded by messages plus handled-letter guards, never asynchronous physical state.
            const wchar_t character = static_cast<wchar_t>(wParam);
            const unsigned modifiers = m_editModifiers.load(std::memory_order_acquire);
            const bool altGrCharacter = (modifiers & 48u) != 0u;
            // 窗口完全不聚焦时，系统可能省略 Ctrl 松键；同一编辑会话的标记字符结束保护。
            // An unfocused window may miss the Ctrl release; a tagged matching character in the same session ends its guard.
            if (ShouldGuardVirtualImeCharacter(GetMessageExtraInfo(), m_textEditing.load(), m_editSession.load(),
                                               character, m_imeShortcutReleased.load(std::memory_order_acquire))) {
                ConsumeImeShortcutCharacter(character);
                ConsumeTextShortcutCharacter(character);
                return true;
            }
            // AltGr 字符优先上屏，不能被残留的快捷 Ctrl 拦截。
            // AltGr characters insert first and cannot be blocked by a residual shortcut Ctrl.
            if (ConsumeTextShortcutCharacter(character) ||
                ConsumeImeShortcutCharacter(character) ||
                (!altGrCharacter && IsCtrlShortcutDown())) return true;
            const wchar_t ch = static_cast<wchar_t>(wParam);
            // 控制字符由 WM_KEYDOWN 统一处理，避免 Backspace/Enter 双重触发
            // Control characters are handled uniformly in WM_KEYDOWN to avoid double-firing Backspace/Enter
            // 只接受可打印字符（>=0x20 且排除 DEL 0x7F）
            // Accept only printable chars (>=0x20 except DEL 0x7F)
            if (ch >= 0x20 && ch != 0x7F) {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (ch >= 0xd800 && ch <= 0xdbff) { m_pendingHighSurrogate = ch; return true; }
                std::string inserted;
                if (ch >= 0xdc00 && ch <= 0xdfff) {
                    if (!m_pendingHighSurrogate) return true;
                    const wchar_t pair[] = {m_pendingHighSurrogate, ch};
                    inserted = WideToUtf8Slice(pair, 2);
                } else {
                    inserted = WideCharToUtf8(ch);
                }
                m_pendingHighSurrogate = 0;
                m_textEvents.appendedUtf8 += inserted;
                m_textEvents.keyEvents.push_back({TextKeyAction::InsertText, false, false, inserted});
            }
            return true;
        }
        if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
            const UINT rawVk = static_cast<UINT>(wParam);
            const UINT vk = ResolveProcessKeyVk(hwnd, rawVk, lParam);
            // Ctrl+Alt（含 AltGr）用于输入字符（如波兰语 AltGr+A = ą），不作为编辑快捷键。
            // Ctrl+Alt (including AltGr) types characters (e.g. Polish AltGr+A = ą) and is not an editing shortcut.
            const bool altGrLetter = rawVk == VK_PROCESSKEY && vk >= 'A' && vk <= 'Z' &&
                (m_editModifiers.load(std::memory_order_acquire) & 48u) != 0u;
            if (altGrLetter) return false;
            const bool ctrl = IsCtrlShortcutDown();
            const bool imeLetter = rawVk == VK_PROCESSKEY && vk >= 'A' && vk <= 'Z';
            // 输入法伪字母没有 Ctrl 按下时，按普通文字继续交给系统输入法。
            // An IME letter without Ctrl held remains normal text for the system IME.
            if (imeLetter && !ctrl) return false;
            const bool shift = (m_editModifiers.load()&12u) || ((g_origGetAsyncKeyState ? g_origGetAsyncKeyState(VK_SHIFT) : ::GetAsyncKeyState(VK_SHIFT))&0x8000);
            const bool multiline = m_textMultiline.load(std::memory_order_acquire);
            // 确认只接收首次按下，取消后不能由系统按键重复重新起计时。
            // Confirmation accepts initial presses only; key repeat cannot restart a canceled hold.
            if ((lParam & (1LL<<30)) && (vk==VK_TAB || (vk==VK_RETURN && !multiline))) return true;

            std::unique_lock<std::mutex> lock(m_mutex);
            // Ctrl 组合键处理文本编辑；Enter 统一由单行与多行分支处理。
            // Ctrl combinations handle text editing; Enter uses the shared single-line/multiline branch below.
            if (ctrl && !IsModifierVk(vk)) {
                // 同一次按键的自动重复只执行一次编辑动作。
                // Auto-repeat from one physical key press executes its editing action only once.
                if (vk >= 'A' && vk <= 'Z') {
                    if (!AcceptTextShortcut(vk)) return true;
                    if (imeLetter) m_imeShortcutGuard.fetch_or(1u << (vk - 'A'), std::memory_order_release);
                }
                const auto markImeDone = [&]() {
                    if (imeLetter && vk >= 'A' && vk <= 'Z') {
                        m_imeShortcutCompleted.fetch_or(1u << (vk - 'A'), std::memory_order_release);
                    }
                };
                if (vk == 'A') { m_textEvents.keyEvents.push_back({ TextKeyAction::SelectAll, false }); markImeDone(); return true; }
                if (vk == 'C') { m_textEvents.keyEvents.push_back({ TextKeyAction::Copy, false }); markImeDone(); return true; }
                if (vk == 'X') { m_textEvents.keyEvents.push_back({ TextKeyAction::Cut, false }); markImeDone(); return true; }
                if (vk == 'V') { m_textEvents.keyEvents.push_back({ TextKeyAction::Paste, false }); markImeDone(); return true; }
                if (vk == 'Z') { m_textEvents.keyEvents.push_back({ shift ? TextKeyAction::Redo : TextKeyAction::Undo }); markImeDone(); return true; }
                if (vk == 'Y') { m_textEvents.keyEvents.push_back({ TextKeyAction::Redo }); markImeDone(); return true; }
                if (vk == VK_INSERT) { m_textEvents.keyEvents.push_back({ TextKeyAction::Copy }); return true; }
            }
            if (shift && vk == VK_INSERT) { m_textEvents.keyEvents.push_back({TextKeyAction::Paste}); return true; }
            if (shift && vk == VK_DELETE) { m_textEvents.keyEvents.push_back({TextKeyAction::Cut}); return true; }
            if (vk == VK_PRIOR || vk == VK_NEXT) {
                lock.unlock();
                if (!IsVirtualImeInput(GetMessageExtraInfo())) QueueVirtualKey(vk);
                return true;
            }
            // 普通编辑键
            // Regular editing keys
            switch (vk) {
                case VK_RETURN:
                    // 多行 Enter（包括 Ctrl/Shift 组合）只换行，保存使用独立的 Tab 键。
                    // Multiline Enter (including Ctrl/Shift combinations) only inserts a newline; saving uses the separate Tab key.
                    if (multiline) {
                        m_textEvents.keyEvents.push_back({ TextKeyAction::InsertNewline, shift });
                    } else {
                        m_textEvents.confirm = true;
                        m_textEvents.keyEvents.push_back({ TextKeyAction::Confirm, false });
                    }
                    return true;
                case VK_TAB:
                    // Tab 键确认提交文本编辑
                    // Tab key confirms text editing
                    m_textEvents.confirm = true;
                    m_textEvents.keyEvents.push_back({ TextKeyAction::Confirm, false });
                    return true;
                case VK_ESCAPE: {
                    // 输入法组合串或候选词框激活时，第一次按 ESC 仅取消当前拼音/候选窗，绝不退出编辑或关闭菜单
                    // When IME composition or candidate list is active, first ESC only cancels the IME session without exiting editing or closing the menu
                    const bool imeComposing = m_imeActive || !m_imeComp.empty() ||
                                              TsfImeManager::Instance().GetSnapshot().visible;
                    if (imeComposing) {
                        lock.unlock();
                        TsfImeManager::Instance().EndVirtualInputOnWindowThread();
                        if (hwnd && IsWindow(hwnd)) {
                            if (HIMC imc = ImmGetContext(hwnd)) {
                                ImmNotifyIME(imc, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
                                ImmReleaseContext(hwnd, imc);
                            }
                        }
                        lock.lock();
                        m_imeComp.clear();
                        m_imeActive = false;
                        m_imeCursorPos = -1;
                        TsfImeManager::Instance().ClearSnapshot();
                        return true;
                    }
                    m_textEvents.cancel = true;
                    m_textEvents.keyEvents.push_back({ TextKeyAction::Cancel, false });
                    return true;
                }
                case VK_BACK:
                    ++m_textEvents.backspaceCount;
                    m_textEvents.keyEvents.push_back({ TextKeyAction::Backspace, shift, ctrl });
                    return true;
                case VK_DELETE:
                    m_textEvents.keyEvents.push_back({ TextKeyAction::Delete, shift, ctrl });
                    return true;
                case VK_LEFT:
                    m_textEvents.keyEvents.push_back({ TextKeyAction::MoveLeft, shift, ctrl });
                    return true;
                case VK_RIGHT:
                    m_textEvents.keyEvents.push_back({ TextKeyAction::MoveRight, shift, ctrl });
                    return true;
                case VK_UP:
                    m_textEvents.keyEvents.push_back({ TextKeyAction::MoveUp, shift });
                    return true;
                case VK_DOWN:
                    m_textEvents.keyEvents.push_back({ TextKeyAction::MoveDown, shift });
                    return true;
                case VK_HOME:
                    m_textEvents.keyEvents.push_back({ TextKeyAction::Home, shift, ctrl });
                    return true;
                case VK_END:
                    m_textEvents.keyEvents.push_back({ TextKeyAction::End, shift, ctrl });
                    return true;
                default:
                    return true;
            }
        }
        if (msg == WM_KEYUP || msg == WM_SYSKEYUP) {
            // 字母松键转为一次迟到字符保护，避免松键周围的字符误插入。
            // The letter release becomes a one-character guard so adjacent delayed text cannot insert accidentally.
            const UINT releasedKey = ResolveProcessKeyVk(hwnd, static_cast<UINT>(wParam), lParam);
            if (releasedKey >= 'A' && releasedKey <= 'Z') {
                const unsigned bit = 1u << (releasedKey - 'A');
                const bool wasActive = (m_textShortcutActive.fetch_and(~bit, std::memory_order_acq_rel) & bit) != 0u;
                const bool wasGuarded = (m_imeShortcutGuard.fetch_and(~bit, std::memory_order_acq_rel) & bit) != 0u;
                if (wasActive) m_textShortcutReleased.fetch_or(bit, std::memory_order_acq_rel);
                if (wasGuarded) m_imeShortcutReleased.fetch_or(bit, std::memory_order_acq_rel);
            }
            return true;
        }
        // 鼠标消息继续落入下方常规分支，以便点击输入框定位光标或点击外部提交退出
        // Mouse messages fall through to the regular branch below, so clicking the input box positions the caret and clicking outside commits/exits
    }

    // 3. 常规键鼠交互
    // 3. Regular keyboard/mouse interaction
    switch (msg) {
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
            // 还原输入法激活态下的 VK_PROCESSKEY，避免中文输入法开启时导航/快捷键失效
            // Resolve VK_PROCESSKEY when IME is active so navigation and hotkeys still work under CJK IME
            const UINT vk = ResolveProcessKeyVk(hwnd, static_cast<UINT>(wParam), lParam);
            // bit 30 表示按键自动重复；导航键允许连发，单次触发动作键忽略重复按下
            // bit 30 marks key auto-repeat; navigation keys allow repeat, single-shot action keys ignore repeats
            const bool isRepeat = (lParam & (1LL << 30)) != 0;
            // 单次按下进入有界队列，编辑和录制分支已经提前返回。
            // Queue single presses with a fixed bound; editing and binding capture already returned above.
            if (!isRepeat && !MatchesToggleKey(vk) && !(m_editModifiers.load()&15u)) {
                std::lock_guard<std::mutex> lock(m_mutex);
                if (m_shortcutPressCount < m_shortcutPresses.size()) m_shortcutPresses[m_shortcutPressCount++] = {vk, false};
            }
            // 再按一次开关热键则关闭菜单
            // Pressing the toggle hotkey again closes the menu
            if (MatchesToggleKey(vk)) {
                const ULONGLONG now = GetTickCount64();
                m_lastWndProcToggleTick.store(now, std::memory_order_release);
                if (!isRepeat && (now - m_lastPollToggleTick.load(std::memory_order_acquire) > 120)) {
                    PushAction(OverlayAction::ToggleOpen);
                }
                return true;
            }
            // 轮盘内 Z 与 C 移动高亮条目、A 与 D 调节数值，方向键不参与轮盘操作；弹窗占用时输入仍交给弹窗处理。
            // Inside the wheel Z and C move the highlighted entry and A and D adjust values, the arrow keys take no part in wheel operation, and dialogs keep handling their input.
            const bool radialKeys = IsRadialActive() && !ModRegistry::Instance().GetActiveDialog();
            switch (vk) {
                // Esc 键作为逐级返回键：取消弹窗 -> 退出第三层 -> 返回模组列表 -> 关闭菜单（开关热键 F5 负责直接切换开关）
                // Esc acts as hierarchical Back: cancel modal -> exit custom page -> return to mod list -> close menu (toggle hotkey F5 directly toggles the menu)
                case VK_ESCAPE: {
                    const ULONGLONG now = GetTickCount64();
                    m_lastWndProcEscTick.store(now, std::memory_order_release);
                    if (!isRepeat && (now - m_lastPollEscTick.load(std::memory_order_acquire) > 120)) {
                        PushAction(OverlayAction::BackOrClose);
                    }
                    return true;
                }
                case VK_UP:
                case 'W':       PushAction(OverlayAction::NavUp); return true;
                case VK_DOWN:
                case 'S':       PushAction(OverlayAction::NavDown); return true;
                // 轮盘内 A 与 D 调节数值，与设置页一致；左右方向键不再参与轮盘操作。
                // Inside the wheel A and D adjust values like the settings page; the left and right arrow keys take no part in the wheel.
                case VK_LEFT:
                    if (radialKeys) return true;
                    PushAction(OverlayAction::NavLeft);
                    return true;
                case VK_RIGHT:
                    if (radialKeys) return true;
                    PushAction(OverlayAction::NavRight);
                    return true;
                case 'A':       PushAction(OverlayAction::NavLeft); return true;
                case 'D':       PushAction(OverlayAction::NavRight); return true;
                // 对齐游戏 inputmap_common.xml：SettingViewUiCommonX = F (选择/激活，保留 Enter)，SettingViewUiCommonA = Space (应用/保存，保留 Tab 兼容)
                // Aligned with game inputmap_common.xml: SettingViewUiCommonX = F (Select/Activate, Enter kept), SettingViewUiCommonA = Space (Apply/Save, Tab kept)
                case 'F':
                    if ((::GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) {
                        if (!isRepeat) PushAction(OverlayAction::Search);
                        return true;
                    }
                    if (!isRepeat) PushAction(OverlayAction::Activate);
                    return true;
                case VK_RETURN: if (!isRepeat) PushAction(OverlayAction::Activate); return true;
                case VK_TAB:
                    return true;
                // 轮盘内 T 与模组菜单一致：悬停条目时删除，否则打开菜单添加；菜单内仍是编辑目录路径。
                // Inside the wheel T matches the mod menu: delete the hovered entry or open the menu to add one;
                // inside the menu it still edits the directory path.
                case 'T':       if (!isRepeat) PushAction(IsRadialActive() ? OverlayAction::RadialAddOrRemove : OverlayAction::EditPath); return true;
                case 'H':       if (!isRepeat) PushAction(OverlayAction::OpenModHomepage); return true;
                case VK_SPACE:  if (!isRepeat) PushAction(OverlayAction::SaveSettings); return true;
                // 搜索快捷键：V 键或 Ctrl+F（单键无冲突，底部按键提示栏直接展示）
                // Search hotkey: V or Ctrl+F (conflict-free single key shown directly in the bottom keyguide bar)
                case 'V':       if (!isRepeat) PushAction(OverlayAction::Search); return true;
                // 对齐游戏 SubMenuMoveLeft2/Right2 (Z/C) 与 SettingViewSubMenuMoveLeft/Right (Q/E)
                // Aligned with the game's SubMenuMoveLeft2/Right2 (Z/C) and SettingViewSubMenuMoveLeft/Right (Q/E)
                case 'Q':
                case VK_PRIOR:  if (!isRepeat) PushAction(OverlayAction::PrevTab); return true;
                case 'E':
                case VK_NEXT:   if (!isRepeat) PushAction(OverlayAction::NextTab); return true;
                // 轮盘内 Z 与 C 移动高亮条目，完整菜单中仍然切换页签。
                // Inside the wheel Z and C move the highlighted entry; the full menu keeps them as previous and next tab.
                case 'Z':       if (!isRepeat) PushAction(radialKeys ? OverlayAction::RadialMovePrev : OverlayAction::PrevTab); return true;
                case 'C':       if (!isRepeat) PushAction(radialKeys ? OverlayAction::RadialMoveNext : OverlayAction::NextTab); return true;
                // 对齐游戏 SettingViewUiCommonY：键盘为 R（手柄为 Y）
                // Aligned with the game's SettingViewUiCommonY: R on keyboard (Y on gamepad)
                case 'R':       if (!isRepeat) PushAction(OverlayAction::ResetDefault); return true;
                // Del 只清空选择器搜索：轮盘条目改由 T 删除，与模组菜单保持一致。
                // Del only clears picker searches; wheel entries are deleted with T, matching the mod menu.
                case VK_DELETE: if (!isRepeat) PushAction(OverlayAction::ClearSearch); return true;
                default:        break;
            }
            return false;
        }

        case WM_MOUSEMOVE: {
            m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
            const float mx = static_cast<float>(GET_X_LPARAM(lParam));
            const float my = static_cast<float>(GET_Y_LPARAM(lParam));
            std::lock_guard<std::mutex> lock(m_mutex);
            // 移动超过 0.5px 才标记 moved，过滤抖动
            // Mark moved only when displaced more than 0.5px, to filter jitter
            if (!m_mouseState.valid || std::fabs(mx - m_mouseState.x) > 0.5f || std::fabs(my - m_mouseState.y) > 0.5f) {
                m_mouseState.moved = true;
            }
            m_mouseState.x = mx;
            m_mouseState.y = my;
            m_mouseState.valid = true;
            return true;
        }

        case WM_CAPTURECHANGED:
        case WM_KILLFOCUS: {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_mouseState.leftDown = false;
            m_mouseState.leftReleased = true;
            return false;
        }
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: {
            if (hwnd) SetCapture(hwnd);
            // 左键按下（含双击）记录一次点击
            // Left button down (including double-click) records a click
            m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
            std::lock_guard<std::mutex> lock(m_mutex);
            m_mouseState.x = static_cast<float>(GET_X_LPARAM(lParam));
            m_mouseState.y = static_cast<float>(GET_Y_LPARAM(lParam));
            m_mouseState.valid = true;
            m_mouseState.leftDown = true;
            m_mouseState.leftClicked = true;
            const ULONGLONG now = GetTickCount64();
            const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            const bool same = m_lastTextClickTick && now - m_lastTextClickTick <= GetDoubleClickTime() &&
                std::abs(point.x - m_lastTextClickPos.x) <= GetSystemMetrics(SM_CXDOUBLECLK) / 2 &&
                std::abs(point.y - m_lastTextClickPos.y) <= GetSystemMetrics(SM_CYDOUBLECLK) / 2;
            m_textClickCount = same ? m_textClickCount % 3 + 1 : 1;
            if (msg == WM_LBUTTONDBLCLK && m_textClickCount == 1) m_textClickCount = 2;
            m_mouseState.clickCount = m_textClickCount;
            m_mouseState.shiftHeld = (wParam & MK_SHIFT) != 0;
            m_lastTextClickTick = now;
            m_lastTextClickPos = point;
            return true;
        }

        case WM_LBUTTONUP: {
            if (hwnd && GetCapture() == hwnd) ReleaseCapture();
            m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
            std::lock_guard<std::mutex> lock(m_mutex);
            m_mouseState.x = static_cast<float>(GET_X_LPARAM(lParam));
            m_mouseState.y = static_cast<float>(GET_Y_LPARAM(lParam));
            m_mouseState.valid = true;
            m_mouseState.leftDown = false;
            m_mouseState.leftReleased = true;
            return true;
        }

        case WM_RBUTTONDOWN: {
            m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
            std::lock_guard<std::mutex> lock(m_mutex);
            m_mouseState.x = static_cast<float>(GET_X_LPARAM(lParam));
            m_mouseState.y = static_cast<float>(GET_Y_LPARAM(lParam));
            m_mouseState.valid = true;
            m_mouseState.rightClicked = true;
            return true;
        }

        case WM_XBUTTONDOWN: {
            // 对齐游戏 MainMenuMouseClose：鼠标侧键 XBUTTON1 返回/关闭
            // Aligned with the game's MainMenuMouseClose: mouse side button XBUTTON1 goes back/closes
            if (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) {
                m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
                PushAction(OverlayAction::BackOrClose);
                return true;
            }
            break;
        }

        case WM_MOUSEWHEEL: {
            m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
            // WHEEL_DELTA=120 表示滚轮一格
            // WHEEL_DELTA=120 means one wheel notch
            const short delta = GET_WHEEL_DELTA_WPARAM(wParam);
            std::lock_guard<std::mutex> lock(m_mutex);
            m_mouseState.wheelDelta += static_cast<float>(delta) / static_cast<float>(WHEEL_DELTA);
            return true;
        }

        default:
            break;
    }

    return false;
}

// 兜底：菜单打开但游戏用 SetCursor 隐藏光标、且未发 WM_MOUSEMOVE 时，用屏幕坐标更新鼠标位置
// Fallback: when the menu is open but the game hides the cursor via SetCursor and no WM_MOUSEMOVE arrives, update the mouse position from screen coordinates
void OverlayInput::UpdateCursorFallback() {
    if (!m_menuOpen.load(std::memory_order_acquire)) return;
    HWND hwnd = m_attachedHwnd.load(std::memory_order_acquire);
    if (!hwnd || !IsWindow(hwnd)) return;

    POINT pt{};
    if (!GetCursorPos(&pt)) return;
    if (!ScreenToClient(hwnd, &pt)) return;

    const float mx = static_cast<float>(pt.x);
    const float my = static_cast<float>(pt.y);
    std::lock_guard<std::mutex> lock(m_mutex);
    // 位移超过 1px 才更新并标记 moved
    // Update and mark moved only when displaced more than 1px
    if (!m_mouseState.valid || std::fabs(mx - m_mouseState.x) > 1.0f || std::fabs(my - m_mouseState.y) > 1.0f) {
        m_mouseState.x = mx;
        m_mouseState.y = my;
        m_mouseState.valid = true;
        m_mouseState.moved = true;
        m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
    }
}

void OverlayInput::PollLateLoadedInputHooks() {
    if (m_shuttingDown.load(std::memory_order_acquire)) return;
    if (!m_attachedHwnd.load(std::memory_order_acquire)) return;
    bool needsInstall = false;
    for (std::size_t slot = 0; slot < std::size(kXInputDlls); ++slot) {
        if (HMODULE mod = GetModuleHandleW(kXInputDlls[slot]);
            mod && mod != g_xinputObservedHandles[slot].load(std::memory_order_acquire)) {
            needsInstall = true;
            break;
        }
    }
    if (needsInstall) InstallXInputInlineHooks();
}

// 每帧轮询手柄：菜单内把输入翻译成菜单动作，菜单外只响应开关组合键
// Poll the gamepad every frame: translate input into menu actions while the menu is open, only watch the toggle combo while closed
void OverlayInput::UpdateGamepad() {
    if (m_virtualGamepadActive) return;
    XINPUT_STATE state{};
    DWORD dwResult = ERROR_DEVICE_NOT_CONNECTED;
    // XInput 最多支持 4 个用户
    // XInput supports up to 4 users
    for (DWORD i = 0; i < 4; ++i) {
        dwResult = ReadXInputStateBypass(i, &state);
        if (dwResult == ERROR_SUCCESS) break;
    }

    // 没有可用手柄：清空历史状态
    // No gamepad available: reset history state
    if (dwResult != ERROR_SUCCESS) {
        m_holdPad.store(0);
        m_prevGamepadButtons = 0;
        m_prevLeftTrigger = 0;
        m_prevRightTrigger = 0;
        m_prevToggleComboDown = false;
        m_radialPadHeld.store(false, std::memory_order_release);
        m_prevRadialPadDown = false;
        m_radialStickX.store(0.0f, std::memory_order_release);
        m_radialStickY.store(0.0f, std::memory_order_release);
        return;
    }

    // 游戏窗口不在前台时手柄不驱动菜单：只同步历史状态，回到前台时仍按住的键不会被当成新按下
    // The gamepad never drives the menu while the game window is not foreground: only sync history, so buttons still held on refocus are not new presses
    if (const HWND attached = GetAttachedWindow(); attached && GetForegroundWindow() != attached) {
        const std::uint32_t padMask = m_togglePadMask.load(std::memory_order_acquire);
        m_holdPad.store(0);
        m_prevGamepadButtons = state.Gamepad.wButtons;
        m_prevLeftTrigger = state.Gamepad.bLeftTrigger;
        m_prevRightTrigger = state.Gamepad.bRightTrigger;
        m_prevToggleComboDown = padMask != 0u && (crimson::PadButtons(state.Gamepad) & padMask) == padMask;
        m_lastNavDir = 0;
        m_navHoldStartTick = 0;
        m_lastNavRepeatTick = 0;
        return;
    }

    ProcessGamepadState(state);
}

#ifdef CMM_UNIT_TESTS
void OverlayInput::SetXInputReaderForTests(DWORD (WINAPI* reader)(DWORD, XINPUT_STATE*)) {
    g_testXInputReader.store(reader, std::memory_order_release);
}
#endif

void OverlayInput::SetVirtualGamepadState(const XINPUT_GAMEPAD& gamepad) {
    const bool active = gamepad.wButtons || gamepad.bLeftTrigger || gamepad.bRightTrigger ||
        gamepad.sThumbLX || gamepad.sThumbLY || gamepad.sThumbRX || gamepad.sThumbRY;
    if (!active && !m_virtualGamepadActive) return;
    m_virtualGamepadActive = active;
    XINPUT_STATE state{}; state.Gamepad = gamepad;
    ProcessGamepadState(state);
}

void OverlayInput::ProcessGamepadState(const XINPUT_STATE& state) {
    const WORD buttons = state.Gamepad.wButtons;
    const HWND attached = GetAttachedWindow();
    m_holdPad.store(!attached || GetForegroundWindow() == attached ? buttons : 0);
    // 上升沿：本帧新按下的键
    // Rising edge: buttons newly pressed this frame
    const WORD pressed = static_cast<WORD>(buttons & ~m_prevGamepadButtons);
    const ULONGLONG now = GetTickCount64();

    const std::uint32_t padMask = m_togglePadMask.load(std::memory_order_acquire);
    const std::uint32_t curPadBits = crimson::PadButtons(state.Gamepad);
    // 组合键全部按下才算开关组合
    // The whole toggle combo must be held
    const bool toggleComboDown = (padMask != 0u) && ((curPadBits & padMask) == padMask);

    // 轮盘组合键：全部按住才算按下，与菜单开关组合相同时让位给菜单开关。
    // Radial combo: pressed only while fully held; yields to the menu toggle when both use the same combo.
    const std::uint32_t radialMask = m_radialPadMask.load(std::memory_order_acquire);
    const bool foregroundPad = !attached || GetForegroundWindow() == attached;
    const bool radialPadDown = radialMask != 0u && radialMask != padMask &&
        (curPadBits & radialMask) == radialMask && foregroundPad;
    m_radialPadHeld.store(radialPadDown, std::memory_order_release);
    if (radialPadDown && !m_prevRadialPadDown && RadialEdgeAllowed()) {
        m_activeDevice.store(InputDevice::Gamepad, std::memory_order_release);
        PushAction(OverlayAction::RadialTrigger);
    }
    m_prevRadialPadDown = radialPadDown;
    // 选取偏移更大的摇杆作为轮盘方向（右摇杆或左摇杆均可）。
    // Use the more deflected stick as the radial direction (either the right or the left stick).
    {
        const float lx = state.Gamepad.sThumbLX / 32767.0f, ly = state.Gamepad.sThumbLY / 32767.0f;
        const float rx = state.Gamepad.sThumbRX / 32767.0f, ry = state.Gamepad.sThumbRY / 32767.0f;
        const bool right = rx * rx + ry * ry > lx * lx + ly * ly;
        m_radialStickX.store(std::clamp(right ? rx : lx, -1.0f, 1.0f), std::memory_order_release);
        m_radialStickY.store(std::clamp(right ? ry : ly, -1.0f, 1.0f), std::memory_order_release);
    }
    if (toggleComboDown && !m_prevToggleComboDown && (!attached || GetForegroundWindow() == attached) &&
        !m_capturingKeybind.load(std::memory_order_acquire)) {
        m_activeDevice.store(InputDevice::Gamepad, std::memory_order_release);
        PushAction(OverlayAction::ToggleOpen);
        m_prevToggleComboDown = true;
        m_prevGamepadButtons = buttons;
        m_prevLeftTrigger = state.Gamepad.bLeftTrigger;
        m_prevRightTrigger = state.Gamepad.bRightTrigger;
        return;
    }
    m_prevToggleComboDown = toggleComboDown;

    if (!m_menuOpen.load(std::memory_order_acquire)) {
        // 菜单关闭时只更新历史状态，不产生菜单动作
        // While the menu is closed, only update history state; no menu actions are produced
        m_prevGamepadButtons = buttons;
        m_prevLeftTrigger = state.Gamepad.bLeftTrigger;
        m_prevRightTrigger = state.Gamepad.bRightTrigger;
        return;
    }

    // 有按键按下或摇杆明显偏移（死区 12000）时，把活动设备切到手柄
    // Any button press or stick deflection beyond the 12000 deadzone switches the active device to gamepad
    if (pressed != 0 || state.Gamepad.bLeftTrigger > 120 || state.Gamepad.bRightTrigger > 120 ||
        std::abs(state.Gamepad.sThumbLX) > 12000 || std::abs(state.Gamepad.sThumbLY) > 12000 ||
        std::abs(state.Gamepad.sThumbRX) > 12000 || std::abs(state.Gamepad.sThumbRY) > 12000) {
        m_activeDevice.store(InputDevice::Gamepad, std::memory_order_release);
    }

    if (m_capturingKeybind.load(std::memory_order_acquire)) {
        // 键盘绑定控件绝不接受手柄输入
        // The keyboard binding control never accepts gamepad input
        if (m_captureMode.load(std::memory_order_acquire) == KeybindCaptureMode::GamepadOnly) {
            std::uint32_t curMask = static_cast<std::uint32_t>(buttons);
            // 扳机超过 120 视为按下，编码到 bit16/17
            // A trigger above 120 counts as pressed, encoded into bit16/17
            if (state.Gamepad.bLeftTrigger > 120)  curMask |= (1u << 16);
            if (state.Gamepad.bRightTrigger > 120) curMask |= (1u << 17);

            // 先等待全部按键松开一次，避免把启动录制时仍按住的按键录进去；之后 150ms 防抖窗口，等待组合键稳定
            // First wait until every button is released once, so the button still held from starting capture is not recorded; then a 150ms debounce window lets the combo settle
            if (!m_capturePadArmed) {
                if (curMask == 0) m_capturePadArmed = true;
            } else if (now - m_captureStartTick >= 150) {
                if (curMask != 0) {
                    // 记录按下过的峰值掩码（支持组合键）
                    // Accumulate the peak mask of pressed buttons (supports combos)
                    m_capturePadPeakMask |= curMask;
                } else if (m_capturePadPeakMask != 0) {
                    // 全部松开且有峰值：录制完成
                    // All released with a non-zero peak: capture finished
                    crimson::Binding b{};
                    b.gamepad = true;
                    b.code = m_capturePadPeakMask;
                    if (!AcceptsCapturedBinding(true,b.code)) { m_capturePadPeakMask=0;return; }
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_keybindResult = { true, false, SerializeBinding(b) };
                    m_capturePadPeakMask = 0;
                    m_capturingKeybind.store(false, std::memory_order_release);
                }
            }
        }
        m_prevGamepadButtons = buttons;
        m_prevLeftTrigger = state.Gamepad.bLeftTrigger;
        m_prevRightTrigger = state.Gamepad.bRightTrigger;
        return;
    }

    if (m_textEditing.load(std::memory_order_acquire)) {
        // 文本编辑态下手柄驱动虚拟键盘：B 取消、A 输入、X 退格、Y 大小写/清空、Start 确认、LT/RT 移动光标、十字键/左摇杆选键
        // In text-editing mode the gamepad drives the virtual keyboard: B cancel, A input, X backspace, Y shift/clear, Start confirm, LT/RT move caret, d-pad/left-stick navigate keys
        if (pressed & XINPUT_GAMEPAD_B)     PushAction(OverlayAction::BackOrClose);
        if (pressed & XINPUT_GAMEPAD_A)     PushAction(OverlayAction::Activate);
        if (pressed & XINPUT_GAMEPAD_Y)     PushAction(OverlayAction::ResetDefault);
        if (pressed & XINPUT_GAMEPAD_START) PushAction(OverlayAction::SaveSettings);
        if (pressed & XINPUT_GAMEPAD_X) PushAction(OverlayAction::VirtualBackspace);
        if (pressed & XINPUT_GAMEPAD_LEFT_SHOULDER) PushAction(OverlayAction::ImePreviousPage);
        if (pressed & XINPUT_GAMEPAD_RIGHT_SHOULDER) PushAction(OverlayAction::ImeNextPage);
        if (pressed & XINPUT_GAMEPAD_RIGHT_THUMB) PushAction(OverlayAction::VirtualAlternate);
        const bool ltPressed = (state.Gamepad.bLeftTrigger > 120) && (m_prevLeftTrigger <= 120);
        const bool rtPressed = (state.Gamepad.bRightTrigger > 120) && (m_prevRightTrigger <= 120);
        if (ltPressed) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_textEvents.keyEvents.push_back({ TextKeyAction::MoveLeft, false });
        }
        if (rtPressed) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_textEvents.keyEvents.push_back({ TextKeyAction::MoveRight, false });
        }

        constexpr short kEditDeadzone = 12000;
        int editDir = 0;
        if ((buttons & XINPUT_GAMEPAD_DPAD_UP) || state.Gamepad.sThumbLY > kEditDeadzone)        editDir = 1;
        else if ((buttons & XINPUT_GAMEPAD_DPAD_DOWN) || state.Gamepad.sThumbLY < -kEditDeadzone) editDir = 2;
        else if ((buttons & XINPUT_GAMEPAD_DPAD_LEFT) || state.Gamepad.sThumbLX < -kEditDeadzone) editDir = 3;
        else if ((buttons & XINPUT_GAMEPAD_DPAD_RIGHT) || state.Gamepad.sThumbLX > kEditDeadzone) editDir = 4;

        if (editDir != 0) {
            bool fire = false;
            if (editDir != m_lastNavDir) {
                m_lastNavDir = editDir;
                m_navHoldStartTick = now;
                m_lastNavRepeatTick = now;
                fire = true;
            } else if (now - m_navHoldStartTick >= 300 && now - m_lastNavRepeatTick >= 110) {
                m_lastNavRepeatTick = now;
                fire = true;
            }
            if (fire) {
                if (editDir == 1) PushAction(OverlayAction::NavUp);
                else if (editDir == 2) PushAction(OverlayAction::NavDown);
                else if (editDir == 3) PushAction(OverlayAction::NavLeft);
                else if (editDir == 4) PushAction(OverlayAction::NavRight);
            }
        } else {
            m_lastNavDir = 0;
            m_navHoldStartTick = 0;
            m_lastNavRepeatTick = 0;
        }

        m_prevGamepadButtons = buttons;
        m_prevLeftTrigger = state.Gamepad.bLeftTrigger;
        m_prevRightTrigger = state.Gamepad.bRightTrigger;
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (unsigned bit = 0; bit < 16 && m_shortcutPressCount < m_shortcutPresses.size(); ++bit)
            if (pressed & (1u << bit)) m_shortcutPresses[m_shortcutPressCount++] = {1u << bit, true};
    }
    if (pressed & XINPUT_GAMEPAD_B)              PushAction(OverlayAction::BackOrClose);
    // [GameHTML] itemquickslotview2.html:125-130 InteractionA2：轮盘的 A 激活控件，Start 单独保存；独立弹窗沿用自己的映射。
    // [GameHTML] itemquickslotview2.html:125-130 InteractionA2: radial A activates a control and Start saves separately; standalone dialogs keep their mapping.
    const bool radialControls = IsRadialActive() && !ModRegistry::Instance().GetActiveDialog();
    // [GameHTML] settingsview.html:217-224、subsettingsview.html:128-130：X 选择，A 与空格同为应用；Start 保留为保存别名。
    // [GameHTML] settingsview.html:217-224, subsettingsview.html:128-130: X selects, A applies like Space; Start remains a save alias.
    if (pressed & XINPUT_GAMEPAD_X) PushAction(radialControls ? OverlayAction::RadialAdd : OverlayAction::Activate);
    if (pressed & XINPUT_GAMEPAD_Y) PushAction(radialControls ? OverlayAction::RadialRemove : OverlayAction::ResetDefault);
    if (!radialControls && (pressed & XINPUT_GAMEPAD_BACK) && !toggleComboDown && !radialPadDown) PushAction(OverlayAction::RadialAdd);
    if (pressed & XINPUT_GAMEPAD_A) PushAction(radialControls ? OverlayAction::Activate : OverlayAction::SaveSettings);
    if (pressed & XINPUT_GAMEPAD_START) PushAction(OverlayAction::SaveSettings);
    // 右摇杆按下（RS / R3）打开设置搜索；轮盘模式下左摇杆按下（LS / L3）直接打开完整模组菜单
    // Right stick click (RS / R3) opens settings search; in radial mode left stick click (LS / L3) opens the full mod menu
    if (pressed & XINPUT_GAMEPAD_RIGHT_THUMB)    PushAction(OverlayAction::Search);
    if (pressed & XINPUT_GAMEPAD_LEFT_THUMB)     if (!radialControls) PushAction(OverlayAction::OpenModHomepage);
    // 对齐游戏 SubMenuMoveLeft2/Right2 (LT/RT) 并兼容 LB/RB
    // Aligned with the game's SubMenuMoveLeft2/Right2 (LT/RT), with LB/RB as fallback
    // 扳机上升沿（阈值 120）
    // Trigger rising edge (threshold 120)
    const bool ltPressed = (state.Gamepad.bLeftTrigger > 120) && (m_prevLeftTrigger <= 120);
    const bool rtPressed = (state.Gamepad.bRightTrigger > 120) && (m_prevRightTrigger <= 120);
    if (ltPressed) PushAction(radialControls ? OverlayAction::NavLeft : OverlayAction::PrevTab);
    if (rtPressed) PushAction(radialControls ? OverlayAction::NavRight : OverlayAction::NextTab);
    if (pressed & XINPUT_GAMEPAD_LEFT_SHOULDER) PushAction(OverlayAction::PrevTab);
    if (pressed & XINPUT_GAMEPAD_RIGHT_SHOULDER) PushAction(OverlayAction::NextTab);

    // 摇杆死区（XInput 摇杆范围为 ±32768）
    // Stick deadzone (XInput stick range is ±32768)
    constexpr short kDeadzone = 12000;
    int dir = 0;
    // 轮盘摇杆只负责角度选槽，不能同时生成调值或轮换焦点的动作。
    // The radial stick selects by angle and must not also emit value changes or focus rotation.
    if ((buttons & XINPUT_GAMEPAD_DPAD_UP) || (!radialControls && state.Gamepad.sThumbLY > kDeadzone)) dir = 1;
    else if ((buttons & XINPUT_GAMEPAD_DPAD_DOWN) || (!radialControls && state.Gamepad.sThumbLY < -kDeadzone)) dir = 2;
    else if ((buttons & XINPUT_GAMEPAD_DPAD_LEFT) || (!radialControls && state.Gamepad.sThumbLX < -kDeadzone)) dir = 3;
    else if ((buttons & XINPUT_GAMEPAD_DPAD_RIGHT) || (!radialControls && state.Gamepad.sThumbLX > kDeadzone)) dir = 4;

    if (dir != 0) {
        bool fire = false;
        if (dir != m_lastNavDir) {
            m_lastNavDir = dir;
            m_navHoldStartTick = now;
            m_lastNavRepeatTick = now;
            fire = true;
        // 长按连发：按住 300ms 后进入连发，之后每 110ms 重复一次
        // Hold-to-repeat: after being held for 300ms, repeat every 110ms
        } else if (now - m_navHoldStartTick >= 300 && now - m_lastNavRepeatTick >= 110) {
            m_lastNavRepeatTick = now;
            fire = true;
        }
        if (fire) {
            if (dir == 1) PushAction(OverlayAction::NavUp);
            else if (dir == 2) PushAction(OverlayAction::NavDown);
            else if (dir == 3) PushAction(OverlayAction::NavLeft);
            else if (dir == 4) PushAction(OverlayAction::NavRight);
        }
    } else {
        m_lastNavDir = 0;
        m_navHoldStartTick = 0;
        m_lastNavRepeatTick = 0;
    }

    m_prevGamepadButtons = buttons;
    m_prevLeftTrigger = state.Gamepad.bLeftTrigger;
    m_prevRightTrigger = state.Gamepad.bRightTrigger;
}

// 设置菜单开关的键盘、手柄绑定（空串表示清除该侧绑定）
// Set the menu toggle's keyboard and gamepad bindings (an empty string clears that side)
void OverlayInput::SetToggleBindings(std::string_view keyBinding, std::string_view padBinding) {
    crimson::Binding kb{};
    if (!keyBinding.empty() && crimson::ParseBinding(keyBinding, kb) && !kb.gamepad) {
        m_toggleKeyCode.store(kb.code, std::memory_order_release);
        m_toggleKeyMods.store(kb.modifiers, std::memory_order_release);
    } else if (keyBinding.empty()) {
        m_toggleKeyCode.store(0u, std::memory_order_release);
        m_toggleKeyMods.store(0u, std::memory_order_release);
    }

    crimson::Binding pb{};
    if (!padBinding.empty() && crimson::ParseBinding(padBinding, pb, true)) {
        m_togglePadMask.store(pb.code, std::memory_order_release);
    } else if (padBinding.empty()) {
        m_togglePadMask.store(0u, std::memory_order_release);
    }
}

// 无 Ctrl/Alt 的字符键开关绑定在文本编辑时会输入字符（功能键、修饰键组合仍可开关菜单）
// A toggle binding on a character key without Ctrl/Alt types into the text field while editing (function keys and modifier combos still toggle)
bool OverlayInput::ToggleBindingTypesText() const noexcept {
    if (!IsTextEditing() || (m_toggleKeyMods.load(std::memory_order_acquire) & 3u) != 0u) return false;
    const std::uint32_t code = m_toggleKeyCode.load(std::memory_order_acquire);
    return code == VK_SPACE || (code >= '0' && code <= '9') || (code >= 'A' && code <= 'Z') ||
        (code >= VK_NUMPAD0 && code <= VK_DIVIDE) || IsKeyboardPunctuationKey(code);
}

// 判断按键是否匹配当前开关热键（键码与修饰键掩码须完全一致）
// Check whether vk matches the toggle hotkey (key code and modifier mask must match exactly)
bool OverlayInput::MatchesToggleKey(UINT vk) const noexcept {
    const std::uint32_t code = m_toggleKeyCode.load(std::memory_order_acquire);
    // 未配置或键码不符（对齐左右版本键码，如 VK_LSHIFT 匹配 VK_SHIFT）
    // Not configured or wrong key code (align left/right versions, e.g. VK_LSHIFT matches VK_SHIFT)
    if (code == 0u) return false;
    UINT normVk = vk;
    if (vk == VK_LSHIFT || vk == VK_RSHIFT) normVk = VK_SHIFT;
    else if (vk == VK_LCONTROL || vk == VK_RCONTROL) normVk = VK_CONTROL;
    else if (vk == VK_LMENU || vk == VK_RMENU) normVk = VK_MENU;
    if (normVk != code) return false;

    const std::uint32_t reqMods = m_toggleKeyMods.load(std::memory_order_acquire);
    // 当前修饰键掩码：1=Ctrl，2=Alt，4=Shift（排除被作为主键触发的修饰键本身）
    // Current modifier mask: 1=Ctrl, 2=Alt, 4=Shift (exclude the modifier being triggered as main key)
    std::uint32_t curMods = 0u;
    if (normVk != VK_CONTROL && (::GetKeyState(VK_CONTROL) & 0x8000) != 0) curMods |= 1u;
    if (normVk != VK_MENU && (::GetKeyState(VK_MENU) & 0x8000) != 0) curMods |= 2u;
    if (normVk != VK_SHIFT && (::GetKeyState(VK_SHIFT) & 0x8000) != 0) curMods |= 4u;
    // 须与要求完全一致（多按了修饰键也不算匹配）
    // Must match exactly (extra modifiers don't count as a match)
    return curMods == reqMods;
}

// 设置轮盘快捷菜单绑定；空串或无法解析的绑定表示该侧不触发。
// Set the radial quick menu bindings; an empty or unparsable binding disables that side.
void OverlayInput::SetRadialBindings(std::string_view keyBinding, std::string_view padBinding) {
    crimson::Binding kb{};
    const bool keyOk = !keyBinding.empty() && crimson::ParseBinding(keyBinding, kb) && !kb.gamepad;
    m_radialKeyCode.store(keyOk ? kb.code : 0u, std::memory_order_release);
    m_radialKeyMods.store(keyOk ? kb.modifiers : 0u, std::memory_order_release);
    crimson::Binding pb{};
    const bool padOk = !padBinding.empty() && crimson::ParseBinding(padBinding, pb, true);
    m_radialPadMask.store(padOk ? pb.code : 0u, std::memory_order_release);
    if (!keyOk) { m_radialKeyHeld.store(false, std::memory_order_release); m_prevRadialKeyDown = false; }
    if (!padOk) { m_radialPadHeld.store(false, std::memory_order_release); m_prevRadialPadDown = false; }
}

// 键码与修饰键须完全一致；与菜单开关键相同时不匹配（菜单开关优先）。
// Key code and modifiers must match exactly; a binding identical to the menu toggle never matches (the toggle wins).
bool OverlayInput::MatchesRadialKey(UINT vk) const noexcept {
    const std::uint32_t code = m_radialKeyCode.load(std::memory_order_acquire);
    if (code == 0u) return false;
    UINT normVk = vk;
    if (vk == VK_LSHIFT || vk == VK_RSHIFT) normVk = VK_SHIFT;
    else if (vk == VK_LCONTROL || vk == VK_RCONTROL) normVk = VK_CONTROL;
    else if (vk == VK_LMENU || vk == VK_RMENU) normVk = VK_MENU;
    if (normVk != code) return false;
    const std::uint32_t reqMods = m_radialKeyMods.load(std::memory_order_acquire);
    if (code == m_toggleKeyCode.load(std::memory_order_acquire) && reqMods == m_toggleKeyMods.load(std::memory_order_acquire)) return false;
    std::uint32_t curMods = 0u;
    if (normVk != VK_CONTROL && (::GetKeyState(VK_CONTROL) & 0x8000) != 0) curMods |= 1u;
    if (normVk != VK_MENU && (::GetKeyState(VK_MENU) & 0x8000) != 0) curMods |= 2u;
    if (normVk != VK_SHIFT && (::GetKeyState(VK_SHIFT) & 0x8000) != 0) curMods |= 4u;
    return curMods == reqMods;
}

// 只有完整菜单与弹窗都未占用输入（或轮盘本身已打开）时，触发键上升沿才产生动作。
// A trigger rising edge only produces an action while neither the full menu nor a dialog owns input (or the radial itself is open).
bool OverlayInput::RadialEdgeAllowed() const noexcept {
    return !m_capturingKeybind.load(std::memory_order_acquire) && !m_textEditing.load(std::memory_order_acquire) &&
        (!m_menuOpen.load(std::memory_order_acquire) || m_radialActive.load(std::memory_order_acquire));
}

// 键盘触发键边沿检测：失去前台视为松开，按住期间只产生一次 RadialTrigger。
// Keyboard trigger edge detection: losing the foreground counts as a release, and a hold emits RadialTrigger once.
void OverlayInput::ProcessRadialKeyState(bool keyDown, bool foreground) {
    const bool held = keyDown && foreground;
    m_radialKeyHeld.store(held, std::memory_order_release);
    if (held && !m_prevRadialKeyDown && RadialEdgeAllowed()) {
        m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
        PushAction(OverlayAction::RadialTrigger);
    }
    m_prevRadialKeyDown = held;
}

// 每帧更新：全局热键检测（未附加窗口或被其他 ASI 截获时也能可靠开关）、ESC 延迟兜底、光标兜底与手柄轮询
// Per-frame update: global hotkey detection (works even without WndProc or if another ASI intercepts it), delayed ESC fallback, cursor fallback and gamepad polling
void OverlayInput::UpdateFrame() {
    // 物理键轮询必须绕过自身输入屏蔽，防止经由其他模组 Hook 链折返时被 HookGetAsyncKeyState 吞掉而造成长按闪烁。
    // Physical key polling must bypass our own input suppression so a chained third-party hook cannot route back into HookGetAsyncKeyState and cause hold flickering.
    NativeInputBypass bypass;
    const ULONGLONG now = GetTickCount64();
    g_closeEscapeGuard.ObservePhysical(now, ReadPhysicalEscapeDown());
    g_closeToggleGuard.ObservePhysical(now, ReadPhysicalKeyDown(g_closeToggleGuard.Key()));
    // 游戏不轮询手柄时也要发现松开，否则之后的新按下会被误当成旧按住。
    // Notice releases even while the game is not polling, or a later fresh press would be mistaken for the old hold.
    if (g_closePadGuard.Active()) {
        for (DWORD user = 0; user < XUSER_MAX_COUNT; ++user) {
            XINPUT_STATE state{};
            if (ReadXInputStateBypass(user, &state) != ERROR_SUCCESS) state = {};
            g_closePadGuard.Observe(user, state.Gamepad);
        }
    }
    HWND attached = m_attachedHwnd.load(std::memory_order_acquire);
    HWND fg = GetForegroundWindow();
    const bool fgMatches = (!attached && fg != nullptr) || (attached && fg == attached);
    // 菜单彻底关闭后把被吞掉的 Alt+F4 交还游戏，由游戏自身的退出流程弹出标准确认。
    // Hand the swallowed Alt+F4 back to the game once the menu is fully closed, so its own quit flow raises the standard confirmation.
    if (g_altF4Quit.Pending() && !IsMenuOpen() && g_altF4Quit.Take(now) && attached && fgMatches) {
        ReplayAltF4ToGame(attached);
    }
    // 读取屏蔽前的物理键及修饰键，保证菜单输入隔离期间仍能检测开关热键。
    // Read unfiltered physical keys and modifiers so the toggle hotkey remains detectable during menu input isolation.
    const auto readKey = g_origGetAsyncKeyState ? g_origGetAsyncKeyState : &::GetAsyncKeyState;
    const std::uint32_t code = m_toggleKeyCode.load(std::memory_order_acquire);
    std::uint32_t mods = 0;
    if (code != VK_CONTROL && (readKey(VK_CONTROL) & 0x8000)) mods |= 1u;
    if (code != VK_MENU && (readKey(VK_MENU) & 0x8000)) mods |= 2u;
    if (code != VK_SHIFT && (readKey(VK_SHIFT) & 0x8000)) mods |= 4u;
    const bool toggleKeyDown = code != 0u && (readKey(static_cast<int>(code)) & 0x8000) != 0 &&
        mods == m_toggleKeyMods.load(std::memory_order_acquire);

    // 录制快捷键期间不响应开关热键；文本编辑时会输入字符的开关键也不兜底触发，且按住到编辑结束也不补发。
    // Consume the press used by the picker, even after capture completes. Do not replay it after release.
    const bool capturing = IsCapturingKeybind();
    const bool capturedPress = m_capturedKeyboardPress.Blocks(code, [readKey](unsigned vk) {
        return (readKey(static_cast<int>(vk)) & 0x8000) != 0;
    });
    if (capturing || capturedPress || ToggleBindingTypesText()) {
        m_prevF5Down = toggleKeyDown;
        m_toggleFallbackFired = toggleKeyDown;
    } else {
        const bool keyDown = toggleKeyDown;
        if (keyDown && !m_prevF5Down) {
            m_toggleRisingTick = now;
            m_toggleFallbackFired = false;
            // 未附加 WndProc 时立即响应；已附加时等待 35ms 让 WndProc 优先处理，防止双重触发
            // Fire immediately when unattached; when attached, wait 35 ms so WndProc handles it first and never double-fires
            if (!attached && fgMatches) {
                m_toggleFallbackFired = true;
                m_lastPollToggleTick.store(now, std::memory_order_release);
                m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
                PushAction(OverlayAction::ToggleOpen);
            }
        } else if (keyDown && attached && !m_toggleFallbackFired && fgMatches && (now - m_toggleRisingTick >= 35)) {
            const ULONGLONG lastWndToggle = m_lastWndProcToggleTick.load(std::memory_order_acquire);
            if (lastWndToggle < m_toggleRisingTick) {
                m_toggleFallbackFired = true;
                m_lastPollToggleTick.store(now, std::memory_order_release);
                m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
                PushAction(OverlayAction::ToggleOpen);
            }
        } else if (!keyDown) {
            m_toggleFallbackFired = false;
        }
        m_prevF5Down = keyDown;
    }

    // ESC 延迟兜底轮询：等待 35ms 确认 WndProc 未收到 WM_KEYDOWN(VK_ESCAPE) 后再补发一次，彻底避免与 WndProc 竞态双发
    // Delayed ESC fallback poll: wait 35 ms to confirm WndProc did not receive WM_KEYDOWN(VK_ESCAPE) before emitting once, preventing double-fire races
    if (m_menuOpen.load(std::memory_order_acquire) &&
        !m_capturingKeybind.load(std::memory_order_acquire) &&
        !m_textEditing.load(std::memory_order_acquire)) {
        const bool escDown = (::GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
        if (escDown && !m_prevEscDown) {
            m_escRisingTick = now;
            m_escFallbackFired = false;
        } else if (escDown && !m_escFallbackFired && fgMatches && (now - m_escRisingTick >= 35)) {
            const ULONGLONG lastWndEsc = m_lastWndProcEscTick.load(std::memory_order_acquire);
            if (lastWndEsc < m_escRisingTick) {
                m_escFallbackFired = true;
                m_lastPollEscTick.store(now, std::memory_order_release);
                m_activeDevice.store(InputDevice::KeyboardMouse, std::memory_order_release);
                PushAction(OverlayAction::BackOrClose);
            }
        } else if (!escDown) {
            m_escFallbackFired = false;
        }
        m_prevEscDown = escDown;
    } else {
        m_prevEscDown = (::GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
        m_escFallbackFired = false;
    }

    // 轮盘触发键读取未屏蔽的物理状态，轮盘打开后仍可检测松开。
    // The radial trigger reads unfiltered physical state so its release stays detectable while the radial captures input.
    bool radialKeyDown = false;
    if (const std::uint32_t radialCode = m_radialKeyCode.load(std::memory_order_acquire); radialCode != 0u) {
        const std::uint32_t radialMods = m_radialKeyMods.load(std::memory_order_acquire);
        std::uint32_t cur = 0;
        if (radialCode != VK_CONTROL && (readKey(VK_CONTROL) & 0x8000)) cur |= 1u;
        if (radialCode != VK_MENU && (readKey(VK_MENU) & 0x8000)) cur |= 2u;
        if (radialCode != VK_SHIFT && (readKey(VK_SHIFT) & 0x8000)) cur |= 4u;
        const bool sameAsToggle = radialCode == code && radialMods == m_toggleKeyMods.load(std::memory_order_acquire);
        radialKeyDown = !sameAsToggle && (readKey(static_cast<int>(radialCode)) & 0x8000) != 0 && cur == radialMods;
    }
    ProcessRadialKeyState(radialKeyDown, fgMatches);

    UpdateCursorFallback();
    UpdateGamepad();

    // 监听读取未屏蔽的物理输入，每帧仅采样一次；四个手柄分别匹配，组合键不会跨设备拼接。
    // Listeners sample unfiltered physical input once per frame; match four controllers separately without combining devices into a chord.
    auto& registry = ModRegistry::Instance();
    if (registry.HasHotkeyListeners()) {
        HotkeyInputSnapshot snapshot;
        snapshot.foreground = attached && fg == attached;
        // 菜单开关键在 35ms 消息兜底等待期间也保留优先级，不能提前触发模组监听。
        // Reserve the menu toggle even during the 35 ms message fallback delay so mod listeners cannot fire first.
        snapshot.menu_open = IsMenuOpen() || toggleKeyDown || m_prevToggleComboDown || radialKeyDown || m_prevRadialPadDown;
        snapshot.editing = IsTextEditing();
        snapshot.capturing = IsCapturingKeybind();
        snapshot.dialog = registry.GetActiveDialog() != nullptr;
        for (int key = 1; key < 255; ++key)
            snapshot.keys[key] = ((g_origGetAsyncKeyState ? g_origGetAsyncKeyState(key) : ::GetAsyncKeyState(key)) & 0x8000) != 0;
        for (DWORD device = 0; device < 4; ++device) {
            XINPUT_STATE state{};
            snapshot.connected[device] = ReadXInputStateBypass(device, &state) == ERROR_SUCCESS;
            if (snapshot.connected[device]) snapshot.pads[device] = crimson::PadButtons(state.Gamepad);
        }
        registry.DispatchHotkeys(snapshot);
    }
}

} // namespace cmm
